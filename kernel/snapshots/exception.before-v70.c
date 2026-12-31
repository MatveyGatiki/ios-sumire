/*
 * Copyright (c) 2000-2004 Apple Computer, Inc. All rights reserved.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_START@
 *
 * This file contains Original Code and/or Modifications of Original Code
 * as defined in and that are subject to the Apple Public Source License
 * Version 2.0 (the 'License'). You may not use this file except in
 * compliance with the License. The rights granted to you under the License
 * may not be used to create, or enable the creation or redistribution of,
 * unlawful or unlicensed copies of an Apple operating system, or to
 * circumvent, violate, or enable the circumvention or violation of, any
 * terms of an Apple operating system software license agreement.
 *
 * Please obtain a copy of the License at
 * http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are
 * distributed on an 'AS IS' basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT.
 * Please see the License for the specific language governing rights and
 * limitations under the License.
 *
 * @APPLE_OSREFERENCE_LICENSE_HEADER_END@
 */
/*
 * @OSF_COPYRIGHT@
 */
/*
 * Mach Operating System
 * Copyright (c) 1991,1990,1989,1988,1987 Carnegie Mellon University
 * All Rights Reserved.
 *
 * Permission to use, copy, modify and distribute this software and its
 * documentation is hereby granted, provided that both the copyright
 * notice and this permission notice appear in all copies of the
 * software, derivative works or modified versions, and any portions
 * thereof, and that both notices appear in supporting documentation.
 *
 * CARNEGIE MELLON ALLOWS FREE USE OF THIS SOFTWARE IN ITS "AS IS"
 * CONDITION.  CARNEGIE MELLON DISCLAIMS ANY LIABILITY OF ANY KIND FOR
 * ANY DAMAGES WHATSOEVER RESULTING FROM THE USE OF THIS SOFTWARE.
 *
 * Carnegie Mellon requests users of this software to return to
 *
 *  Software Distribution Coordinator  or  Software.Distribution@CS.CMU.EDU
 *  School of Computer Science
 *  Carnegie Mellon University
 *  Pittsburgh PA 15213-3890
 *
 * any improvements or extensions that they make and grant Carnegie Mellon
 * the rights to redistribute these changes.
 */
/*
 */

#include <mach/mach_types.h>
#include <mach/boolean.h>
#include <mach/kern_return.h>
#include <mach/message.h>
#include <mach/port.h>
#include <mach/mig_errors.h>
#include <mach/task.h>
#include <mach/thread_status.h>
#include <mach/exception_types.h>
#include <mach/exc.h>
#include <mach/mach_exc.h>

#include <ipc/port.h>
#include <ipc/ipc_entry.h>
#include <ipc/ipc_object.h>
#include <ipc/ipc_notify.h>
#include <ipc/ipc_space.h>
#include <ipc/ipc_pset.h>
#include <ipc/ipc_machdep.h>

#include <kern/counters.h>
#include <kern/ipc_tt.h>
#include <kern/task.h>
#include <kern/thread.h>
#include <kern/processor.h>
#include <kern/sched.h>
#include <kern/sched_prim.h>
#include <kern/host.h>
#include <kern/misc_protos.h>
#include <kern/ux_handler.h>

#include <security/mac_mach_internal.h>
#include <string.h>

#include <pexpert/pexpert.h>

extern int panic_on_exception_triage;

unsigned long c_thr_exc_raise = 0;
unsigned long c_thr_exc_raise_state = 0;
unsigned long c_thr_exc_raise_state_id = 0;
unsigned long c_tsk_exc_raise = 0;
unsigned long c_tsk_exc_raise_state = 0;
unsigned long c_tsk_exc_raise_state_id = 0;

/* forward declarations */
kern_return_t exception_deliver(
	thread_t                thread,
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt,
	struct exception_action *excp,
	lck_mtx_t                       *mutex);

static kern_return_t
check_exc_receiver_dependency(
	exception_type_t exception,
	struct exception_action *excp,
	lck_mtx_t *mutex);

#ifdef MACH_BSD
kern_return_t bsd_exception(
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt);
#endif /* MACH_BSD */

/*
 *	Routine:	exception_deliver
 *	Purpose:
 *		Make an upcall to the exception server provided.
 *	Conditions:
 *		Nothing locked and no resources held.
 *		Called from an exception context, so
 *		thread_exception_return and thread_kdb_return
 *		are possible.
 *	Returns:
 *		KERN_SUCCESS if the exception was handled
 */
kern_return_t
exception_deliver(
	thread_t                thread,
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt,
	struct exception_action *excp,
	lck_mtx_t                       *mutex)
{
	ipc_port_t              exc_port = IPC_PORT_NULL;
	exception_data_type_t   small_code[EXCEPTION_CODE_MAX];
	int                     code64;
	int                     behavior;
	int                     flavor;
	kern_return_t           kr;
	task_t task;
	ipc_port_t thread_port = IPC_PORT_NULL, task_port = IPC_PORT_NULL;

	/*
	 *  Save work if we are terminating.
	 *  Just go back to our AST handler.
	 */
	if (!thread->active && !thread->inspection) {
		return KERN_SUCCESS;
	}

	/*
	 * If there are no exception actions defined for this entity,
	 * we can't deliver here.
	 */
	if (excp == NULL) {
		return KERN_FAILURE;
	}

	assert(exception < EXC_TYPES_COUNT);
	if (exception >= EXC_TYPES_COUNT) {
		return KERN_FAILURE;
	}

	excp = &excp[exception];

	/*
	 * Snapshot the exception action data under lock for consistency.
	 * Hold a reference to the port over the exception_raise_* calls
	 * so it can't be destroyed.  This seems like overkill, but keeps
	 * the port from disappearing between now and when
	 * ipc_object_copyin_from_kernel is finally called.
	 */
	lck_mtx_lock(mutex);
	exc_port = excp->port;
	if (!IP_VALID(exc_port)) {
		lck_mtx_unlock(mutex);
		return KERN_FAILURE;
	}
	ip_lock(exc_port);
	if (!ip_active(exc_port)) {
		ip_unlock(exc_port);
		lck_mtx_unlock(mutex);
		return KERN_FAILURE;
	}
	ip_reference(exc_port);
	exc_port->ip_srights++;
	ip_unlock(exc_port);

	flavor = excp->flavor;
	behavior = excp->behavior;
	lck_mtx_unlock(mutex);

	code64 = (behavior & MACH_EXCEPTION_CODES);
	behavior &= ~MACH_EXCEPTION_CODES;

	if (!code64) {
		small_code[0] = CAST_DOWN_EXPLICIT(exception_data_type_t, code[0]);
		small_code[1] = CAST_DOWN_EXPLICIT(exception_data_type_t, code[1]);
	}

	task = thread->task;

#if CONFIG_MACF
	/* Now is a reasonably good time to check if the exception action is
	 * permitted for this process, because after this point we will send
	 * the message out almost certainly.
	 * As with other failures, exception_triage_thread will go on
	 * to the next level.
	 */

	/* The global exception-to-signal translation port is safe to be an exception handler. */
	if (is_ux_handler_port(exc_port) == FALSE &&
	    mac_exc_action_check_exception_send(task, excp) != 0) {
		kr = KERN_FAILURE;
		goto out_release_right;
	}
#endif

	if (behavior != EXCEPTION_STATE) {
		if (thread != current_thread() || exception == EXC_CORPSE_NOTIFY) {
			task_reference(task);
			task_port = convert_task_to_port(task);
			/* task ref consumed */
			thread_reference(thread);
			thread_port = convert_thread_to_port(thread);
			/* thread ref consumed */
		} else {
			task_port = retrieve_task_self_fast(thread->task);
			thread_port = retrieve_thread_self_fast(thread);
		}
	}

	switch (behavior) {
	case EXCEPTION_STATE: {
		mach_msg_type_number_t state_cnt;
		thread_state_data_t state;

		c_thr_exc_raise_state++;
		state_cnt = _MachineStateCount[flavor];
		kr = thread_getstatus_to_user(thread, flavor,
		    (thread_state_t)state,
		    &state_cnt);
		if (kr == KERN_SUCCESS) {
			if (code64) {
				kr = mach_exception_raise_state(exc_port,
				    exception,
				    code,
				    codeCnt,
				    &flavor,
				    state, state_cnt,
				    state, &state_cnt);
			} else {
				kr = exception_raise_state(exc_port, exception,
				    small_code,
				    codeCnt,
				    &flavor,
				    state, state_cnt,
				    state, &state_cnt);
			}
			if (kr == KERN_SUCCESS) {
				if (exception != EXC_CORPSE_NOTIFY) {
					kr = thread_setstatus_from_user(thread, flavor,
					    (thread_state_t)state,
					    state_cnt);
				}
				goto out_release_right;
			}
		}

		goto out_release_right;
	}

	case EXCEPTION_DEFAULT:
		c_thr_exc_raise++;
		if (code64) {
			kr = mach_exception_raise(exc_port,
			    thread_port,
			    task_port,
			    exception,
			    code,
			    codeCnt);
		} else {
			kr = exception_raise(exc_port,
			    thread_port,
			    task_port,
			    exception,
			    small_code,
			    codeCnt);
		}

		goto out_release_right;

	case EXCEPTION_STATE_IDENTITY: {
		mach_msg_type_number_t state_cnt;
		thread_state_data_t state;

		c_thr_exc_raise_state_id++;
		state_cnt = _MachineStateCount[flavor];
		kr = thread_getstatus_to_user(thread, flavor,
		    (thread_state_t)state,
		    &state_cnt);
		if (kr == KERN_SUCCESS) {
			if (code64) {
				kr = mach_exception_raise_state_identity(
					exc_port,
					thread_port,
					task_port,
					exception,
					code,
					codeCnt,
					&flavor,
					state, state_cnt,
					state, &state_cnt);
			} else {
				kr = exception_raise_state_identity(exc_port,
				    thread_port,
				    task_port,
				    exception,
				    small_code,
				    codeCnt,
				    &flavor,
				    state, state_cnt,
				    state, &state_cnt);
			}

			if (kr == KERN_SUCCESS) {
				if (exception != EXC_CORPSE_NOTIFY) {
					kr = thread_setstatus_from_user(thread, flavor,
					    (thread_state_t)state,
					    state_cnt);
				}
				goto out_release_right;
			}
		}

		goto out_release_right;
	}

	default:
		panic("bad exception behavior!");
		return KERN_FAILURE;
	}/* switch */

out_release_right:

	if (task_port) {
		ipc_port_release_send(task_port);
	}

	if (thread_port) {
		ipc_port_release_send(thread_port);
	}

	if (exc_port) {
		ipc_port_release_send(exc_port);
	}

	return kr;
}

/*
 * Routine: check_exc_receiver_dependency
 * Purpose:
 *      Verify that the port destined for receiving this exception is not
 *      on the current task. This would cause hang in kernel for
 *      EXC_CRASH primarily. Note: If port is transferred
 *      between check and delivery then deadlock may happen.
 *
 * Conditions:
 *		Nothing locked and no resources held.
 *		Called from an exception context.
 * Returns:
 *      KERN_SUCCESS if its ok to send exception message.
 */
kern_return_t
check_exc_receiver_dependency(
	exception_type_t exception,
	struct exception_action *excp,
	lck_mtx_t *mutex)
{
	kern_return_t retval = KERN_SUCCESS;

	if (excp == NULL || exception != EXC_CRASH) {
		return retval;
	}

	task_t task = current_task();
	lck_mtx_lock(mutex);
	ipc_port_t xport = excp[exception].port;
	if (IP_VALID(xport)
	    && ip_active(xport)
	    && task->itk_space == xport->ip_receiver) {
		retval = KERN_FAILURE;
	}
	lck_mtx_unlock(mutex);
	return retval;
}


/*
 *	Routine:	exception_triage_thread
 *	Purpose:
 *		The thread caught an exception.
 *		We make an up-call to the thread's exception server.
 *	Conditions:
 *		Nothing locked and no resources held.
 *		Called from an exception context, so
 *		thread_exception_return and thread_kdb_return
 *		are possible.
 *	Returns:
 *		KERN_SUCCESS if exception is handled by any of the handlers.
 */
kern_return_t
exception_triage_thread(
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt,
	thread_t                thread)
{
	task_t                  task;
	host_priv_t             host_priv;
	lck_mtx_t               *mutex;
	kern_return_t   kr = KERN_FAILURE;

	assert(exception != EXC_RPC_ALERT);

	/*
	 * If this behavior has been requested by the the kernel
	 * (due to the boot environment), we should panic if we
	 * enter this function.  This is intended as a debugging
	 * aid; it should allow us to debug why we caught an
	 * exception in environments where debugging is especially
	 * difficult.
	 */
	if (panic_on_exception_triage) {
		panic("called exception_triage when it was forbidden by the boot environment");
	}

	/*
	 * Try to raise the exception at the activation level.
	 */
	mutex = &thread->mutex;
	if (KERN_SUCCESS == check_exc_receiver_dependency(exception, thread->exc_actions, mutex)) {
		kr = exception_deliver(thread, exception, code, codeCnt, thread->exc_actions, mutex);
		if (kr == KERN_SUCCESS || kr == MACH_RCV_PORT_DIED) {
			goto out;
		}
	}

	/*
	 * Maybe the task level will handle it.
	 */
	task = thread->task;
	mutex = &task->itk_lock_data;
	if (KERN_SUCCESS == check_exc_receiver_dependency(exception, task->exc_actions, mutex)) {
		kr = exception_deliver(thread, exception, code, codeCnt, task->exc_actions, mutex);
		if (kr == KERN_SUCCESS || kr == MACH_RCV_PORT_DIED) {
			goto out;
		}
	}

	/*
	 * How about at the host level?
	 */
	host_priv = host_priv_self();
	mutex = &host_priv->lock;

	if (KERN_SUCCESS == check_exc_receiver_dependency(exception, host_priv->exc_actions, mutex)) {
		kr = exception_deliver(thread, exception, code, codeCnt, host_priv->exc_actions, mutex);
		if (kr == KERN_SUCCESS || kr == MACH_RCV_PORT_DIED) {
			goto out;
		}
	}

out:
	if ((exception != EXC_CRASH) && (exception != EXC_RESOURCE) &&
	    (exception != EXC_GUARD) && (exception != EXC_CORPSE_NOTIFY)) {
		thread_exception_return();
	}
	return kr;
}

/*
 *	Routine:	exception_triage
 *	Purpose:
 *		The current thread caught an exception.
 *		We make an up-call to the thread's exception server.
 *	Conditions:
 *		Nothing locked and no resources held.
 *		Called from an exception context, so
 *		thread_exception_return and thread_kdb_return
 *		are possible.
 *	Returns:
 *		KERN_SUCCESS if exception is handled by any of the handlers.
 */
kern_return_t
exception_triage(
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt)
{
	thread_t thread = current_thread();
	return exception_triage_thread(exception, code, codeCnt, thread);
}

kern_return_t
bsd_exception(
	exception_type_t        exception,
	mach_exception_data_t   code,
	mach_msg_type_number_t  codeCnt)
{
	task_t                  task;
	lck_mtx_t               *mutex;
	thread_t                self = current_thread();
	kern_return_t           kr;

	/*
	 * Maybe the task level will handle it.
	 */
	task = current_task();
	mutex = &task->itk_lock_data;

	kr = exception_deliver(self, exception, code, codeCnt, task->exc_actions, mutex);

	if (kr == KERN_SUCCESS || kr == MACH_RCV_PORT_DIED) {
		return KERN_SUCCESS;
	}
	return KERN_FAILURE;
}


/*
 * Raise an exception on a task.
 * This should tell launchd to launch Crash Reporter for this task.
 */
kern_return_t
task_exception_notify(exception_type_t exception,
    mach_exception_data_type_t exccode, mach_exception_data_type_t excsubcode)
{
	mach_exception_data_type_t      code[EXCEPTION_CODE_MAX];
	wait_interrupt_t                wsave;
	kern_return_t kr = KERN_SUCCESS;

	code[0] = exccode;
	code[1] = excsubcode;

	wsave = thread_interrupt_level(THREAD_UNINT);
	kr = exception_triage(exception, code, EXCEPTION_CODE_MAX);
	(void) thread_interrupt_level(wsave);
	return kr;
}


/*
 *	Handle interface for special performance monitoring
 *	This is a special case of the host exception handler
 */
kern_return_t
sys_perf_notify(thread_t thread, int pid)
{
	host_priv_t             hostp;
	ipc_port_t              xport;
	wait_interrupt_t        wsave;
	kern_return_t           ret;

	hostp = host_priv_self();       /* Get the host privileged ports */
	mach_exception_data_type_t      code[EXCEPTION_CODE_MAX];
	code[0] = 0xFF000001;           /* Set terminate code */
	code[1] = pid;          /* Pass out the pid */

	struct task *task = thread->task;
	xport = hostp->exc_actions[EXC_RPC_ALERT].port;

	/* Make sure we're not catching our own exception */
	if (!IP_VALID(xport) ||
	    !ip_active(xport) ||
	    task->itk_space == xport->data.receiver) {
		return KERN_FAILURE;
	}

	wsave = thread_interrupt_level(THREAD_UNINT);
	ret = exception_deliver(
		thread,
		EXC_RPC_ALERT,
		code,
		2,
		hostp->exc_actions,
		&hostp->lock);
	(void)thread_interrupt_level(wsave);

	return ret;
}

#if defined(ARM64_BOARD_SUMIRE)
#include <mach/arm/thread_status.h>
#include <vm/vm_map.h>
#include <vm/vm_shared_region.h>
#include <kern/clock.h>

/* CoreFoundation 16H81, __cf_except_bt. Accept only the list of return
 * addresses. Do not forward user strings or pointers outside shared text. */
static unsigned
s50_parse_cf(const char *buf, unsigned size, uint32_t slide, uint64_t pcs[32])
{
    if (!size || buf[0]!='(') return 0;
    unsigned i=1,n=0;
    while (i<size && n<32) {
        if (size-i<4 || buf[i]!='0' || buf[i+1]!='x') return 0;
        i+=2;
        unsigned digits=0;
        uint64_t pc=0;
        while (i<size && buf[i]!=' ' && buf[i]!=')') {
            unsigned ch=(unsigned char)buf[i++];
            if (++digits>16) return 0;
            if (ch>='0' && ch<='9') ch-='0';
            else if (ch>='a' && ch<='f') ch=ch-'a'+10;
            else if (ch>='A' && ch<='F') ch=ch-'A'+10;
            else return 0;
            pc=pc*16+ch;
        }
        if (!digits || i>=size || (pc&3)) return 0;
        uint64_t addr=pc-slide;
        if (addr>=0x180000000ULL && addr<0x1aeffc000ULL)
            pcs[n++]=pc;
        if (buf[i++]==')') return n;
    }
    return n==32 ? n : 0;
}

/* Каждый индекс имеет одно имя процесса и одну постоянную метку.
 * Первые десять форматов сохраняют прежние строки для проверки сборки. */
struct s69_kind { const char *name,*tag; };
static const struct s69_kind s69_kinds[]={
    {"Preferences","pref"},
    {"SpringBoard","sb"},
    {"MobileSlideShow","photo"},
    {"assetsd","asset"},
    {"mediaserverd","media"},
    {"PhotosWidget","widget"},
    {"itunescloudd","itunes"},
    {"Calculator","calc"},
    {"Contacts","contacts"},
    {"Stocks","stocks"},
    {"Reminders","reminders"},
    {"AppleTV","tv"},
    {"contactsd","contactsd"},
    {"dataaccessd","dataaccess"},
    {"accountsd","accounts"},
    {"Home","home"},
    {"Compass","compass"},
    {"medialibraryd","library"},
    {"MobileNotes","notes"},
    {"Music","music"},
    {"MobileMail","mail"},
    {"Maps","maps"},
    {"Weather","weather"},
    {"Files","files"},
    {"Books","books"},
    {"FindMyFriends","friends"},
    {"Bridge","bridge"},
    {"Podcasts","podcasts"},
    {"News","news"},
    {"Camera","camera"},
};
static void
s50_prefthrow(vm_map_t map, uint32_t slide, uint64_t tick, unsigned kind)
{
    static const unsigned char id16H81[16]={
        0x52,0x39,0x54,0x38,0xe2,0xc6,0x36,0x04,
        0x93,0x9d,0x3c,0x76,0x34,0xd1,0x6f,0xbd
    };
    unsigned char uuid[16];
    uint64_t pcs[32];
    char raw[704];
    unsigned code=1,n=0;
    if (vm_map_read_user(map,0x180000058ULL+slide,uuid,sizeof(uuid))==KERN_SUCCESS &&
        !memcmp(uuid,id16H81,sizeof(uuid))) {
        code=2;
        if (vm_map_read_user(map,0x1b8437b58ULL+slide,raw,sizeof(raw))==KERN_SUCCESS) {
            n=s50_parse_cf(raw,sizeof(raw),slide,pcs);
            code=n ? 0 : 3;
        }
    }
    /* Each serial record is limited to 255 bytes, including its newline.
     * Keep the first 16 complete shared-cache frames. */
    if (n>16) n=16;
    char line[252];
    int k;
    if (kind>=10)
        k=snprintf(line,sizeof(line),"Sumire %sthrow tick=%llu slide=%x code=%u n=%u bt:",
            s69_kinds[kind].tag,tick,slide,code,n);
    else k=snprintf(line,sizeof(line),
        kind==7 ? "Sumire calcthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==8 ? "Sumire contactsthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==9 ? "Sumire stocksthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==6 ? "Sumire itunesthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==5 ? "Sumire widgetthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==4 ? "Sumire mediathrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==3 ? "Sumire assetthrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==2 ? "Sumire photothrow tick=%llu slide=%x code=%u n=%u bt:" :
        kind==1 ? "Sumire sbthrow tick=%llu slide=%x code=%u n=%u bt:" :
                 "Sumire prefthrow tick=%llu slide=%x code=%u n=%u bt:",tick,slide,code,n);
    for (unsigned i=0;i<n && k>0 && (unsigned)k+18<sizeof(line);i++)
        k+=snprintf(line+k,sizeof(line)-k," %llx",pcs[i]);
    printf("%s\n",line);
}

/* Только аппаратные адреса стека текущего потока. Для SIGSEGV и SIGBUS
 * __cf_except_bt не используется, поскольку исключения ObjC могло не быть. */
void sumire_ui_fault(const char *name,int pid,unsigned sig);
void
sumire_ui_fault(const char *name,int pid,unsigned sig)
{
    enum { kinds=sizeof s69_kinds/sizeof s69_kinds[0] };
    static unsigned reports[kinds][2];
    if (!name || pid<=0 || (sig!=6 && sig!=10 && sig!=11)) return;
    unsigned kind=0;
    while (kind<kinds && strcmp(name,s69_kinds[kind].name)) ++kind;
    if (kind==kinds || __atomic_fetch_add(&reports[kind][sig!=6],1u,__ATOMIC_RELAXED)>=4) return;
    thread_t th=current_thread();
    arm_saved_state_t *state=find_user_regs(th);
    if (!state || !is_saved_state64(state)) return;
    task_t task=current_task();
    uint64_t fp=get_saved_state_fp(state),sp=get_saved_state_sp(state);
    uint64_t pc=get_saved_state_pc(state),lr=get_saved_state_lr(state);
    vm_shared_region_t region=vm_shared_region_get(task);
    uint32_t slide=region ? vm_shared_region_get_slide(region) : 0;
    if (region) vm_shared_region_deallocate(region);
    vm_map_t map=get_task_map(task);
    uint64_t tick=mach_absolute_time();
    if (sig==6) s50_prefthrow(map,slide,tick,kind);
    char line[252];
    int n;
    if (sig!=6) {
        if ((pc&3) || (lr&3) || pc-slide<0x180000000ULL || pc-slide>=0x1aeffc000ULL ||
            lr-slide<0x180000000ULL || lr-slide>=0x1aeffc000ULL) return;
        n=snprintf(line,sizeof(line),
            "Sumire fault k=%u pid=%d sig=%u tick=%llu slide=%x pc=%llx lr=%llx bt:",
            kind,pid,sig,tick,slide,pc,lr);
    } else if (kind>=10) {
        n=snprintf(line,sizeof(line),"Sumire %sabort tick=%llu slide=%x pc=%llx lr=%llx bt:",
            s69_kinds[kind].tag,tick,slide,pc,lr);
    } else n=snprintf(line,sizeof(line),
        kind==7 ? "Sumire calcabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==8 ? "Sumire contactsabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==9 ? "Sumire stocksabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==6 ? "Sumire itunesabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==5 ? "Sumire widgetabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==4 ? "Sumire mediaabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==3 ? "Sumire assetabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==2 ? "Sumire photoabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
        kind==1 ? "Sumire sbabort tick=%llu slide=%x pc=%llx lr=%llx bt:" :
                 "Sumire prefabort tick=%llu slide=%x pc=%llx lr=%llx bt:",
        tick,slide,pc,lr);
    uint64_t start=mach_absolute_time();
    for (unsigned i=0;i<32 && fp && !(fp&7) && fp>=sp && fp-sp<=1048576ULL;i++) {
        uint64_t frame[2];
        if (n<0 || (unsigned)n+18>=sizeof(line) ||
            mach_absolute_time()-start>76800 ||
            vm_map_read_user(map,fp,frame,sizeof(frame))!=KERN_SUCCESS) break;
        if (sig==6 || (!(frame[1]&3) && frame[1]-slide>=0x180000000ULL &&
            frame[1]-slide<0x1aeffc000ULL))
            n+=snprintf(line+n,sizeof(line)-n," %llx",frame[1]);
        if (frame[0]<=fp) break;
        fp=frame[0];
    }
    printf("%s\n",line);
}

/* Low volume UI sampler. Take the first thread only, with a per-call
 * register snapshot. Do not touch the static full-dump scratch space. */
void sumire_ui_first_thread(task_t task, const char *name, int pid);
void
sumire_ui_first_thread(task_t task, const char *name, int pid)
{
	uint64_t pc = 0, lr = 0, fp = 0, tid = 0;
	thread_t th;
	task_lock(task);
	queue_iterate(&task->threads, th, thread_t, task_threads) {
		arm_saved_state_t *ss = find_user_regs(th);
		if (ss && is_saved_state64(ss)) {
			tid = thread_tid(th);
			pc = get_saved_state_pc(ss);
			lr = get_saved_state_lr(ss);
			fp = get_saved_state_fp(ss);
		}
		break;
	}
	if (!tid) {
		task_unlock(task);
		return;
	}
	vm_map_t map = get_task_map(task);
	vm_map_reference(map);
	task_unlock(task);
	vm_shared_region_t region = vm_shared_region_get(task);
	uint32_t slide = region ? vm_shared_region_get_slide(region) : 0;
	if (region)
		vm_shared_region_deallocate(region);
	char line[400];
	int n = snprintf(line, sizeof(line),
	    "Sumire stack %s t0 tid=%llu pc=%llx lr=%llx bt:", name, tid, pc, lr);
	uint64_t start = mach_absolute_time();
	for (unsigned depth = 0; depth < 16 && fp && !(fp & 7u); depth++) {
		uint64_t frame[2];
		if (n < 0 || (unsigned)n + 18 >= sizeof(line) ||
		    mach_absolute_time() - start > 38400 ||
		    vm_map_read_user(map, fp, frame, sizeof(frame)) != KERN_SUCCESS)
			break;
		n += snprintf(line + n, sizeof(line) - n, " %llx", frame[1]);
		if (frame[0] <= fp || frame[0] - fp > 1024 * 1024)
			break;
		fp = frame[0];
	}
	vm_map_deallocate(map);
	printf("Sumire stack %s[%d] slide=%x threads=1\n%s\n", name, pid, slide, line);
}


void sumire_stack_task(task_t task, const char *name, int pid);

void
sumire_stack_task(task_t task, const char *name, int pid)
{
	/* Only one sampler mode runs per boot; callbacks serialize task visits. */
	static struct {
		uint64_t pc, lr, sp, fp, tid;
	} stacks[96];

	unsigned count = 0;
	thread_t thread;
	task_lock(task);
	queue_iterate(&task->threads, thread, thread_t, task_threads) {
		arm_saved_state_t *state = find_user_regs(thread);
		if (!state || !is_saved_state64(state))
			continue;
		stacks[count].tid = thread_tid(thread);
		stacks[count].pc = get_saved_state_pc(state);
		stacks[count].lr = get_saved_state_lr(state);
		stacks[count].sp = get_saved_state_sp(state);
		stacks[count].fp = get_saved_state_fp(state);
		if (++count == sizeof(stacks) / sizeof(stacks[0]))
			break;
	}

	vm_map_t map = get_task_map(task);
	vm_map_reference(map);
	task_unlock(task);

	vm_shared_region_t region = vm_shared_region_get(task);
	uint32_t slide = region ? vm_shared_region_get_slide(region) : 0;
	if (region)
		vm_shared_region_deallocate(region);
	printf("Sumire stack %s[%d] slide=%x threads=%u\n", name, pid, slide, count);
/* iOS 12.5.7: libc++abi stores its abort text pointer in __crash_info + 8. */
if (slide && strcmp(name, "securityd") == 0) {
	uint64_t annotation[2];
	const uint64_t address = 0x1b828d240ULL + slide;
	if (vm_map_read_user(map, address, annotation, sizeof(annotation)) == KERN_SUCCESS &&
	    annotation[0] == 5 && annotation[1] != 0) {
		char note[192];
		unsigned n = 0;
		while (n < sizeof(note) - 1) {
			char byte;
			if (vm_map_read_user(map, annotation[1] + n, &byte, 1) != KERN_SUCCESS || !byte)
				break;
			note[n++] = byte >= ' ' && byte <= '~' ? byte : ' ';
		}
		note[n] = '\0';
		if (n)
			printf("Sumire securityd crash note: %s\n", note);
	}
}
	for (unsigned i = 0; i < count; i++) {
		char line[440];
		uint64_t fp = stacks[i].fp;
		int n = snprintf(line, sizeof(line), "Sumire stack %s t%u tid=%llu pc=%llx lr=%llx sp=%llx bt:",
		    name, i, stacks[i].tid, stacks[i].pc, stacks[i].lr, stacks[i].sp);
		for (unsigned depth = 0; depth < 14 && fp && !(fp & 7u); depth++) {
			uint64_t frame[2];
			if (vm_map_read_user(map, fp, frame, sizeof(frame)) != KERN_SUCCESS)
				break;
			n += snprintf(line + n, sizeof(line) - n, " %llx", frame[1]);
			if (frame[0] <= fp || frame[0] - fp > 1024 * 1024)
				break;
			fp = frame[0];
		}
		printf("%s\n", line);
	}
	vm_map_deallocate(map);

}

#endif
