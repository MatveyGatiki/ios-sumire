/*
 * Built-in IOMobileFramebuffer for OnePlus 2 (MSM8994):
 * The continuous-splash framebuffer (1080x1920 BGRA at 0x03401000 in RAM,
 * scanned out by MDP5 hardware) as the main display, driven by CoreAnimation's
 * CPU renderer.
 *
 * IOMobileFramebuffer.framework counts /arm-io children with
 * device_type "display-subsystem", waits for services matching
 * IOServiceMatching("IOMobileFramebuffer"), opens each with type 0 and
 * reads canvas-width/canvas-height from the service's provider.
 * AppleCLCD matches the /arm-io/disp0 nub.
 *
 * User client selectors used by CoreAnimation:
 *   3  GetLayerDefaultSurface [layer, ?] -> [IOSurface port name]
 *   4  SwapBegin -> [swap id]
 *   5  SwapEnd, struct 0x46c: +0x50 swap id, +0x54 IOSurface id per layer
 *      (4 layers), +0x64 rect a / +0xc4 rect b per layer (int x,y,w,h),
 *      +0x104 enabled layer mask
 *   6  SwapWait, 7 GetID, 8 GetDisplaySize -> [w, h],
 *   12 RequestPowerChange [state]: 0 = display off, else on
 *   18 IsMainDisplay, 28 GetDotPitch,
 *   72 Enable/DisableNotifications [func, refcon, type, 0]
 *
 * SwapEnd records the swap; vsync timer presents frames into panel memory
 * at a throttled rate (boot-arg op2fb_hz, default 15 Hz) to prevent single-core
 * CPU starvation.
 */
#include "OP2Surface.h"
#include "OP2GPU.h"
#include "op2_rpm.h"

#if defined(ARM64_BOARD_CONFIG_MSM8994)
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/system.h>
#include <pexpert/pexpert.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <sys/proc.h>
#include "apple_logo.h"

/*
 * G5b: with CoreAnimation on the GPU (metal=2 or more), a surface's pages are written by the GPU, which does not see
 * the CPU's caches, and read by the CPU here through a cached mapping. Clean+invalidate the range first, so the CPU
 * reads what the GPU wrote (round g5b-11: after the first frame the panel kept showing stale cached pixels, and the
 * phone looked frozen while backboardd drew new frames), and no dirty line from the CPU lands on top of it later.
 */
static inline void
op2_civac(vm_offset_t va, vm_size_t size)
{
	vm_offset_t addr = va & ~63ULL;
	vm_offset_t end = (va + size + 63ULL) & ~63ULL;
	__asm__ volatile("dsb sy" ::: "memory");
	while (addr + 256 <= end) {
		__asm__ volatile(
			"dc civac, %0\n"
			"dc civac, %1\n"
			"dc civac, %2\n"
			"dc civac, %3\n"
			: : "r"(addr), "r"(addr + 64), "r"(addr + 128), "r"(addr + 192) : "memory");
		addr += 256;
	}
	while (addr < end) {
		__asm__ volatile("dc civac, %0" : : "r"(addr) : "memory");
		addr += 64;
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

static bool
op2_gpu_renders(void)
{
	static int cached = -1;
	if (cached < 0) {
		uint32_t metal_level = 0;
		PE_parse_boot_argn("metal", &metal_level, sizeof(metal_level));
		cached = metal_level >= 2;
	}
	return cached != 0;
}

#ifndef IOMallocData
#define IOMallocData(sz) IOMalloc(sz)
#endif
#ifndef IOFreeData
#define IOFreeData(p, sz) IOFree((p), (sz))
#endif

extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);

static const volatile uint32_t *s45_mmcc;
static uint64_t op2_fb_last_kick = 0;
static uint64_t op2_fb_kick_count = 0;
static uint64_t op2_fb_present_count; /* moved up: vsyncFired timeline reads it */
class AppleCLCD; /* fwd: full type below, before use */
static AppleCLCD *op2_fb_instance = NULL; /* set in start(), for deadline dump */
static uint32_t op2_fb_last_shown = 0;    /* mirror of present()'s sLastShown */
#if defined(ARM64_BOARD_SUMIRE)
extern "C" int sumire_clearpad_sample(uint64_t *out, unsigned mode);
#endif

static uint64_t op2_fb_boot_pipeline[13];

static void
op2_fb_read_pipeline(uint64_t *out, volatile uint32_t *pipe,
    volatile uint32_t *ctl, volatile uint32_t *dsi, uint32_t flushBit)
{
	out[0] = pipe ? pipe[0x14 / 4] : 0;
	out[1] = pipe ? pipe[0x00 / 4] : 0;
	out[2] = pipe ? pipe[0x24 / 4] : 0;
	out[3] = pipe ? pipe[0x30 / 4] : 0;
	out[4] = pipe ? pipe[0x34 / 4] : 0;
	out[5] = ctl ? ctl[0x00 / 4] : 0;
	out[6] = ctl ? ctl[0x14 / 4] : 0;
	out[7] = ctl ? ctl[0x18 / 4] : 0;
	out[8] = dsi ? dsi[0x00 / 4] : 0;
	out[9] = dsi ? dsi[0x3c / 4] : 0;
	out[10] = dsi ? dsi[0x80 / 4] : 0;
	out[11] = dsi ? dsi[0x84 / 4] : 0;
	out[12] = flushBit;
}
static uint64_t op2_fb_last_direct_phys = 0; /* physical address of presented surface */
static uint8_t op2_fb_last_rec[0x278];    /* last swap record, for deadline dump */
static uint32_t op2_fb_last_nz = 0;       /* its sampled content */
static uint64_t op2_fb_last_pc = 0;

static void
op2_fb_kick_panel(volatile uint32_t *ctl, uint32_t pipeFlushBit)
{
	if (ctl == NULL) {
		return;
	}
	uint64_t now = mach_absolute_time();
	/* Spacing to ensure previous DSI transfer finished (60 Hz = ~16.6 ms = 320,000 ticks) */
	if (op2_fb_last_kick != 0) {
		uint64_t diff = now - op2_fb_last_kick;
		if (diff < 280000ULL) {
			uint64_t wait_ticks = 280000ULL - diff;
			uint32_t us = (uint32_t)((wait_ticks * 10) / 192);
			if (us > 15000) {
				us = 15000;
			}
			if (us > 0) {
				IODelay(us);
			}
		}
	}
	op2_fb_last_kick = mach_absolute_time();
	op2_fb_kick_count++;

	__asm__ volatile("dsb sy" ::: "memory");
	ctl[0x18 / 4] = 0x00020041u | pipeFlushBit; /* Preserve existing flush bits and include the active pipe. */
	__asm__ volatile("dsb sy" ::: "memory");
	ctl[0x1c / 4] = 1;                       /* CTL0_START: kick DSI command-mode transfer */
	__asm__ volatile("dsb sy" ::: "memory");
}

enum {
	kOP2FBGetLayerDefaultSurface  = 3,
	kOP2FBSwapBegin               = 4,
	kOP2FBSwapEnd                 = 5,
	kOP2FBSwapWait                = 6,
	kOP2FBGetID                   = 7,
	kOP2FBGetDisplaySize          = 8,
	kOP2FBRequestPowerChange      = 12,
	kOP2FBIsMainDisplay           = 18,
	kOP2FBGetDotPitch             = 28,
	kOP2FBSurfaceIsReplaceable    = 49,
	kOP2FBNotifications           = 72,
	kOP2FBChangeFrameInfo         = 73,
	kOP2FBSupportedFrameInfo      = 74,
	kOP2FBDebugCopyPanel          = 96,   /* OP2 debug: the panel's front buffer (what is on screen) -> caller */
};

#define OP2_FB_SWAP_REC_SIZE          0x46c
#define OP2_FB_LAYERS                 4
#define OP2_FB_NOTIFY_TYPES           8
#define OP2_FB_NOTIFY_VSYNC           5
#define OP2_FB_VSYNC_US               16667   /* 60 Hz */
#define OP2_FB_DOT_PITCH              401     /* ppi, 5.5" 1080x1920 */
#define OP2_FB_FORMAT_BGRA            0x42475241
#define OP2_FB_DEFAULT_PHYS           0x03401000ULL
#define OP2_FB_DEFAULT_WIDTH          1080
#define OP2_FB_DEFAULT_HEIGHT         1920
#define OP2_FB_DEFAULT_ROWBYTES       4352    /* 1088 * 4 */

class IOAcceleratorES : public IOService {
	OSDeclareDefaultStructors(IOAcceleratorES);
};
OSDefineMetaClassAndStructors(IOAcceleratorES, IOService);

class AGXAccelerator : public IOAcceleratorES {
	OSDeclareDefaultStructors(AGXAccelerator);
public:
	virtual IOReturn newUserClient(task_t owningTask, void *securityID,
	    UInt32 type, OSDictionary *properties,
	    IOUserClient **handler) APPLE_KEXT_OVERRIDE;
	virtual IOReturn newUserClient(task_t owningTask, void *securityID,
	    UInt32 type, IOUserClient **handler) APPLE_KEXT_OVERRIDE;
};
OSDefineMetaClassAndStructors(AGXAccelerator, IOAcceleratorES);

IOReturn
AGXAccelerator::newUserClient(task_t owningTask, void *securityID,
    UInt32 type, OSDictionary *properties,
    IOUserClient **handler)
{
	OP2GPU *gpu = OP2GPU::getInstance();
	if (gpu) {
		return gpu->newUserClient(owningTask, securityID, type, properties, handler);
	}
	return kIOReturnNotReady;
}

IOReturn
AGXAccelerator::newUserClient(task_t owningTask, void *securityID,
    UInt32 type, IOUserClient **handler)
{
	return newUserClient(owningTask, securityID, type, NULL, handler);
}

class IOMobileFramebuffer : public IOService {
	OSDeclareDefaultStructors(IOMobileFramebuffer);
};

OSDefineMetaClassAndStructors(IOMobileFramebuffer, IOService);

class IOMobileFramebufferUserClient;

class AppleCLCD : public IOMobileFramebuffer {
	OSDeclareDefaultStructors(AppleCLCD);

	IOWorkLoop         *fWorkLoop;
	IOTimerEventSource *fVsync;
	uint64_t            fVsyncCount;

	static void vsyncFired(OSObject *owner, IOTimerEventSource *sender);

public:
	uint64_t      fPhys;
	uint32_t      fWidth, fHeight, fRowBytes;
	uintptr_t     fPixels;          /* kernel mapping of the panel memory */
	IOMemoryMap  *fMap;
	OP2Surface   *fSurface;         /* the panel memory as an IOSurface */
	IOLock       *fLock;            /* swaps and client list */
	OSArray      *fClients;
	uint32_t      fSwapID;
	bool          fConsolePaused;
	uint8_t       fPresentRecord[OP2_FB_SWAP_REC_SIZE]; /* workloop-only */
	uint8_t       fPending[OP2_FB_SWAP_REC_SIZE];     /* latest swap, not yet shown */
	uint64_t fVolumeWindowStart, fLastSubmission, fMaxGap;
    unsigned fActiveWindows;
    bool fVolumeTouch, fVolumeFrame;
    uint64_t fGestureLastInput, fGestureStart, fGesturePresents, fGestureKicks;
    unsigned fGestureEvents, fGestureSwaps;
    bool fLab, fFingerDown, fFirstSwap, fFirstKick, fNeedBlank;
    bool fGoodBottom, fShortHold;
    uint32_t fAction, fActionSwap, fFlipSwap, fMerged, fHeld, fReplaced, fThin;
    uint64_t fActionAt, fActionLast, fNextSample, fLastSample;
    uint64_t fWakeAt, fLightAt, fHoldUntil;
    void noteKick(uint32_t swapID);
    bool          fDirty;
	uint32_t      fFlushTicks;      /* vsync ticks between panel copies */
	bool          fPowerOff;        /* RequestPowerChange(0) */
	uint32_t      fFadeStep;        /* fade-out steps done while off */
	volatile uint32_t *fMdpCtl;
	volatile uint32_t *fMdpPP;
	volatile uint32_t *fDsi0;
	volatile uint32_t *fActivePipe;
	uint32_t           fPipeFlushBit;
	bool               fPipeHasScaler;   /* VIG pipes can downscale in hardware (MDP5 QSEED phase-step) */

	uint64_t      fBootStartMachTime;
	uint32_t      fLastProgressPct;
	bool          fUserlandTookOver;
	bool          fClientUI;             /* op2fb_client_ui: show client surfaces when server is blank */

	/*
	 * Double-buffered panel scanout. Buffer 0 is the LK splash memory
	 * (fPhys), buffer 1 a carveout slot. present() always writes the
	 * buffer the panel is NOT reading, then flips VIG0 SRC0 and kicks,
	 * so a DSI transfer never reads a half-written frame (the old
	 * "half the screen is stale/blank" tearing).
	 */
	uint64_t            fBufPhys[2];
	uintptr_t           fBufPixels[2];
	IOMemoryDescriptor *fBufMem;
	OP2Surface         *fReadbackSurface;
	uint64_t            fReadbackSurfacePhys;
	IOMemoryMap        *fBufMap;
	uint32_t            fFrontBuf;
	bool                fDoubleBuffer;

	/* Swap completion: SwapEnd arms an immediate present; SwapWait
	 * blocks the render server until its frame has left its buffer. */
	IOTimerEventSource *fPresentNow;
	uint32_t            fLastSwapEndID;
	uint32_t            fCompletedSwapID;
	bool                fSwapWaitEnabled;

	/* 2026-11-17 flash fix: copy at swap time, flip+kick when the DSI
	 * spacing allows. fEarlyCopy is set by presentPending for one present()
	 * call; that call either copies into the back buffer and leaves the
	 * flip pending (fFlipPending) or refuses (fEarlyRejected). */
	bool                fEarlyCopy;
	bool                fEarlyRejected;
	bool                fFlipPending;
	uint32_t            fFlipIdx;
	uintptr_t           fFlipPixels;
	uint64_t            fFlipPhys;
	void flipAndKick(void);

	static void presentNowFired(OSObject *owner, IOTimerEventSource *sender);
	void presentPending(void);

	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	void addClient(IOMobileFramebufferUserClient *client);
	void removeClient(IOMobileFramebufferUserClient *client);
	void swap(const uint8_t *rec);
	void present(const uint8_t *rec);
	void setReadbackSurface(OP2Surface *surface, uint64_t phys);
	void drawProgressBar(uint32_t percent);
};

OSDefineMetaClassAndStructors(AppleCLCD, IOMobileFramebuffer);

class IOMobileFramebufferUserClient : public IOUserClient {
	OSDeclareDefaultStructors(IOMobileFramebufferUserClient);

public:
	AppleCLCD          *fFB;
	task_t              fTask;
	mach_port_t         fPort;
	io_user_reference_t fFunc[OP2_FB_NOTIFY_TYPES];
	io_user_reference_t fRefcon[OP2_FB_NOTIFY_TYPES];

	bool initWithTask(task_t owningTask, void *securityID, UInt32 type) APPLE_KEXT_OVERRIDE;
	bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
	IOReturn clientClose(void) APPLE_KEXT_OVERRIDE;
	IOReturn registerNotificationPort(mach_port_t port, UInt32 type,
	    io_user_reference_t refCon) APPLE_KEXT_OVERRIDE;
	IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target,
	    void *reference) APPLE_KEXT_OVERRIDE;
	void notify(uint32_t type, const uint64_t *values, uint32_t count);
};

OSDefineMetaClassAndStructors(IOMobileFramebufferUserClient, IOUserClient);

void
AppleCLCD::drawProgressBar(uint32_t percent)
{
	if (fPixels == 0) return;
	uint8_t *fb = (uint8_t *)fPixels;

	int32_t bar_w = 440;
	int32_t bar_h = 12;
	int32_t bx0 = (int32_t)(fWidth / 2) - (bar_w / 2); /* 540 - 220 = 320 */
	int32_t by0 = 1030;
	int32_t bx1 = bx0 + bar_w;                          /* 760 */
	int32_t by1 = by0 + bar_h;                          /* 1042 */
	if (percent > 100) percent = 100;
	int32_t fill_x = bx0 + (bar_w * (int32_t)percent) / 100;

	int32_t cr = bar_h / 2; /* 6 px radius */
	int32_t cy = by0 + cr;
	int32_t lcx = bx0 + cr;
	int32_t rcx = bx1 - cr;

	for (int32_t y = by0; y < by1; y++) {
		if (y < 0 || y >= (int32_t)fHeight) continue;
		uint32_t *row = (uint32_t *)(void *)(fb + (uint32_t)y * fRowBytes);
		for (int32_t x = bx0; x < bx1; x++) {
			if (x < 0 || x >= (int32_t)fWidth) continue;
			bool inside = true;
			if (x < lcx) {
				int32_t dx = x - lcx;
				int32_t dy = y - cy;
				if (dx * dx + dy * dy > cr * cr) inside = false;
			} else if (x > rcx) {
				int32_t dx = x - rcx;
				int32_t dy = y - cy;
				if (dx * dx + dy * dy > cr * cr) inside = false;
			}
			if (inside) {
				if (x <= fill_x) {
					row[x] = 0xFFFFFFFFu;
				} else {
					row[x] = 0xFF3A3A3Cu;
				}
			}
		}
	}
	__asm__ volatile("dsb sy" ::: "memory");
	op2_fb_kick_panel(fMdpCtl, fPipeFlushBit);
}

extern "C" void
op2_fb_kick_panel_external(void)
{
	if (op2_fb_instance != NULL && op2_fb_instance->fMdpCtl != NULL) {
		__asm__ volatile("dsb sy" ::: "memory");
		op2_fb_kick_panel(op2_fb_instance->fMdpCtl, op2_fb_instance->fPipeFlushBit);
	}
}

static void op2_cpu_boost(void);
static void
op2_cpu_boost_thread(__unused void *param, __unused wait_result_t wr)
{
	IOSleep(20000);
	op2_cpu_boost();
	/* returning from a kernel thread's entry terminates it */
}

extern "C" void op2_threaddump_start(void);

/*
 * Effective CPU clock: count core cycles (PMCCNTR_EL0) across 10 ms of the
 * 19.2 MHz generic timer. Nothing in this port programs the A53 PLL, so the
 * cores run at whatever LK left them at; this tells us what that is.
 * Disable with boot-arg op2_cpumhz=0.
 */
extern "C" uint32_t op2_measure_cpu_mhz(void);
extern "C" uint32_t op2_cpu_mhz_now;
uint32_t op2_cpu_mhz_now = 0;   /* last measurement, shown on every OP2 TOP line */
extern "C" uint32_t
op2_measure_cpu_mhz(void)
{
	uint32_t enable = 1;
	PE_parse_boot_argn("op2_cpumhz", &enable, sizeof(enable));
	if (enable == 0) {
		return 0;
	}
	boolean_t istate = ml_set_interrupts_enabled(FALSE);
	uint64_t pmcr = 0;
	__asm__ volatile("mrs %0, PMCR_EL0" : "=r"(pmcr));
	__asm__ volatile("msr PMCR_EL0, %0" : : "r"(pmcr | 1ULL | (1ULL << 2)));
	__asm__ volatile("msr PMCNTENSET_EL0, %0" : : "r"(1ULL << 31));
	__asm__ volatile("isb" ::: "memory");
	uint64_t c0 = 0, c1 = 0;
	uint64_t t0 = mach_absolute_time();
	__asm__ volatile("mrs %0, PMCCNTR_EL0" : "=r"(c0));
	while (mach_absolute_time() - t0 < 192000ULL) {
		/* spin 10 ms */
	}
	uint64_t t1 = mach_absolute_time();
	__asm__ volatile("mrs %0, PMCCNTR_EL0" : "=r"(c1));
	ml_set_interrupts_enabled(istate);
	if (t1 <= t0) {
		return 0;
	}
	op2_cpu_mhz_now = (uint32_t)(((c1 - c0) * 192ULL) / ((t1 - t0) * 10ULL));
	return op2_cpu_mhz_now;
}

/*
 * A53 cluster 768 -> 1536 MHz, the way stock Linux does it:
 *   LK leaves PLL0 at 1536 MHz (L=0x50) feeding the CPUs through the /2
 *   post-divider (LF mux sel 2), with APC0 (PM8994 S8, FTS2 range0) at the
 *   NOMINAL-corner 1.0 V. 1536 MHz is fuse corner 4 (TURBO):
 *   1. vote VDD_MX (smpa2) to SUPER_TURBO via RPM (cpr vdd-mx-corner-map),
 *   2. APC0 -> 1.145 V (stock open-loop TURBO PVS voltage) via the
 *      system-cci SAW2 VCTL; must be confirmed by PMIC_STS,
 *   3. HF mux sel 3 = PLL0 undivided.
 * Every precondition is checked; any surprise aborts before step 3.
 * boot-arg op2_cpuboost=0 disables.
 */
/*
 * Thermal throttle (op2_snapshot.c op2_thermal_thread): back to the LK clock path (PLL0 /2, 768 MHz) and up again.
 * Lowering the clock at the TURBO voltage is always safe; the voltage stays where the boost put it.
 */
static volatile uint32_t *op2_boost_glb, *op2_boost_saw;
static uint32_t op2_boost_mux_fast, op2_boost_mux_slow, op2_vlevel_fast, op2_vlevel_slow;

static bool
op2_apc0_set_vlevel(uint32_t v)
{
	op2_boost_saw[0x1c / 4] = v;
	__asm__ volatile("dsb sy" ::: "memory");
	for (int i = 0; i < 500; i++) {
		if ((op2_boost_saw[0x14 / 4] & 0xff) == v) {
			return true;
		}
		IODelay(1);
	}
	return false;
}

/*
 * Thermal throttle (op2_snapshot.c op2_thermal_thread). On: clock down to the LK path (PLL0 /2, 768 MHz) FIRST, then
 * APC0 back to LK's voltage -- round fable-45 showed the A53 cores (TSENS 7..10) still climbing at idle at 768 MHz
 * with the TURBO 1.145 V left on: leakage, not load. Off: voltage up and confirmed FIRST, then the clock; if the
 * PMIC does not confirm, the clock stays down.
 */
extern "C" int op2_cpu_set_throttle(int on);
extern "C" int
op2_cpu_set_throttle(int on)
{
	if (op2_boost_glb == NULL) {
		return 0;   /* never boosted: already at 768 MHz and LK's voltage */
	}
	if (on) {
		op2_boost_glb[0x54 / 4] = op2_boost_mux_slow;
		__asm__ volatile("dsb sy; isb" ::: "memory");
		IODelay(10);
		if (op2_vlevel_slow && !op2_apc0_set_vlevel(op2_vlevel_slow)) {
			IOLog("OP2 THERM: APC0 did not confirm vlevel 0x%x\n", op2_vlevel_slow);
		}
	} else {
		if (!op2_apc0_set_vlevel(op2_vlevel_fast)) {
			IOLog("OP2 THERM: APC0 did not confirm TURBO vlevel 0x%x: staying at 768 MHz\n", op2_vlevel_fast);
			return (int)op2_measure_cpu_mhz();
		}
		IODelay(300);   /* slew up, as the boost does */
		op2_boost_glb[0x54 / 4] = op2_boost_mux_fast;
		__asm__ volatile("dsb sy; isb" ::: "memory");
		IODelay(10);
	}
	return (int)op2_measure_cpu_mhz();
}

extern "C" uint32_t op2_measure_cpu_mhz(void);
static void
op2_cpu_boost(void)
{
	uint32_t en = 1;
	PE_parse_boot_argn("op2_cpuboost", &en, sizeof(en));
	if (en == 0) {
		IOLog("OP2 BOOST: disabled by boot-arg\n");
		return;
	}
	volatile uint32_t *pll = (volatile uint32_t *)ml_io_map(0xf9015000, 0x1000);
	volatile uint32_t *glb = (volatile uint32_t *)ml_io_map(0xf900d000, 0x1000);
	volatile uint32_t *saw = (volatile uint32_t *)ml_io_map(0xf9065000, 0x1000);
	if (pll == NULL || glb == NULL || saw == NULL) {
		IOLog("OP2 BOOST: abort: map failed\n");
		return;
	}
	uint32_t mode = pll[0x00 / 4], l = pll[0x04 / 4], user = pll[0x10 / 4];
	uint32_t mux = glb[0x54 / 4];
	uint32_t acc0 = glb[0x84 / 4], acc1 = glb[0x88 / 4], acc2 = glb[0x8c / 4], acc3 = glb[0x90 / 4];
	uint32_t sawid = saw[0x04 / 4], sawver = saw[0xfd0 / 4];
	IOLog("OP2 BOOST: pre: PLL0 MODE=%08x L=%08x USER=%08x MUX=%08x ACC=%x/%x/%x/%x SAW ID=%08x VER=%08x\n",
	    mode, l, user, mux, acc0, acc1, acc2, acc3, sawid, sawver);
	if (!(mode & 0x80000000u) || l != 0x50 || !(user & 0x8u) ||
	    ((mux >> 3) & 3) != 0 || ((mux >> 1) & 3) != 2) {
		IOLog("OP2 BOOST: abort: clock tree not in the expected LK state\n");
		return;
	}
	if ((acc0 | acc1 | acc2 | acc3) != 0) {
		IOLog("OP2 BOOST: abort: mem-acc not at nominal/turbo setting\n");
		return;
	}
	if (!((sawid >> 2) & 1) || (sawver >> 28) != 3) {
		IOLog("OP2 BOOST: abort: SAW2 has no PMIC arbiter / unknown version\n");
		return;
	}

	/* 1. VDD_MX up first (RPM wire value = corner - 1; SUPER_TURBO = 7). */
	if (!op2_rpm_set_corner(OP2_RPM_RSC_SMPA, 2, 6)) {
		IOLog("OP2 BOOST: abort: RPM did not ack VDD_MX super-turbo vote\n");
		return;
	}

	/* 2. APC0 voltage: FTS2 range0, 5 mV/step from 0 V. */
	const uint32_t vlevel = 1145000 / 5000;   /* 0xE5 = 1.145 V */
	uint32_t vlevel_lk = saw[0x14 / 4] & 0xff;   /* what LK left (NOMINAL, ~1.0 V): the throttle returns to it */
	if (saw[0x08 / 4] == 0) {
		saw[0x08 / 4] = 0x01;                 /* SAW2_CFG per DT (qcom,saw2-cfg) */
	}
	saw[0x18 / 4] = 1;                        /* RST: state machine to idle */
	__asm__ volatile("dsb sy" ::: "memory");
	saw[0x1c / 4] = vlevel;                   /* VCTL, port 0 */
	__asm__ volatile("dsb sy" ::: "memory");
	uint32_t sts = 0, waited = 0;
	for (waited = 0; waited < 500; waited++) {
		sts = saw[0x14 / 4];
		if ((sts & 0xff) == vlevel) {
			break;
		}
		IODelay(1);
	}
	if ((sts & 0xff) != vlevel) {
		IOLog("OP2 BOOST: abort: PMIC_STS=%08x never confirmed vlevel 0x%x; clock unchanged\n",
		    sts, vlevel);
		return;
	}
	IODelay(300);                             /* slew 1.0 -> 1.145 V at ~2.4 mV/us, with margin */

	/* 3. HF mux -> PLL0 full rate. */
	uint32_t newmux = (mux & ~(3u << 3)) | (3u << 3);
	glb[0x54 / 4] = newmux;
	op2_boost_glb = glb;
	op2_boost_saw = saw;
	op2_boost_mux_fast = newmux;
	op2_boost_mux_slow = mux;
	op2_vlevel_fast = vlevel;
	/* PMIC_STS reads 0 before the first VCTL write (round fable-46): then LK's documented NOMINAL 1.0 V (0xC8),
	 * the stock voltage LK itself runs 768 MHz at */
	op2_vlevel_slow = (vlevel_lk >= 0xb4 && vlevel_lk < vlevel) ? vlevel_lk : 1000000 / 5000;
	IOLog("OP2 BOOST: throttle returns to vlevel 0x%x (LK's)\n", op2_vlevel_slow);
	extern int op2_temp_throttled;   /* op2_snapshot.c: already too hot when the boost ran -> back down at once */
	if (op2_temp_throttled) {
		IOLog("OP2 BOOST: thermal throttle active: back to 768 MHz\n");
		op2_cpu_set_throttle(1);
	}
	__asm__ volatile("dsb sy; isb" ::: "memory");
	IODelay(10);
	uint32_t mhz = op2_measure_cpu_mhz();
	IOLog("OP2 BOOST: done: APC0 vlevel 0x%x (PMIC_STS %08x after %uus), MUX %08x -> %08x, cpu now ~%u MHz\n",
	    vlevel, sts, waited, mux, glb[0x54 / 4], mhz);
}

bool
AppleCLCD::start(IOService *provider)
{
	PE_Video video;

	if (!IOService::start(provider)) {
		return false;
	}
	op2_threaddump_start(); /* no-op unless op2_deadline is armed */
	{
		uint32_t mhz = op2_measure_cpu_mhz();
		IOLog("OP2 CPU: effective clock ~%u MHz (A53 Fmax 1555; 0 = not measured)\n", mhz);
	}
	{
		/* READ-ONLY dump of the A53 clock tree and APC0 voltage controller,
		 * to plan the 767 -> 1555 MHz bring-up from real register values. */
		volatile uint32_t *pll = (volatile uint32_t *)ml_io_map(0xf9015000, 0x1000); /* c0_pll */
		volatile uint32_t *mux = (volatile uint32_t *)ml_io_map(0xf900d000, 0x1000); /* c0_mux (ALIAS0_GLB) */
		volatile uint32_t *saw = (volatile uint32_t *)ml_io_map(0xf9065000, 0x1000); /* APC0 SAW2 */
		if (pll != NULL) {
			IOLog("OP2 CLK: PLL0 MODE=%08x L=%08x ALPHA=%08x USER=%08x CFG=%08x STAT=%08x TLO=%08x THI=%08x\n",
			    pll[0x00 / 4], pll[0x04 / 4], pll[0x08 / 4], pll[0x10 / 4],
			    pll[0x14 / 4], pll[0x1c / 4], pll[0x20 / 4], pll[0x24 / 4]);
			IOLog("OP2 CLK: PLL1 MODE=%08x L=%08x ALPHA=%08x USER=%08x CFG=%08x STAT=%08x TLO=%08x THI=%08x\n",
			    pll[0x40 / 4], pll[0x44 / 4], pll[0x48 / 4], pll[0x50 / 4],
			    pll[0x54 / 4], pll[0x5c / 4], pll[0x60 / 4], pll[0x64 / 4]);
		}
		if (mux != NULL) {
			IOLog("OP2 CLK: MUX 0x50=%08x 0x54=%08x 0x58=%08x DIAG=%08x\n",
			    mux[0x50 / 4], mux[0x54 / 4], mux[0x58 / 4], mux[0x1c / 4]);
		}
		if (saw != NULL) {
			IOLog("OP2 CLK: SAW2 ID=%08x CFG=%08x SPM_STS=%08x AVS_STS=%08x PMIC_STS=%08x VCTL=%08x AVS_CTL=%08x AVS_LIM=%08x\n",
			    saw[0x04 / 4], saw[0x08 / 4], saw[0x0c / 4], saw[0x10 / 4],
			    saw[0x14 / 4], saw[0x1c / 4], saw[0x20 / 4], saw[0x24 / 4]);
			IOLog("OP2 CLK: SAW2 DATA0..7=%08x %08x %08x %08x %08x %08x %08x %08x VER=%08x\n",
			    saw[0x40 / 4], saw[0x44 / 4], saw[0x48 / 4], saw[0x4c / 4],
			    saw[0x50 / 4], saw[0x54 / 4], saw[0x58 / 4], saw[0x5c / 4], saw[0xfd0 / 4]);
		}
	}
	{
		/* Defer the boost: RPM SMD is still being brought up by OP2GPU at
		 * this point (round 3 got "RPM did not ack" from that race), and
		 * op2_rpm_request is not re-entrant. 20 s later it is idle. */
		thread_t bth;
		if (kernel_thread_start(op2_cpu_boost_thread, NULL, &bth) == KERN_SUCCESS) {
			thread_deallocate(bth);
		}
	}
	PE_current_console(&video);
	fPhys = video.v_baseAddr;
	fWidth = (uint32_t)video.v_width;
	fHeight = (uint32_t)video.v_height;
	fRowBytes = (uint32_t)video.v_rowBytes;
	if (fPhys == 0 || fWidth == 0 || fHeight == 0 || fRowBytes < fWidth * 4) {
		fPhys = OP2_FB_DEFAULT_PHYS;
		fWidth = OP2_FB_DEFAULT_WIDTH;
		fHeight = OP2_FB_DEFAULT_HEIGHT;
		fRowBytes = OP2_FB_DEFAULT_ROWBYTES;
	}

	volatile uint32_t *mmcc = (volatile uint32_t *)ml_io_map(0xfd8c0000, 0x6000);
	fMdpCtl                 = (volatile uint32_t *)ml_io_map(0xfd902000, 0x1000);
	volatile uint32_t *vig0 = (volatile uint32_t *)ml_io_map(0xfd905000, 0x1000);
	volatile uint32_t *rgb0 = (volatile uint32_t *)ml_io_map(0xfd915000, 0x1000);
	volatile uint32_t *dma0 = (volatile uint32_t *)ml_io_map(0xfd925000, 0x1000);
	volatile uint32_t *lm0  = (volatile uint32_t *)ml_io_map(0xfd945000, 0x1000);
	fMdpPP                  = (volatile uint32_t *)ml_io_map(0xfd971000, 0x1000);
	fDsi0                   = (volatile uint32_t *)ml_io_map(0xfd998000, 0x1000);

	if (mmcc != NULL) {
		IOLog("OP2 FB: MMCC MDSS AHB=0x%08x AXI=0x%08x MDP=0x%08x PCLK0=0x%08x BYTE0=0x%08x GDSC=0x%08x\n",
		    mmcc[0x2308 / 4], mmcc[0x2310 / 4], mmcc[0x231c / 4],
		    mmcc[0x2314 / 4], mmcc[0x233c / 4], mmcc[0x2304 / 4]);
	}
	if (fMdpCtl != NULL) {
		IOLog("OP2 FB: CTL0 LAYER0=0x%08x LAYER1=0x%08x TOP=0x%08x FLUSH=0x%08x START=0x%08x\n",
		    fMdpCtl[0x00 / 4], fMdpCtl[0x04 / 4], fMdpCtl[0x14 / 4], fMdpCtl[0x18 / 4], fMdpCtl[0x1c / 4]);
	}
	if (lm0 != NULL) {
		IOLog("OP2 FB: LM0 OP=0x%08x OUT=0x%08x BORDER=0x%08x\n",
		    lm0[0x00 / 4], lm0[0x04 / 4], lm0[0x08 / 4]);
	}
	if (vig0 != NULL) {
		IOLog("OP2 FB: VIG0 SRC0=0x%08x SIZE=0x%08x STRIDE=%u FMT=0x%08x UNPACK=0x%08x\n",
		    vig0[0x14 / 4], vig0[0x00 / 4], vig0[0x24 / 4], vig0[0x30 / 4], vig0[0x34 / 4]);
	}
	if (rgb0 != NULL) {
		IOLog("OP2 FB: RGB0 SRC0=0x%08x SIZE=0x%08x STRIDE=%u FMT=0x%08x UNPACK=0x%08x\n",
		    rgb0[0x14 / 4], rgb0[0x00 / 4], rgb0[0x24 / 4], rgb0[0x30 / 4], rgb0[0x34 / 4]);
	}
	if (dma0 != NULL) {
		IOLog("OP2 FB: DMA0 SRC0=0x%08x SIZE=0x%08x STRIDE=%u FMT=0x%08x UNPACK=0x%08x\n",
		    dma0[0x14 / 4], dma0[0x00 / 4], dma0[0x24 / 4], dma0[0x30 / 4], dma0[0x34 / 4]);
	}
	if (fMdpPP != NULL) {
		IOLog("OP2 FB: PP0 TEAR=0x%08x SYNC_H=0x%08x AUTO=0x%08x LINES=%u\n",
		    fMdpPP[0x00 / 4], fMdpPP[0x08 / 4], fMdpPP[0x30 / 4], fMdpPP[0x28 / 4]);
	}
	if (fDsi0 != NULL) {
		IOLog("OP2 FB: DSI0 CTRL=0x%08x STAT=0x%08x FIFO=0x%08x INTR=0x%08x CLK=0x%08x\n",
		    fDsi0[0x04 / 4], fDsi0[0x08 / 4], fDsi0[0x0c / 4], fDsi0[0x110 / 4], fDsi0[0x120 / 4]);
	}

	op2_fb_read_pipeline(op2_fb_boot_pipeline, rgb0, fMdpCtl, fDsi0, 1u << 3);
	fActivePipe = NULL;
	fPipeFlushBit = 0;
	fPipeHasScaler = false;
	const char *pipeName = "NONE";

	if (rgb0 != NULL && rgb0[0x14 / 4] != 0) {
		fActivePipe = rgb0;
		fPipeFlushBit = 1u << 3; /* RGB0 bit 3 */
		pipeName = "RGB0";
	} else if (vig0 != NULL && vig0[0x14 / 4] != 0) {
		fActivePipe = vig0;
		fPipeFlushBit = 1u << 0; /* VIG0 bit 0 */
		fPipeHasScaler = true; /* VIG pipes carry the MDP5 phase-step downscaler */
		pipeName = "VIG0";
	} else if (dma0 != NULL && dma0[0x14 / 4] != 0) {
		fActivePipe = dma0;
		fPipeFlushBit = 1u << 6; /* DMA0 bit 6 */
		pipeName = "DMA0";
	}

	if (fActivePipe != NULL) {
		uint64_t lkPhys = fActivePipe[0x14 / 4];
		uint32_t lkStride = fActivePipe[0x24 / 4];
		uint32_t lkSize = fActivePipe[0x00 / 4];
		IOLog("OP2 FB: active bootloader pipe %s at 0x%llx (size=0x%08x stride=%u)\n",
		    pipeName, lkPhys, lkSize, lkStride);
		if (lkPhys != 0) {
			fPhys = lkPhys;
		}
		if (lkStride >= 1080 * 4) {
			fRowBytes = lkStride;
		}
		if ((lkSize & 0xffff) >= 1080) {
			fWidth = lkSize & 0xffff;
			fHeight = (lkSize >> 16) & 0xffff;
		}

		/*
		 * Phase 8 MDP5 Direct Scanout: Reconfigure active pipe to 32bpp
		 * XRGB/BGRA at fPhys with 4352-byte row stride.
		 */
		fActivePipe[0x00 / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x04 / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x08 / 4] = 0;
		fActivePipe[0x0c / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x10 / 4] = 0;
		fActivePipe[0x14 / 4] = (uint32_t)fPhys;
		fActivePipe[0x24 / 4] = fRowBytes;
		fActivePipe[0x30 / 4] = 0x000236ffu;
		fActivePipe[0x34 / 4] = 0x03020001u;
		if (fPipeHasScaler) {
			fActivePipe[0x204 / 4] = 0;
		}
		__asm__ volatile("dsb sy" ::: "memory");
		IOLog("OP2 FB: reconfigured active pipe %s to 32bpp at 0x%llx (%ux%u stride=%u)\n",
		    pipeName, fPhys, fWidth, fHeight, fRowBytes);
	} else {
		IOLog("OP2 FB: no active pipe found, configuring RGB0 on LM0\n");
		fActivePipe = rgb0;
		fPipeFlushBit = 1u << 3;
		if (rgb0 != NULL) {
			rgb0[0x00 / 4] = (fHeight << 16) | fWidth;
			rgb0[0x04 / 4] = (fHeight << 16) | fWidth;
			rgb0[0x08 / 4] = 0;
			rgb0[0x0c / 4] = (fHeight << 16) | fWidth;
			rgb0[0x10 / 4] = 0;
			rgb0[0x14 / 4] = (uint32_t)fPhys;
			rgb0[0x24 / 4] = fRowBytes;
			rgb0[0x30 / 4] = 0x000236ffu;
			rgb0[0x34 / 4] = 0x03020001u;
		}
		if (fMdpCtl != NULL) {
			fMdpCtl[0x00 / 4] = 1 << 9; /* RGB0 stage BASE on LM0 */
		}
	}

	fLock = IOLockAlloc();
	fClients = OSArray::withCapacity(4);
	fSurface = op2_surface_create_physical(fPhys, fWidth, fHeight, fRowBytes, OP2_FB_FORMAT_BGRA);
	fPixels = fSurface != NULL ? fSurface->kernelAddress() : 0;
	fWorkLoop = IOWorkLoop::workLoop();
	if (fLock == NULL || fClients == NULL || fPixels == 0 || fWorkLoop == NULL) {
		IOLog("OP2 FB: setup failed\n");
		OSSafeReleaseNULL(fSurface);    /* stays published: also held by the table */
		OSSafeReleaseNULL(fWorkLoop);
		return false;
	}
	fVsync = IOTimerEventSource::timerEventSource(this, &AppleCLCD::vsyncFired);
	if (fVsync == NULL || fWorkLoop->addEventSource(fVsync) != kIOReturnSuccess) {
		IOLog("OP2 FB: no vsync timer\n");
		return false;
	}
	uint32_t hz = 60;
	PE_parse_boot_argn("op2fb_hz", &hz, sizeof(hz));
	fFlushTicks = (hz == 0 || hz >= 60) ? 1 : 60 / hz;
	int cui = 1;
	PE_parse_boot_argn("op2fb_client_ui", &cui, sizeof(cui));
    fClientUI = (cui != 0) && !op2_gpu_renders();
    int stackMode = 0;
    PE_parse_boot_argn("sumire_stack", &stackMode, sizeof(stackMode));
    fLab = (stackMode == 4);
    if (fLab) s45_mmcc=mmcc;
    if (fLab) IOLog("Sumire v59: display lab, A filter=0 samples=1 pace=V read=W tx=F use=I check=X panel=E sync=1\n");
	fVsync->setTimeoutUS(OP2_FB_VSYNC_US);

	IOLog("OP2 FB: fPixels=0x%lx fPhys=0x%llx %ux%u stride=%u\n",
	    (unsigned long)fPixels, fPhys, fWidth, fHeight, fRowBytes);

	/* Render authentic Apple boot splash: pitch-black background with white Apple logo & progress bar */
	if (fPixels != 0) {
		uint8_t *fb = (uint8_t *)fPixels;

		/* 1. Deep pitch-black background */
		bzero(fb, (size_t)fHeight * fRowBytes);

		/* 2. Official Apple Retina Boot Logo from ProgressUI (194x237 @3x) */
		int32_t lx0 = (int32_t)(fWidth / 2) - (APPLE_LOGO_WIDTH / 2);   /* 540 - 97 = 443 */
		int32_t ly0 = 850 - (APPLE_LOGO_HEIGHT / 2);                    /* 850 - 118 = 732 */

		for (int32_t ly = 0; ly < APPLE_LOGO_HEIGHT; ly++) {
			int32_t y = ly0 + ly;
			if (y < 0 || y >= (int32_t)fHeight) continue;
			uint32_t *row = (uint32_t *)(void *)(fb + (uint32_t)y * fRowBytes);
			const uint8_t *alpha_row = &apple_logo_alpha[ly * APPLE_LOGO_WIDTH];
			for (int32_t lx = 0; lx < APPLE_LOGO_WIDTH; lx++) {
				uint8_t a = alpha_row[lx];
				if (a != 0) {
					int32_t x = lx0 + lx;
					if (x >= 0 && x < (int32_t)fWidth) {
						row[x] = (0xFFu << 24) | ((uint32_t)a << 16) | ((uint32_t)a << 8) | (uint32_t)a;
					}
				}
			}
		}

		/* 3. Authentic iOS Progress Bar: initialize animator at 0% */
		fBootStartMachTime = mach_absolute_time();
		fLastProgressPct = 0;
		fUserlandTookOver = false;
		drawProgressBar(0);
		__asm__ volatile("dsb sy" ::: "memory");
		IOLog("OP2 FB: authentic Apple boot splash rendered to framebuffer (0x%llx)\n", fPhys);
	}

	/* Kick command-mode panel to replace the LK splash logo with iOS boot screen */
	op2_fb_kick_panel(fMdpCtl, fPipeFlushBit);
	delay(20000); /* 20 ms to allow initial frame transfer to finish cleanly */
	IOLog("OP2 FB: initial panel kickoff complete (kicks=%llu)\n", op2_fb_kick_count);

	/* Immediate-present timer + swap completion (see presentPending). */
	fPresentNow = IOTimerEventSource::timerEventSource(this, &AppleCLCD::presentNowFired);
	if (fPresentNow != NULL && fWorkLoop->addEventSource(fPresentNow) != kIOReturnSuccess) {
		fPresentNow->release();
		fPresentNow = NULL;
	}
	{
		uint32_t sw = 1;
		PE_parse_boot_argn("op2fb_swapwait", &sw, sizeof(sw));
		fSwapWaitEnabled = (sw != 0);
	}

	/* Second panel buffer from the LK-reserved carveout (slot 1). */
	fBufPhys[0] = fPhys;
	fBufPixels[0] = fPixels;
	fFrontBuf = 0;
	fReadbackSurface = NULL;
	fReadbackSurfacePhys = 0;
	fDoubleBuffer = false;
	fEarlyCopy = false;
	fEarlyRejected = false;
	fFlipPending = false;
	{
		uint32_t db = 1;   /* 2026-11-17: back on. Only panel-sized surfaces use the carveout now (OP2Surface), so slot 1 is free; single-buffered copies write the buffer the DSI is reading (flashes). op2fb_double=0 turns it off. */
		PE_parse_boot_argn("op2fb_double", &db, sizeof(db));
		uint64_t bytes = ((uint64_t)fHeight * fRowBytes + 0xfffULL) & ~0xfffULL;
		uint64_t back = (db != 0) ? op2_carveout_alloc_slot((uint32_t)bytes) : 0;
		if (back != 0) {
			fBufMem = IOMemoryDescriptor::withPhysicalAddress(back, bytes, kIODirectionInOut);
			if (fBufMem != NULL) {
				fBufMap = fBufMem->map(kIOMapWriteCombineCache);
			}
			if (fBufMap != NULL && fBufMap->getVirtualAddress() != 0) {
				fBufPhys[1] = back;
				fBufPixels[1] = (uintptr_t)fBufMap->getVirtualAddress();
				memcpy((void *)fBufPixels[1], (const void *)fPixels, (size_t)fHeight * fRowBytes);
				__asm__ volatile("dsb sy" ::: "memory");
				fDoubleBuffer = true;
			}
		}
		IOLog("OP2 FB: double buffering %s (buf0 0x%llx, buf1 0x%llx), swapwait %s\n",
		    fDoubleBuffer ? "ON" : "off", fBufPhys[0], fBufPhys[1],
		    fSwapWaitEnabled ? "on" : "off");
	}

	setProperty(kIOUserClientClassKey, "IOMobileFramebufferUserClient");
	setProperty("external", false);
	/* iOS 12 reads this as a dictionary (VideoToolbox FigGetAlignmentForIOSurfaceOutputToDisplayService:
	 * DisplayPipePlaneBaseAlignment -> PlaneBaseAlignmentLinear). As a bare number, mediaserverd threw
	 * "-[__NSCFNumber objectForKey:]" and died whenever a video started (2026-11-17). */
	{
		OSDictionary *align = OSDictionary::withCapacity(1);
		OSNumber *linear = OSNumber::withNumber(64ULL, 32);
		if (align != NULL && linear != NULL) {
			align->setObject("PlaneBaseAlignmentLinear", linear);
			setProperty("DisplayPipePlaneBaseAlignment", align);
		}
		OSSafeReleaseNULL(linear);
		OSSafeReleaseNULL(align);
	}
	registerService();
	IOLog("OP2 FB: AppleCLCD %ux%u stride %u at 0x%llx, default surface %u, flush every %u vsyncs, client-ui %s\n",
	    fWidth, fHeight, fRowBytes, fPhys, fSurface->id, fFlushTicks, fClientUI ? "on" : "off");
	op2_fb_instance = this;

	/*
	 * Phase 1 Metal Bring-Up: Publish IOAcceleratorES service.
	 * CoreAnimation and Metal.framework discover graphics accelerators via
	 * IOServiceMatching("IOAcceleratorES") and IOServiceMatching("AGXAccelerator").
	 * When boot-arg metal=N is present (e.g. metal=1, metal=2), we set
	 * MetalPluginName and MetalPluginClassName so userland loads OP2Metal.bundle.
	 * Default is metal=0: A/B on the phone 2026-12-11 with one image and one
	 * kernel, only this argument changed - metal=2 stalls at 278 presents with
	 * 176 CA missing-sublayer warnings and shows only wallpaper, status bar and
	 * keyboard; metal=0 presents 1579 frames with none of those warnings and the
	 * whole UI is visible. Metal stays opt-in until OP2Metal keeps sublayers.
	 */
	uint32_t metal = 1;
	PE_parse_boot_argn("metal", &metal, sizeof(metal));
	if (metal > 0) {
		AGXAccelerator *accelerator = OSTypeAlloc(AGXAccelerator);
		if (accelerator != NULL) {
			if (accelerator->init() && accelerator->attach(this)) {
				accelerator->setName("sgx");
				accelerator->setProperty("MetalPluginName", "OP2Metal");
				accelerator->setProperty("MetalPluginClassName", "OP2MetalDevice");
				accelerator->setProperty("IOGLBundleName", "OP2Metal");
				accelerator->setProperty("IOGLPluginName", "OP2Metal");
				accelerator->setProperty("IOGLESBundleName", "AGXGLDriver");
				accelerator->setProperty("IOGLESMetalBundleName", "AGXGLDriver");
				IOLog("OP2 FB: metal=%u: published IOAcceleratorES/AGXAccelerator naming OP2Metal\n", metal);
				accelerator->setProperty(kIOUserClientClassKey, "OP2GPUUserClient");
				accelerator->registerService();
			}
			accelerator->release();
		}
	} else {
		IOLog("OP2 FB: metal disabled; using native CPU software rasterization\n");
	}

	return true;
}

#if defined(ARM64_BOARD_SUMIRE)
extern "C" void sumire_ui_stall_request(void);
extern "C" void sumire_tone_ready(void);
extern "C" void sumire_volume_finish(uint64_t start);
extern "C" void sumire_fb_volume_window(uint64_t start);
void sumire_fb_volume_window(uint64_t start)
{
    AppleCLCD *fb = op2_fb_instance;
    if (!fb || !fb->fLock) return;
    IOLockLock(fb->fLock);
    fb->fVolumeWindowStart = start;
    fb->fActiveWindows = 0;
    fb->fVolumeTouch = fb->fVolumeFrame = false;
    if (!fb->fGestureLastInput) fb->fGestureLastInput = start;
    IOLockUnlock(fb->fLock);
}
#endif
#if defined(ARM64_BOARD_SUMIRE)
extern "C" unsigned sumire_io_priority(unsigned mode);
extern "C" void sumire_io_window(uint64_t tick, bool report);
#endif
/* Only fixed local timing and sampling options.
 * No input injection, no arbitrary arguments, no new device node. */
/* Workloop only. Compare a small grid before and after copying. Record
 * counts, never colors, locations, or fingerprints in the log. The screen
 * is sampled at 23-pixel block boundaries (sp[0] -> dp[0]). */
enum { SUMIRE_COLS = 14, SUMIRE_ROWS = 24, SUMIRE_POINTS = SUMIRE_COLS * SUMIRE_ROWS };
struct SumireGrid {
    uint32_t rgb[SUMIRE_POINTS];
    uint32_t swap, target;
    uint64_t tick;
};
static SumireGrid sumire_build, sumire_prev, sumire_prev2;
static unsigned sumire_checked, sumire_changed, sumire_returns, sumire_large;
static unsigned sumire_barrier, sumire_done_wait, sumire_late_wait;
static uint64_t sumire_copy_time;

static void
sumire_grid(uintptr_t base, uint32_t pitch, const uint32_t *ymap,
    uint32_t swap, uint32_t target, bool after)
{
    unsigned diff = 0, j = 0;
    for (unsigned iy = 0; iy < SUMIRE_ROWS; ++iy) {
        unsigned y = ymap[iy * 80 + 40];
        uintptr_t line = base + (uint64_t)y * pitch;
        for (unsigned ix = 0; ix < SUMIRE_COLS; ++ix) {
            unsigned x = ((ix * 54 + 27) / SUMIRE_COLS) * 23;
            uintptr_t p = line + 4 * x;
            if (after) {
                __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
            } else {
                sumire_build.rgb[j++] = *(volatile uint32_t *)p & 0xffffff;
            }
        }
    }
    if (!after) {
        sumire_build.swap = swap;
        sumire_build.target = target;
        return;
    }
    __asm__ volatile("dsb sy" ::: "memory");
    for (unsigned iy = 0; iy < SUMIRE_ROWS; ++iy) {
        const volatile uint32_t *line = (const volatile uint32_t *)(base + (uint64_t)ymap[iy * 80 + 40] * pitch);
        for (unsigned ix = 0; ix < SUMIRE_COLS; ++ix) {
            unsigned x = ((ix * 54 + 27) / SUMIRE_COLS) * 23;
            if ((line[x] & 0xffffff) != sumire_build.rgb[j++])
                ++diff;
        }
    }
    ++sumire_checked;
    if (diff && (++sumire_changed < 10 || !(sumire_changed % 60)))
        IOLog("Sumire race tick=%llu swap=%u target=%u changes=%u n=%u\n",
            mach_absolute_time(), swap, target, diff, sumire_changed);
}

static inline unsigned
sumire_luma(uint32_t rgb)
{
    return ((rgb & 255) + 2 * ((rgb >> 8) & 255) + (rgb >> 16)) >> 2;
}

static void
sumire_delivered(uint32_t swap, uint64_t now)
{
    if (!swap || swap != sumire_build.swap) {
        sumire_build.swap = sumire_prev.swap = sumire_prev2.swap = 0;
        return;
    }
    sumire_build.tick = now;
    if (sumire_prev.swap && now - sumire_prev.tick <= 250 * 19200ULL) {
        unsigned large = 0, back = 0;
        for (unsigned j = 0; j < SUMIRE_POINTS; ++j) {
            int a = sumire_luma(sumire_prev.rgb[j]);
            int b = sumire_luma(sumire_build.rgb[j]);
            if (a - b > 55 || b - a > 55) {
                ++large;
                int c = sumire_luma(sumire_prev2.rgb[j]);
                if (b - c <= 10 && c - b <= 10)
                    ++back;
            }
        }
        if (large >= SUMIRE_POINTS / 5) ++sumire_large;
        if (sumire_prev2.swap && now - sumire_prev2.tick <= 250 * 19200ULL &&
            back >= SUMIRE_POINTS / 5 && (++sumire_returns <= 12 || !(sumire_returns % 30)))
            IOLog("Sumire ABA tick=%llu swaps=%u/%u/%u targets=%u/%u/%u back=%u n=%u\n",
                now, sumire_prev2.swap, sumire_prev.swap, swap, sumire_prev2.target,
                sumire_prev.target, sumire_build.target, back, sumire_returns);
    }
    sumire_prev2 = sumire_prev;
    sumire_prev = sumire_build;
    sumire_build.swap = 0;
}

/* Workloop-owned telemetry: sample one pixel per 20x20 output square
 * from the source rows used by the downsampler. Only aggregate counts
 * leave the workloop. No screen data, hashes or locations in the log. */
enum { SUMIRE_TILE_W = 54, SUMIRE_TILE_H = 96, SUMIRE_TILE_N = SUMIRE_TILE_W*SUMIRE_TILE_H };
struct SumireTileFrame {
    uint32_t rgb[SUMIRE_TILE_N];
    uint32_t swap, target;
    uint64_t tick;
};
static SumireTileFrame sumire_tiles[3];
static SumireTileFrame *sumire_pending = &sumire_tiles[0], *sumire_last = &sumire_tiles[1],
    *sumire_older = &sumire_tiles[2];
static unsigned sumire_pairs, sumire_equal, sumire_triples, sumire_local_back, sumire_quiet_back;
static unsigned sumire_alt_back, sumire_biggest, sumire_pace, sumire_under60, sumire_short;
static uint64_t sumire_last_delivery, sumire_min_gap, sumire_observe_ticks;

static inline unsigned
sumire_pace_mode(unsigned cmd)
{
    if (cmd == 'T' || cmd == 'V')
        __atomic_store_n(&sumire_pace, unsigned(cmd == 'T'), __ATOMIC_RELAXED);
    return __atomic_load_n(&sumire_pace, __ATOMIC_RELAXED);
}
static inline uint64_t
sumire_spacing(void)
{
    return sumire_pace_mode(0) ? 384000ULL : 300000ULL;
}
static inline uint32_t
sumire_timer_us(uint64_t deadline, uint64_t now)
{
    return now < deadline ? (uint32_t)((deadline - now) * 10 / 192) + 1 : 1;
}
static void
sumire_tiles_sample(uintptr_t base, uint32_t pitch, const uint32_t *ymap, uint32_t swap, uint32_t target)
{
    uint64_t begin = mach_absolute_time();
    for (unsigned y = 0; y < SUMIRE_TILE_H; ++y) {
        const uint32_t *line = (const uint32_t *)(base + (uint64_t)ymap[y*20+10] * pitch);
        for (unsigned x = 0; x < SUMIRE_TILE_W; ++x)
            sumire_pending->rgb[y * SUMIRE_TILE_W + x] = line[x * 23 + 11] & 0xffffffu;
    }
    sumire_pending->swap = swap;
    sumire_pending->target = target;
    sumire_observe_ticks += mach_absolute_time() - begin;
}
static inline bool
sumire_rgb_close(uint32_t a, uint32_t b, int limit)
{
    for (unsigned i = 0; i < 3; ++i) {
        int d = (int)(a & 255) - (int)(b & 255);
        if (d < -limit || d > limit) return false;
        a >>= 8;
        b >>= 8;
    }
    return true;
}
static void
sumire_tiles_kick(uint32_t swap, uint64_t now)
{
    if (!swap || sumire_pending->swap != swap) {
        sumire_older->swap = sumire_last->swap = sumire_pending->swap = 0;
        sumire_last_delivery = 0;
        return;
    }
    uint64_t begin = mach_absolute_time();
    sumire_pending->tick = now;
    if (sumire_last_delivery && now >= sumire_last_delivery) {
        uint64_t gap = now - sumire_last_delivery;
        if (!sumire_min_gap || gap < sumire_min_gap) sumire_min_gap = gap;
        if (gap < 320000ULL) ++sumire_under60;
        if (gap < 300000ULL) ++sumire_short;
    }
    sumire_last_delivery = now;
    if (sumire_last->swap) {
        ++sumire_pairs;
        bool triple = sumire_older->swap && now - sumire_older->tick <= 250*19200ULL;
        if (triple) ++sumire_triples;
        unsigned changed = 0, significant = 0, groups = 0;
        for (unsigned y = 0; y < SUMIRE_TILE_H; y += 3) {
            for (unsigned x = 0; x < SUMIRE_TILE_W; x += 3) {
                unsigned back = 0;
                for (unsigned r = 0; r < 3; ++r) {
                    unsigned i = (y+r)*SUMIRE_TILE_W + x;
                    for (unsigned k = i; k < i+3; ++k) {
                        uint32_t a = sumire_pending->rgb[k], b = sumire_last->rgb[k];
                        if (a == b) continue;
                        ++changed;
                        if (!triple || sumire_rgb_close(a, b, 39)) continue;
                        ++significant;
                        if (sumire_rgb_close(a, sumire_older->rgb[k], 8)) ++back;
                    }
                }
                if (back >= 4) ++groups;
            }
        }
        if (!changed) ++sumire_equal;
        if (groups) {
            ++sumire_local_back;
            if (significant <= SUMIRE_TILE_N / 8) ++sumire_quiet_back;
            bool alt = sumire_pending->target == sumire_older->target &&
                sumire_pending->target != sumire_last->target;
            if (alt) ++sumire_alt_back;
            if (groups > sumire_biggest) sumire_biggest = groups;
            if (sumire_local_back <= 12 || !(sumire_local_back % 90))
                IOLog("Sumire patch tick=%llu swap=%u groups=%u strong=%u alt=%u n=%u\n",
                    now, swap, groups, significant, unsigned(alt), sumire_local_back);
        }
    }
    SumireTileFrame *old = sumire_older;
    sumire_older = sumire_last;
    sumire_last = sumire_pending;
    sumire_pending = old;
    sumire_pending->swap = 0;
    sumire_observe_ticks += mach_absolute_time() - begin;
}
static void
sumire_tiles_report(uint64_t now)
{
    IOLog("Sumire tiles tick=%llu pairs=%u equal=%u triples=%u back=%u quiet=%u alt=%u biggest=%u cost_us=%llu\n",
        now, sumire_pairs, sumire_equal, sumire_triples, sumire_local_back, sumire_quiet_back,
        sumire_alt_back, sumire_biggest, sumire_observe_ticks * 10 / 192);
    IOLog("Sumire pace tick=%llu limit_us=%llu min_us=%llu under60=%u short=%u\n",
        now, sumire_spacing() * 10 / 192, sumire_min_gap * 10 / 192, sumire_under60, sumire_short);
}
extern "C" void sumire_gpu_report(uint64_t tick);
extern "C" void sumire_surface_report(uint64_t tick);
extern "C" unsigned sumire_surface_mode(unsigned command);
/* Sumire v43. MSM8994 DSI0, including the 6G +4 register shift.
 * Observation only. No reset, acknowledgement, interrupt or clock writes.
 * A sticky error is logged as an observed bit, not as one error per poll.
 * The display workloop owns the counters except for the atomic GPU group. */
enum { SUMIRE_DSI_CTRL=0x04/4, SUMIRE_DSI_STATUS=0x08/4, SUMIRE_DSI_FIFO=0x0c/4,
       SUMIRE_DSI_TIMEOUT=0xc0/4, SUMIRE_DSI_INTR=0x110/4, SUMIRE_DSI_CLK=0x120/4 };
static const uint64_t sumire_tx_cap = 20 * 19200ULL;
static const uint64_t sumire_tx_pause = 17 * 19200ULL;
static volatile uint32_t *sumire_tx_base;
static uint64_t sumire_tx_start;
static unsigned sumire_tx_mode = 0;
static struct {
    unsigned kicks, busy, armed, capped, defers, fifo, stat, irq, timeout, clk, first;
    unsigned gpu, overlap, waits, timeouts, changed, slept_us, max_us, gpu_stat;
} sumire_tx;
static unsigned
sumire_tx_select(unsigned key)
{
    if (key == 'G' || key == 'F' || key == 'P')
        __atomic_store_n(&sumire_tx_mode, key == 'F' ? 0u : key == 'G' ? 1u : 2u, __ATOMIC_RELEASE);
    return __atomic_load_n(&sumire_tx_mode, __ATOMIC_ACQUIRE);
}
static inline bool
sumire_tx_busy(uint32_t v)
{
    return v != 0xffffffffu && (v & 4u);
}
static inline bool
sumire_tx_block(unsigned mode, uint64_t age, uint32_t stat)
{
    if (!mode || age >= sumire_tx_cap || stat == 0xffffffffu) return false;
    return sumire_tx_busy(stat) || (mode == 2 && age < sumire_tx_pause);
}
/* Optional scheduling experiment, called in a client thread before taking
 * the GPU client lock. Never sleep on the display workloop, in a trap,
 * or on behalf of another transfer after the original one has expired. */
extern "C" void sumire_tx_before_submit(void);
void sumire_tx_before_submit(void)
{
    uint64_t start = __atomic_load_n(&sumire_tx_start, __ATOMIC_ACQUIRE);
    if (!start) return;
    uint64_t now = mach_absolute_time();
    if (now < start || now - start >= sumire_tx_cap) return;
    volatile uint32_t *base = __atomic_load_n(&sumire_tx_base, __ATOMIC_ACQUIRE);
    if (!base) return;
    uint32_t stat = base[SUMIRE_DSI_STATUS];
    unsigned mode = sumire_tx_select(0);
#define TX_ADD(field, v) __atomic_fetch_add(&sumire_tx.field, (unsigned)(v), __ATOMIC_RELAXED)
    TX_ADD(gpu, 1);
    if (stat != 0xffffffffu) __atomic_fetch_or(&sumire_tx.gpu_stat, stat, __ATOMIC_RELAXED);
    if (sumire_tx_busy(stat)) TX_ADD(overlap, 1);
    if (!sumire_tx_block(mode, now-start, stat)) return;
    uint64_t begin = now;
    for (unsigned n=0; n<20; n++) {
        IOSleep(1);
        now = mach_absolute_time();
        if (__atomic_load_n(&sumire_tx_start, __ATOMIC_ACQUIRE) != start) {
            TX_ADD(changed, 1);
            break;
        }
        if (now < start || now-start >= sumire_tx_cap || n == 19) {
            TX_ADD(timeouts, 1);
            break;
        }
        if (sumire_tx_select(0) != mode) break;
        stat = base[SUMIRE_DSI_STATUS];
        if (!sumire_tx_block(mode, now-start, stat)) break;
    }
    unsigned elapsed = (unsigned)((now - begin)*10/192);
    TX_ADD(waits,1);
    TX_ADD(slept_us,elapsed);
    unsigned prev = __atomic_load_n(&sumire_tx.max_us, __ATOMIC_RELAXED);
    while (prev < elapsed && !__atomic_compare_exchange_n(&sumire_tx.max_us,&prev,elapsed,
        true,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) {}
#undef TX_ADD
}
/* The workloop may reschedule a pending frame before taking it off
 * the queue. The usual 15.625/20 ms spacing still applies afterwards. */
static unsigned
sumire_tx_retry(uint64_t now)
{
    unsigned mode = sumire_tx_select(0);
    uint64_t start = __atomic_load_n(&sumire_tx_start, __ATOMIC_ACQUIRE);
    if (!mode || !start || now < start || now-start >= sumire_tx_cap) return 0;
    volatile uint32_t *base = __atomic_load_n(&sumire_tx_base, __ATOMIC_ACQUIRE);
    if (!base || !sumire_tx_block(mode, now-start, base[SUMIRE_DSI_STATUS])) return 0;
    ++sumire_tx.defers;
    uint64_t left = sumire_tx_cap - (now-start);
    if (mode == 2 && now-start < sumire_tx_pause)
        left = sumire_tx_pause - (now-start);
    if (left > 19200u && mode != 2) left = 19200u;
    return (unsigned)(left*10/192)+1u;
}
static void
sumire_tx_observe(volatile uint32_t *base, uint64_t now, uint32_t swap, bool before)
{
    if (!base) return;
    uint32_t ctrl = base[SUMIRE_DSI_CTRL], status = base[SUMIRE_DSI_STATUS];
    if ((ctrl & 7u) != 5u || status == 0xffffffffu) {
        __atomic_store_n(&sumire_tx_start, 0ULL, __ATOMIC_RELEASE);
        if (before && !(sumire_tx.first & 2u)) {
            sumire_tx.first |= 2;
            IOLog("Sumire link inactive tick=%llu ctrl=%x stat=%x\n", now, ctrl, status);
        }
        return;
    }
    if (!before) {
        __atomic_store_n(&sumire_tx_base,base,__ATOMIC_RELEASE);
        __atomic_store_n(&sumire_tx_start,swap ? now : 0ULL,__ATOMIC_RELEASE);
        if (sumire_tx_busy(status)) ++sumire_tx.armed;
        sumire_tx.stat |= status;
        return;
    }
    ++sumire_tx.kicks;
    uint64_t last = __atomic_load_n(&sumire_tx_start, __ATOMIC_ACQUIRE);
    if (sumire_tx_busy(status)) {
        ++sumire_tx.busy;
        if (last && now >= last && now-last >= sumire_tx_cap) ++sumire_tx.capped;
    }
    uint32_t fifo = base[SUMIRE_DSI_FIFO] & 0xcccc4489u;
    uint32_t timeout = base[SUMIRE_DSI_TIMEOUT] & 0x111u;
    uint32_t irq = base[SUMIRE_DSI_INTR] & 0x01010101u;
    uint32_t clk = base[SUMIRE_DSI_CLK] & (1u << 16);
    bool fresh = (fifo & ~sumire_tx.fifo) || (timeout & ~sumire_tx.timeout) ||
        (clk & ~sumire_tx.clk) || (irq & ~sumire_tx.irq & (1u<<24)) ||
        (status & ~sumire_tx.stat & (1u<<31));
    if (!(sumire_tx.first & 1u) || fresh) {
        sumire_tx.first |= 1;
        IOLog("Sumire link tick=%llu next=%u ctrl=%x stat=%x fifo=%x irq=%x timeout=%x pll=%x\n",
              now,swap,ctrl,status,fifo,irq,timeout,clk);
    }
    sumire_tx.stat |= status;
    sumire_tx.fifo |= fifo;
    sumire_tx.irq |= irq;
    sumire_tx.timeout |= timeout;
    sumire_tx.clk |= clk;
}
static void
sumire_tx_report(uint64_t now)
{
    IOLog("Sumire tx tick=%llu mode=%u kicks=%u busy=%u armed=%u capped=%u defers=%u stat=%x fifo=%x irq=%x timeout=%x pll=%x\n",
        now,sumire_tx_select(0),sumire_tx.kicks,sumire_tx.busy,sumire_tx.armed,sumire_tx.capped,
        sumire_tx.defers,sumire_tx.stat,sumire_tx.fifo,sumire_tx.irq,sumire_tx.timeout,sumire_tx.clk);
#define TX_GET(field) __atomic_load_n(&sumire_tx.field,__ATOMIC_RELAXED)
    IOLog("Sumire traffic tick=%llu near=%u busy=%u waits=%u capped=%u moved=%u us=%u peak=%u stat=%x\n",
        now,TX_GET(gpu),TX_GET(overlap),TX_GET(waits),TX_GET(timeouts),TX_GET(changed),
        TX_GET(slept_us),TX_GET(max_us),TX_GET(gpu_stat));
#undef TX_GET
}

/* Compare actual copied pixels rather than just two reads of the input.
 * Only the regular opaque 1242x2208 -> 1080x1920 path is eligible. The
 * probes never emit positions, colors or screen contents. One set of
 * samples lives until the same back buffer is overwritten or blanked. */
enum { SUMIRE_BITS_ROWS=48, SUMIRE_BITS_COLS=5, SUMIRE_BITS_N=SUMIRE_BITS_ROWS*SUMIRE_BITS_COLS };
struct SumireScreenSample {
    uint32_t swap;
    uint32_t rgb[SUMIRE_BITS_N][4];
};
static SumireScreenSample sumire_screen[2];
static struct {
    unsigned tested, later, mismatch, altered, different, drift, rough, peak, max_us, slow;
    uint64_t ticks;
} sumire_probes;
static unsigned sumire_probe_enable=1;
static unsigned
sumire_probe_mode(unsigned command)
{
    if (command == 'X' || command == 'Y')
        __atomic_store_n(&sumire_probe_enable, unsigned(command=='X'), __ATOMIC_RELAXED);
    return __atomic_load_n(&sumire_probe_enable,__ATOMIC_RELAXED);
}
static inline unsigned
sumire_probe_y(unsigned i, uint32_t id)
{
    return (i / SUMIRE_BITS_COLS)*40u + ((id + 11u*i) % 40u);
}
static inline unsigned
sumire_probe_b(unsigned i, uint32_t id)
{
    return (i % SUMIRE_BITS_COLS)*11u + ((id + 7u*i) % 10u);
}
/* Count high-frequency alternating edges on the source. Adjacent text and
 * small icons can also trigger this: never use the metric to reject frames. */
static inline bool
sumire_zigzag(const uint32_t *p)
{
    for (unsigned k=0;k<24;k+=8) {
        int a=(p[0]>>k)&255,b=(p[1]>>k)&255,c=(p[2]>>k)&255,d=(p[3]>>k)&255;
        int x=a-2*b+c, y=b-2*c+d;
        if ((x>48 && y < -48) || (x < -48 && y>48)) return true;
    }
    return false;
}
static void
sumire_probe_time(uint64_t t0)
{
    uint64_t diff = mach_absolute_time()-t0;
    sumire_probes.ticks += diff;
    unsigned us=(unsigned)(diff*10/192);
    if (us>sumire_probes.max_us) sumire_probes.max_us=us;
    if (us>900) ++sumire_probes.slow;
}
static void
sumire_check_old(unsigned slot, uintptr_t dst, uint32_t stride)
{
    if (slot>=2) return;
    SumireScreenSample *prev=&sumire_screen[slot];
    uint32_t id=prev->swap;
    prev->swap=0;
    if (!id || !sumire_probe_mode(0) || !dst || stride<4320) return;
    uint64_t t0=mach_absolute_time();
    unsigned diff=0;
    for (unsigned i=0;i<SUMIRE_BITS_N;++i) {
        const volatile uint32_t *row=(const volatile uint32_t *)(dst + (uint64_t)stride*sumire_probe_y(i,id));
        unsigned x=sumire_probe_b(i,id)*20;
        for (unsigned j=0;j<4;++j)
            diff += ((row[x+j]^prev->rgb[i][j]) & 0xffffffu) != 0;
    }
    ++sumire_probes.later;
    if (diff) {
        ++sumire_probes.altered;
        sumire_probes.drift+=diff;
        if (sumire_probes.altered<=4 || !(sumire_probes.altered%100))
            IOLog("Sumire changed swap=%u later=%u tick=%llu\n",id,diff,t0);
    }
    sumire_probe_time(t0);
}
static void
sumire_check_copy(unsigned slot, uintptr_t dst, uint32_t stride, uintptr_t src,
                  uint32_t pitch, const uint32_t *sy, uint32_t id)
{
    if (slot>=2) return;
    SumireScreenSample *prev=&sumire_screen[slot];
    prev->swap=0;
    if (!id || !sumire_probe_mode(0) || !src || !dst || !sy || pitch<4968 || stride<4320) return;
    if (sumire_probes.slow>=4 && id%7) return;
    uint64_t t0=mach_absolute_time();
    unsigned diff=0,rough=0;
    for (unsigned i=0;i<SUMIRE_BITS_N;++i) {
        uint32_t y=sumire_probe_y(i,id), b=sumire_probe_b(i,id);
        if (sy[y]>=2208) return;
        const volatile uint32_t *source=(const volatile uint32_t *)(src+(uint64_t)pitch*sy[y]);
        const volatile uint32_t *target=(const volatile uint32_t *)(dst+(uint64_t)stride*y);
        uint32_t px[4];
        for (unsigned j=0;j<4;++j) {
            /* First four pixels are copied exactly by every 23:20 block. */
            px[j]=source[b*23+j];
            uint32_t value=target[b*20+j];
            prev->rgb[i][j]=value;
            diff+=((value^px[j]) & 0xffffffu) != 0;
        }
        rough+=sumire_zigzag(px);
    }
    prev->swap=id;
    ++sumire_probes.tested;
    sumire_probes.different+=diff;
    if (diff) ++sumire_probes.mismatch;
    if (rough>sumire_probes.peak) sumire_probes.peak=rough;
    if (rough>=24) ++sumire_probes.rough;
    if ((diff && (sumire_probes.mismatch<=4 || !(sumire_probes.mismatch%100))) ||
        (rough>=24 && (sumire_probes.rough<=4 || !(sumire_probes.rough%100))))
        IOLog("Sumire compare swap=%u diff=%u rough=%u tick=%llu\n",id,diff,rough,t0);
    sumire_probe_time(t0);
}
static void
sumire_probe_report(uint64_t tick)
{
    IOLog("Sumire verify tick=%llu enabled=%u copied=%u diff=%u px=%u later=%u altered=%u drift=%u rough=%u peak=%u cost_us=%llu max_us=%u slow=%u\n",
        tick,sumire_probe_mode(0),sumire_probes.tested,sumire_probes.mismatch,sumire_probes.different,
        sumire_probes.later,sumire_probes.altered,sumire_probes.drift,sumire_probes.rough,sumire_probes.peak,
        sumire_probes.ticks*10/192,sumire_probes.max_us,sumire_probes.slow);
}
extern "C" unsigned sumire_usage_select(unsigned key);
extern "C" void sumire_usage_report(uint64_t now);
static unsigned sumire_use_request;
static unsigned sumire_filter, sumire_samples = 1;
static void sumire_emit_mark(unsigned command);
/* v44 diagnostic scanout. RGB memory layout only. The panel always
 * receives its original DCS pixel format. The normal 32-bit buffers are
 * maintained in every mode for partial updates, snapshots and rollback. */
enum { S44_W=1080, S44_H=1920, S44_ROW=4352, S44_PAGE=6*1024*1024,
       S44_POOL=2*S44_PAGE, S44_BASE=0x04800000, S44_RGB=0x236ff,
       S44_PACK=0x03020001, S44_UNPACK=0x00020001 };
struct S44Layout { uint32_t stride,format,unpack; };
static inline S44Layout
s44_layout(unsigned mode)
{
    if (mode=='K' || mode=='Z') return {3264,0x2243fu,S44_UNPACK};
    if (mode=='L') return {2176,0x22216u,S44_UNPACK};
    return {S44_ROW,S44_RGB,S44_PACK};
}
static inline bool
s44_packed(unsigned mode)
{
    return mode=='K' || mode=='L' || mode=='Z';
}
static inline bool
s44_replay(unsigned mode)
{
    return mode=='H' || mode=='J';
}
static inline unsigned
s44_offset(unsigned slot)
{
    return slot ? S44_PAGE : 0u;
}
static_assert(3264*S44_H<=S44_PAGE && S44_H*S44_ROW<=S44_POOL,"scanout bounds");
static inline uint32_t
s44_rgb565(uint32_t bgr)
{
    return ((bgr>>8)&0xf800u) | ((bgr>>5)&0x07e0u) | ((bgr>>3)&31u);
}
static inline unsigned
s44_mark(unsigned row)
{
    /* Five uniform, mid-brightness horizontal sections on the right. */
    const unsigned c[]={0x526880,0x9c6362,0x608873,0x838383,0x516382};
    return c[row/384];
}
template<bool six, bool stripe>
static inline void
s44_line(const uint32_t *src, uint32_t *normal, uint32_t *out, unsigned row)
{
    for (unsigned b=0;b<54;++b,src+=23,normal+=20) {
        /* Same nearest-neighbour taps as the 32-bit downsampler.
         * Source blocks alternate between 4- and 8-byte alignment. */
        uint32_t p[20];
        __builtin_memcpy(p,src,28);
        __builtin_memcpy(p+7,src+8,28);
        __builtin_memcpy(p+14,src+16,24);
        __builtin_memcpy(normal,p,80);
        for (unsigned i=0;i<20;i+=4) {
            if (six) {
                *out++=s44_rgb565(p[i]) | (s44_rgb565(p[i+1])<<16);
                *out++=s44_rgb565(p[i+2]) | (s44_rgb565(p[i+3])<<16);
            } else {
                unsigned a=p[i],c=p[i+1],d=p[i+2],e=p[i+3];
                if (stripe && b>=44 && b<51) a=c=d=e=s44_mark(row);
                *out++=(a&0xffffffu) | (c<<24);
                *out++=((c>>8)&0xffffu) | (d<<16);
                *out++=((d>>16)&255u) | (e<<8);
            }
        }
    }
}
static inline void
s44_convert(unsigned mode, const uint32_t *src, uint32_t *normal, uint32_t *out, unsigned row)
{
    if (mode=='L') s44_line<true,false>(src,normal,out,row);
    else if (mode=='Z') s44_line<false,true>(src,normal,out,row);
    else s44_line<false,false>(src,normal,out,row);
}
static inline bool
s44_route(unsigned version, unsigned sel, unsigned ctl, unsigned dsi)
{
    /* MDSS 1.9.x, interface 1 (DSI0), command mode, no 3D. */
    return (version>>16)==0x1009 && ((sel>>8)&255u)==1u &&
        (ctl&0xa007fu)==0x20020u && (dsi&7u)==5u;
}
static inline bool
s44_eligible(unsigned w, unsigned h, unsigned row, uint64_t first,
             uint64_t second, unsigned front, unsigned current)
{
    return w==S44_W && h==S44_H && row==S44_ROW &&
        first==0x03400000u && second==0x03c00000u && front<2 &&
        current==(front ? second : first);
}
static inline bool
s44_can_repeat(uint64_t tick, uint64_t last, uint64_t spacing, unsigned status,
    bool dirty, bool pending, bool off, bool blank, bool waking)
{
    return !dirty && !pending && !off && !blank && !waking && last &&
        tick>=last && tick-last>=spacing && tick-last>=384000 &&
        status!=0xffffffffu && !(status&5u);
}
static inline void
s44_config(volatile uint32_t *pipe, unsigned address, S44Layout layout)
{
    pipe[0x14/4]=address;
    pipe[0x24/4]=layout.stride;
    pipe[0x30/4]=layout.format;
    pipe[0x34/4]=layout.unpack;
}
static inline void s44_order(void) { __asm__ volatile("dsb sy" ::: "memory"); }
/* MDSS 1.9 command output. Only acquire an unused one-frame MISR.
 * A sample is comparable only to a repeat of the same generation.
 * Never print signatures or wait for the registers to become ready. */
struct S44Signature {
    volatile uint32_t *control;
    uint32_t reference;
    unsigned seen,pairs,changed,missing,blocked,acquired;
    bool valid,armed;
};
static inline void
s44_collect(S44Signature &s, bool finish)
{
    if (!s.armed) return;
    uint32_t state=s.control[0];
    if ((state&~0x3ffu) || (state&255u)>1u) {
        s.armed=s.valid=false;
        s.blocked=1;
        ++s.missing;
        return;
    }
    if (state&0x200u) {
        uint32_t value=s.control[1];
        ++s.seen;
        if (s.valid) {
            ++s.pairs;
            if (s.reference!=value) ++s.changed;
        } else {
            s.reference=value;
            s.valid=true;
        }
    } else if (!finish) return;
    else ++s.missing;
    s.control[0]=0;
    s44_order();
    s.armed=false;
}
static inline void
s44_arm(S44Signature &s)
{
    if (!s.control || s.blocked || s.armed) return;
    unsigned prior=s.control[0];
    /* DONE from our last sample can be sticky after disabling. */
    if (prior && !(s.acquired && prior==0x200u)) {
        s.blocked=1;
        return;
    }
    s.control[0]=0x400u;
    s44_order();
    s.control[0]=0x101u;
    s44_order();
    s.armed=true;
    s.acquired=1;
}
static inline void
s44_new_input(S44Signature &s)
{
    s44_collect(s,true);
    s.valid=false;
}
static inline bool
s44_window(unsigned mode, bool automatic, uint64_t age, bool real, bool dark)
{
    if (dark || (automatic && real)) return false;
    unsigned seconds=automatic ? 4u : s44_replay(mode) ? 10u : 35u;
    return age < seconds*19200000ULL;
}
static inline bool
s44_verify_line(const uint32_t *normal, const uint32_t *data, unsigned mode,
                unsigned row, unsigned start)
{
    for (unsigned i=0;i<4;++i) {
        unsigned x=start+i;
        unsigned expected=normal[x]&0xffffffu;
        if (mode=='L') {
            unsigned px=(data[x/2]>>((x&1)*16))&65535u;
            if (px!=s44_rgb565(expected)) return false;
        } else {
            if (mode=='Z' && x>=880 && x<1020) expected=s44_mark(row);
            const uint8_t *at=(const uint8_t *)data+3*x;
            unsigned px=at[0] | ((unsigned)at[1]<<8) | ((unsigned)at[2]<<16);
            if (px!=expected) return false;
        }
    }
    return true;
}
/* Workloop-owned. The USB reader only posts a one-byte request. */
static unsigned s44_request;
static struct {
    volatile uint32_t *mdss, *mdp, *lm, *intf;
    IOMemoryDescriptor *mem;
    IOMemoryMap *map;
    uintptr_t aux;
    uint64_t initial, real, prepared, next_report, release_at, queue_until;
    unsigned boot,mode,active,staged,staged_id,staged_slot,irq,first,logged,queued,epoch;
    unsigned frames,repeats,alt,miss,clones,clonetime,slow,peak,cost,checked,wrong;
    unsigned snapshots,busy,lines,cross,pp_peak,fifo,timeout;
    uint64_t extras;
    bool eligible,automatic,cloned;
    S44Signature mixer,output;
} s44;
static inline bool
s44_path(AppleCLCD *fb)
{
    return s44.mdss && s44.mdp && fb->fMdpCtl && fb->fDsi0 && fb->fActivePipe &&
        fb->fDoubleBuffer && fb->fFrontBuf<2 && fb->fBufPixels[0] && fb->fBufPixels[1] &&
        fb->fPixels==fb->fBufPixels[fb->fFrontBuf] &&
        s44_route(s44.mdss[0],s44.mdp[1],fb->fMdpCtl[0x14/4],fb->fDsi0[1]) &&
        fb->fActivePipe[0]==((S44_H<<16)|S44_W);
}
static void
s44_observe(AppleCLCD *fb,uint64_t now,bool timer)
{
    if (!s44.first) {
        if (!timer || !op2_fb_instance || now<fb->fBootStartMachTime ||
            now-fb->fBootStartMachTime<4*19200000ULL) return;
        s44.first=1;
        s44.mode='E';
        s44.mdss=(volatile uint32_t *)ml_io_map(0xfd900000,0x2000);
        if (!s44.mdss) return;
        s44.mdp=s44.mdss+0x1000/4;
    }
    if (!s44.mdp || !fb->fMdpCtl || !fb->fActivePipe || !fb->fMdpPP || !fb->fDsi0) return;
    uint32_t intr=s44.mdp[0x14/4];
    if (intr==0xffffffffu) return;
    uint32_t added=intr & ~s44.irq;
    s44.irq|=intr;
    volatile uint32_t *pipe=fb->fActivePipe,*pp=fb->fMdpPP;
    if (!s44.logged || (added&0x55000000u) || (timer && s44.logged==1 && op2_fb_present_count)) {
        if (!s44.logged) {
            s44.eligible=s44_path(fb) &&
                s44_eligible(fb->fWidth,fb->fHeight,fb->fRowBytes,fb->fBufPhys[0],fb->fBufPhys[1],
                             fb->fFrontBuf,pipe[0x14/4]) && pipe[0x24/4]==S44_ROW &&
                pipe[0x30/4]==S44_RGB && pipe[0x34/4]==S44_PACK;
            if (s44.eligible) {
                s44.lm=(volatile uint32_t *)ml_io_map(0xfd945000,0x1000);
                s44.intf=(volatile uint32_t *)ml_io_map(0xfd96b000,0x1000);
            }
        }
        s44.logged=op2_fb_present_count ? 2 : 1;
        IOLog("Sumire mdss tick=%llu rev=%x mdp=%x sel=%x ctl=%x layers=%x pipe=%x fmt=%x unpack=%x stride=%u irq=%x eligible=%u\n",
            now,s44.mdss[0],s44.mdp[0],s44.mdp[1],fb->fMdpCtl[5],fb->fMdpCtl[0],
            fb->fPipeFlushBit,pipe[12],pipe[13],pipe[9],intr,(unsigned)s44.eligible);
        IOLog("Sumire scan tick=%llu tear=%x vs=%x ht=%x init=%x start=%x thresh=%x out=%x pp=%x wm0=%x wm1=%x wm2=%x qos=%x fetch=%x\n",
            now,pp[0],pp[1],pp[2],pp[4],pp[7],pp[6],pp[10],pp[11],pipe[20],pipe[21],
            pipe[22],pipe[27],pipe[18]);
        if (s44.eligible) {
            unsigned fetch=fb->fPipeFlushBit==8 ? 16 : fb->fPipeFlushBit==1 ? 1 : 10;
            unsigned rd=0,wr=0,unequal=0;
            for (unsigned i=0;i<15;++i) {
                unsigned r=s44.mdp[0x130/4+i], w=s44.mdp[0x80/4+i];
                for (unsigned b=0; b<3 && i*3+b<44; ++b) {
                    unsigned a=(r>>(8*b))&255u, c=(w>>(8*b))&255u;
                    rd+=a==fetch; wr+=c==fetch; unequal+=a!=c;
                }
            }
            IOLog("Sumire smp tick=%llu fetch=%u rd=%u wr=%u unequal=%u\n",now,fetch,rd,wr,unequal);
        }
    }
    if (!timer) return;
    ++s44.snapshots;
    uint32_t status=fb->fDsi0[SUMIRE_DSI_STATUS];
    if (sumire_tx_busy(status)) {
        ++s44.busy;
        s44.fifo|=fb->fDsi0[SUMIRE_DSI_FIFO]&0xcccc4489u;
        s44.timeout|=fb->fDsi0[SUMIRE_DSI_TIMEOUT]&0x111u;
        unsigned pos=pp[11]&0xffffu, out=pp[10]&0xffffu;
        if (pos>s44.pp_peak) s44.pp_peak=pos;
        if (pos && pos<=S44_H) {
            ++s44.lines;
            if (out<pos) ++s44.cross;
        }
    }
}
static bool
s44_reserve(void)
{
    if (s44.aux) return true;
    uint64_t pa=op2_carveout_alloc_slot(S44_POOL);
    if (!pa) return false;
    if (pa==S44_BASE && pa+S44_POOL<=OP2_CARVEOUT_BASE+OP2_CARVEOUT_SIZE) {
        s44.mem=IOMemoryDescriptor::withPhysicalAddress(pa,S44_POOL,kIODirectionInOut);
        if (s44.mem) s44.map=s44.mem->map(kIOMapWriteCombineCache);
        if (s44.map && s44.map->getLength()>=S44_POOL)
            s44.aux=(uintptr_t)s44.map->getVirtualAddress();
        if (s44.aux) return true;
        OSSafeReleaseNULL(s44.map);
        OSSafeReleaseNULL(s44.mem);
    }
    op2_carveout_free_slot(pa);
    return false;
}
static void
s44_report(uint64_t now)
{
    IOLog("Sumire panel tick=%llu mode=%c auto=%u active=%u frames=%u replay=%u alt=%u skip=%u clones=%u clone_us=%u slow=%u peak=%u cost=%u checks=%u wrong=%u\n",
        now,(int)s44.mode,(unsigned)s44.automatic,s44.active,s44.frames,s44.repeats,s44.alt,s44.miss,
        s44.clones,s44.clonetime,s44.slow,s44.peak,s44.cost,s44.checked,s44.wrong);
    IOLog("Sumire misr tick=%llu mode=%c lm=%u pairs=%u diff=%u missed=%u block=%u link=%u pairs2=%u diff2=%u missed2=%u block2=%u\n",
        now,(int)s44.mode,s44.mixer.seen,s44.mixer.pairs,s44.mixer.changed,s44.mixer.missing,s44.mixer.blocked,
        s44.output.seen,s44.output.pairs,s44.output.changed,s44.output.missing,s44.output.blocked);
}
static void
s44_status(uint64_t now)
{
    if (!s44.first) return;
    IOLog("Sumire mdp tick=%llu mode=%c epoch=%u shown=%u irq=%x polls=%u busy=%u line=%u out_lt_pp=%u peak=%u fifo=%x timeout=%x\n",
        now,(int)s44.mode,s44.epoch,(unsigned)(s44.active!=0),s44.irq,s44.snapshots,s44.busy,
        s44.lines,s44.cross,s44.pp_peak,s44.fifo,s44.timeout);
}
static void
s44_finish(uint64_t now,unsigned reason)
{
    if (s44.mode && s44.mode!='E') {
        s44_new_input(s44.mixer);
        s44_new_input(s44.output);
        s44_report(now);
        ++s44.epoch;
        s44.release_at=now+250*19200ULL;
        IOLog("Sumire panelend tick=%llu old=%c reason=%u restore=%u\n",
            now,(int)s44.mode,reason,(unsigned)(s44.active!=0));
    }
    s44.mode='E';
    s44.automatic=s44.cloned=false;
    s44.staged=0;
}
static bool
s44_start(AppleCLCD *fb,unsigned key,uint64_t now,bool automatic)
{
    if (!s44.eligible || !s44_path(fb) || s44.active ||
        !s44_eligible(fb->fWidth,fb->fHeight,fb->fRowBytes,fb->fBufPhys[0],fb->fBufPhys[1],
                      fb->fFrontBuf,fb->fActivePipe[0x14/4]) ||
        fb->fActivePipe[0x30/4]!=S44_RGB || fb->fActivePipe[0x24/4]!=S44_ROW ||
        fb->fActivePipe[0x34/4]!=S44_PACK) return false;
    if (key!='H' && !s44_reserve()) return false;
    s44.mode=key;
    ++s44.epoch;
    s44.initial=now;
    s44.automatic=automatic;
    s44.next_report=now+19200000ULL;
    s44.frames=s44.repeats=s44.alt=s44.miss=s44.clones=s44.clonetime=0;
    s44.cost=s44.peak=s44.slow=s44.checked=s44.wrong=0;
    s44.prepared=0;
    s44.mixer=S44Signature{};
    s44.output=S44Signature{};
    if (s44_replay(key)) {
        if (s44.lm) s44.mixer.control=s44.lm+0x380/4;
        if (s44.intf) s44.output.control=s44.intf+0x980/4;
    }
    IOLog("Sumire panelstart tick=%llu mode=%c auto=%u stride=%u fmt=%x\n",
        now,(int)key,(unsigned)automatic,s44_layout(key).stride,s44_layout(key).format);
    return true;
}
/* A new real frame always invalidates both comparisons. The standard
 * address, stride and format were just programmed by the normal path. */
static void
s44_real(AppleCLCD *fb,uint32_t swap,uint64_t now)
{
    unsigned mode=s44.staged;
    s44.staged=0;
    s44.cloned=false;
    s44.real=swap ? now : 0;
    if (s44.active && s44.mode=='E')
        IOLog("Sumire restored tick=%llu normal=2\n",now);
    s44.active=0;
    if (s44.automatic || !swap) s44_finish(now,3);
    if (!s44.mode || s44.mode=='E') return;
    s44_new_input(s44.mixer);
    s44_new_input(s44.output);
    if (!s44_path(fb) || now<s44.initial || !s44_window(s44.mode,false,now-s44.initial,true,false)) {
        s44_finish(now,4);
        return;
    }
    if (!s44_packed(s44.mode)) return;
    if (!mode || mode!=s44.mode || swap!=s44.staged_id || !s44.aux ||
        s44.staged_slot!=fb->fFrontBuf || fb->fFrontBuf>1) {
        ++s44.miss;
        return;
    }
    unsigned base=S44_BASE+s44_offset(fb->fFrontBuf);
    s44_config(fb->fActivePipe,base,s44_layout(mode));
    s44.active=base;
    ++s44.frames;
}
/* The timer never blocks waiting for a measurement or a transfer.
 * A swap, blank, wake, or pending flip always takes priority. */
static inline bool
s44_idle_locked(AppleCLCD *fb,uint64_t tick)
{
    return s44_can_repeat(tick,op2_fb_last_kick,sumire_spacing(),fb->fDsi0[SUMIRE_DSI_STATUS],
        fb->fDirty,fb->fFlipPending,fb->fPowerOff,fb->fNeedBlank,fb->fWakeAt || tick<fb->fLightAt);
}
static void
s44_tick(AppleCLCD *fb,uint64_t now)
{
    unsigned req=__atomic_exchange_n(&s44_request,0u,__ATOMIC_ACQ_REL);
    IOLockLock(fb->fLock);
    bool dark=fb->fNeedBlank || fb->fPowerOff || fb->fWakeAt || now<fb->fLightAt;
    bool work=fb->fDirty || fb->fFlipPending;
    IOLockUnlock(fb->fLock);
    if (dark) {
        s44.boot=2;
        s44.queued=0;
        s44_finish(now,2);
        return;
    }
    s44_observe(fb,now,true);
    if (!s44.first) return;
    if (req) { s44.queued=0; s44.queue_until=0; }
    if (s44.queued && (!s44.active || now>=s44.queue_until)) {
        req=s44.queued;
        s44.queued=0;
    }
    bool real=fb->fUserlandTookOver || op2_fb_present_count;
    if (real || req) s44.boot=2;
    if (s44.mode!='E') {
        s44_collect(s44.mixer,false);
        s44_collect(s44.output,false);
        if (req || now<s44.initial || !s44_window(s44.mode,s44.automatic,now-s44.initial,real,dark))
            s44_finish(now,req ? 1 : 0);
        else if (now>=s44.next_report) {
            s44_report(now);
            s44.next_report=now+19200000ULL;
        }
    }
    /* At boot the progress bar is complete. Repeat that image for 4 s,
     * then alternate it with one identical, privately reserved copy.
     * Do not resume this sequence after the first swap or a power event. */
    bool automatic=false;
    if (!req && !work && s44.boot<2 && s44.mode=='E' && s44.eligible &&
        fb->fBootStartMachTime && now>fb->fBootStartMachTime && fb->fLastProgressPct==100) {
        uint64_t age=now-fb->fBootStartMachTime;
        if (age>=36*19200000ULL) s44.boot=2;
        else if (age>=(s44.boot ? 28u : 23u)*19200000ULL) {
            req=s44.boot++ ? 'J' : 'H';
            automatic=true;
        }
    }
    /* If the alternate slot is still being scanned, restore the last
     * normal frame before accepting another timed experiment. */
    if (req && req!='E' && s44.active && !automatic &&
        (now<s44.queue_until || !s44.queue_until)) {
        s44.queued=req;
        s44.queue_until=now+19200000ULL;
        req=0;
    }
    if (req && req!='E') {
        s44.queue_until=0;
        if ((!s44_packed(req) && !s44_replay(req)) || (!real && !automatic) ||
            !s44_start(fb,req,now,automatic)) {
            IOLog("Sumire panelrefuse tick=%llu mode=%c eligible=%u aux=%u restore=%u\n",
                now,(int)req,(unsigned)s44.eligible,(unsigned)(s44.aux!=0),(unsigned)(s44.active!=0));
            req=0;
        }
    }
    if (req && !automatic) sumire_emit_mark(req);
    if (s44.aux && !work && !s44.active && s44.mode=='E' && !s44.queued &&
        now>=s44.release_at && now>=op2_fb_last_kick+120*19200ULL && s44_path(fb) &&
        fb->fActivePipe[5]==fb->fBufPhys[fb->fFrontBuf] && !(fb->fDsi0[SUMIRE_DSI_STATUS]&5u)) {
        /* Give the shared allocator back its third slot after the test.
         * Never lend out pixels left over from a previous screen. */
        bzero((void *)s44.aux,S44_POOL);
        s44_order();
        s44.aux=0;
        OSSafeReleaseNULL(s44.map);
        OSSafeReleaseNULL(s44.mem);
        op2_carveout_free_slot(S44_BASE);
        IOLog("Sumire aux released tick=%llu\n",now);
    }
    bool restore=s44.mode=='E' && s44.active;
    if (work || (!restore && !s44_replay(s44.mode)) || !s44_path(fb)) return;
    if (!restore && !s44.automatic && !s44.real) return;
    IOLockLock(fb->fLock);
    bool idle=s44_idle_locked(fb,now);
    IOLockUnlock(fb->fLock);
    if (!idle) return;
    if (s44.mode=='J' && !s44.cloned) {
        if (s44.active || !s44.aux || (s44.real && now-s44.real<120*19200ULL) ||
            (s44.prepared && now-s44.prepared<200*19200ULL)) return;
        uint64_t start=mach_absolute_time();
        memcpy((void *)s44.aux,(const void *)fb->fPixels,(size_t)S44_ROW*S44_H);
        s44_order();
        s44.prepared=mach_absolute_time();
        s44.clonetime+=(unsigned)((s44.prepared-start)*10/192);
        ++s44.clones;
        s44.cloned=true;
        if (s44.prepared-start>60*19200ULL) {
            s44_finish(s44.prepared,5);
            return;
        }
        /* Return to the workloop before arming the next transfer. */
        return;
    }
    uint32_t normal=(uint32_t)fb->fBufPhys[fb->fFrontBuf];
    if (fb->fActivePipe[0x14/4]!=(s44.active ? s44.active : normal)) {
        ++s44.miss;
        if (!restore) s44_finish(now,6);
        return;
    }
    IOLockLock(fb->fLock);
    uint64_t tick=mach_absolute_time();
    if (!s44_idle_locked(fb,tick)) {
        IOLockUnlock(fb->fLock);
        return;
    }
    bool alternate=s44.mode=='J' && !s44.active;
    if (!restore) {
        s44_collect(s44.mixer,true);
        s44_collect(s44.output,true);
        s44_arm(s44.mixer);
        s44_arm(s44.output);
        ++s44.repeats;
        if (alternate) ++s44.alt;
    }
    s44.active=alternate ? (unsigned)S44_BASE : 0u;
    s44_config(fb->fActivePipe,alternate ? (unsigned)S44_BASE : normal,s44_layout('E'));
    s44_order();
    op2_fb_kick_panel(fb->fMdpCtl,fb->fPipeFlushBit);
    ++s44.extras;
    IOLockUnlock(fb->fLock);
    if (restore) IOLog("Sumire restored tick=%llu normal=1\n",tick);
}
static inline unsigned
s44_copy_begin(AppleCLCD *fb,unsigned slot,uint32_t swap)
{
    if (!s44_packed(s44.mode) || !s44.aux || slot>=2 || slot==fb->fFrontBuf ||
        !swap || !s44_path(fb) || s44.active==S44_BASE+s44_offset(slot)) return 0;
    unsigned current=fb->fActivePipe[0x14/4];
    if (current!=(s44.active ? s44.active : (unsigned)fb->fBufPhys[fb->fFrontBuf])) return 0;
    return s44.mode;
}
static void
s44_copy_done(unsigned mode,unsigned slot,uint32_t swap,uintptr_t dst,uint64_t start)
{
    s44_order();
    const unsigned stride=s44_layout(mode).stride;
    uintptr_t base=s44.aux+s44_offset(slot);
    unsigned wrong=0;
    for (unsigned i=0;i<32;++i) {
        unsigned y=i*60+((swap+17*i)%60),x=((swap+43*i)%270)*4;
        const uint32_t *normal=(const uint32_t *)(dst+y*S44_ROW);
        const uint32_t *trial=(const uint32_t *)(base+y*stride);
        wrong+=!s44_verify_line(normal,trial,mode,y,x);
    }
    ++s44.checked;
    s44.wrong+=wrong;
    uint64_t now=mach_absolute_time();
    unsigned us=(unsigned)((now-start)*10/192);
    s44.cost+=us;
    if (us>s44.peak) s44.peak=us;
    if (us>50000) ++s44.slow;
    if (wrong || s44.slow>=4 || us>120000) {
        s44_finish(now,wrong ? 7 : 8);
        return;
    }
    s44.staged=mode;
    s44.staged_slot=slot;
    s44.staged_id=swap;
}
/* Sumire v45. Measure an external frame reference without changing
 * the pin mux, clocks, PP0, interrupts or the panel's DCS state.
 * One display workloop consumes a sample from a preemptible thread. */
enum { S45_MS=19200u, S45_PERIOD=320000u, S45_MIN=307200u, S45_MAX=332800u,
       S45_VALID=850*S45_MS, S45_JITTER=2304u };
struct S45Measure {
    uint64_t first,last;
    unsigned n,low,high,cycles;
};
static inline uint64_t
s45_diff(uint64_t a,uint64_t b)
{
    return a>b ? a-b : b-a;
}
static bool
s45_push(S45Measure &m,uint64_t tick)
{
    if (!tick || tick<=m.last) return false;
    if (m.last) {
        uint64_t gap=tick-m.last;
        if (gap<100*S45_MS/1000) return false;
        /* Four real edges are still required. An isolated missing edge
         * counts as two intervals, never as a second measured edge. */
        unsigned cycles=(gap>=2*S45_MIN && gap<=2*S45_MAX) ? 2u : 1u;
        if (gap>=cycles*S45_MIN && gap<=cycles*S45_MAX) {
            unsigned step=(unsigned)((gap+cycles/2)/cycles);
            if (step<m.low) m.low=step;
            if (step>m.high) m.high=step;
            m.last=tick;
            m.cycles+=cycles;
            ++m.n;
            return m.n>=4 && m.high-m.low<=S45_JITTER;
        }
    }
    m.cycles=0;
    m.first=m.last=tick;
    m.n=1;
    m.low=S45_MAX;
    m.high=0;
    return false;
}
static inline bool
s45_input(unsigned cfg)
{
    unsigned function=(cfg>>2)&15u;
    return cfg!=0xffffffffu && !(cfg&0x200u) && function<=1;
}
/* Keep each reference in a single atomic word. Period occupies 20 bits.
 * Reject wrapped edges rather than inferring an epoch from an old lock. */
static uint64_t
s45_reference(uint64_t edge,unsigned step)
{
    if (!edge || edge>=(1ULL<<44) || step<S45_MIN || step>S45_MAX) return 0;
    return (edge<<20)|step;
}
static bool
s45_fresh(uint64_t sample,uint64_t now)
{
    unsigned step=sample&0xfffffu;
    uint64_t edge=sample>>20;
    return edge && step>=S45_MIN && step<=S45_MAX && now>=edge && now-edge<=S45_VALID;
}
static uint64_t
s45_correct(uint64_t sample,uint64_t edge)
{
    if (!s45_fresh(sample,edge)) return 0;
    unsigned step=sample&0xfffffu;
    uint64_t dt=edge-(sample>>20);
    unsigned cycles=(unsigned)((dt+step/2)/step);
    if (cycles<4 || s45_diff(dt,(uint64_t)cycles*step)>2*S45_JITTER) return 0;
    return s45_reference(edge,(unsigned)((dt+cycles/2)/cycles));
}
struct S45Plan {
    uint64_t ready,aim,due;
    unsigned step,mode;
};
static S45Plan
s45_plan(uint64_t now,uint64_t last,unsigned spacing,unsigned mode,uint64_t sample)
{
    S45Plan p={};
    if (!mode || mode>5 || !now || last>now || spacing>20*S45_MS ||
        now>(~0ULL-40*S45_MS)) return p;
    if (mode!=5 && !s45_fresh(sample,now)) return p;
    unsigned step=mode==5 ? S45_PERIOD : (unsigned)(sample&0xfffffu);
    uint64_t anchor=mode==5 ? 0 : sample>>20;
    unsigned phase=mode==5 ? 0 : ((mode-1)*step)/4;
    uint64_t first=last && last+spacing>now ? last+spacing : now;
    unsigned since=(unsigned)((first-anchor+step-phase)%step);
    /* Keep a frame which just made the edge, instead of losing a cycle
     * to sub-millisecond timer or memcpy variation. */
    p.aim=since<=S45_MS/2 && first>=since ? first-since : first+step-since;
    p.due=p.aim>first ? p.aim : first;
    if (p.due-now>20*S45_MS || (mode!=5 && !s45_fresh(sample,p.due))) return S45Plan{};
    p.mode=mode; p.ready=now; p.step=step;
    return p;
}
static unsigned
s45_delay(const S45Plan &p,uint64_t now,unsigned current)
{
    if (!p.mode || current!=p.mode || now<p.ready || now>=p.due || p.due-now>20*S45_MS) return 0;
    return (unsigned)((p.due-now)*10/192)+1;
}
static bool
s45_aligned(const S45Plan &p,uint64_t when)
{
    return p.step && when>=p.ready && s45_diff(when,p.aim)<=S45_MS;
}
static unsigned
s45_phase(uint64_t sample,uint64_t when)
{
    if (!s45_fresh(sample,when)) return 4;
    unsigned step=sample&0xfffffu;
    return (unsigned)(((when-(sample>>20))%step)*4/step);
}
/* The display workloop sets a demand deadline. No individual workloop
 * callback spins on GPIO. Reading TLMM GPIO10 uses pin config + input
 * only; neither the interrupt latch nor the pin configuration is written. */
static uint64_t s45_demand, s45_sample;
static unsigned s45_force,s45_select=1,s45_requests,s45_generation,s45_published;
/* Only the worker publishes. A concurrent sleep invalidates both an old
 * reference and any publication still in flight for that generation. */
static uint64_t
s45_read_sample(void)
{
    unsigned gen=__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE);
    if (gen!=__atomic_load_n(&s45_published,__ATOMIC_ACQUIRE)) return 0;
    uint64_t ref=__atomic_load_n(&s45_sample,__ATOMIC_ACQUIRE);
    if (gen!=__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE)) return 0;
    return ref;
}
static inline bool
s45_awake(uint64_t now,unsigned gen)
{
    return gen==__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE) &&
        now<__atomic_load_n(&s45_demand,__ATOMIC_ACQUIRE);
}
/* v46. The high pulse may be shorter than the old IODelay(2) loop.
 * Read the input directly in bounded windows, outside every IOKit lock.
 * Predict the 13th edge, normally polling for about 2-3 ms per 211 ms. */
static uint64_t
s46_next(uint64_t sample,uint64_t now)
{
    if (!s45_fresh(sample,now)) return 0;
    unsigned step=sample&0xfffffu;
    uint64_t edge=sample>>20;
    uint64_t n=(now-edge+step-1+S45_MS/2)/step;
    if (n<4) n=4;
    uint64_t next=edge+n*step;
    return next-edge<=S45_VALID ? next : 0;
}
static uint64_t
s46_backoff(unsigned lost)
{
    return (lost<=1 ? 300u : lost==2 ? 800u : 3000u)*S45_MS;
}
static void
s45_reader(__unused void *arg,__unused wait_result_t reason)
{
    const volatile uint32_t *gpio=(const volatile uint32_t *)ml_io_map(0xfd511000,0x1000);
    if (!gpio) {
        IOLog("Sumire TE unavailable gpio-map\n");
        return;
    }
    unsigned tries=0,miss=0,updates=0,seen=0,prior=0,lost=0,kept=0,slips=0;
    uint64_t retry=0,spent=0;
    for (;;) {
        uint64_t now=mach_absolute_time();
        unsigned gen=__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE);
        if (!s45_awake(now,gen)) {
            if (gen!=prior) retry=0;
            IOSleep(100);
            continue;
        }
        if (__atomic_exchange_n(&s45_force,0u,__ATOMIC_ACQ_REL) || gen!=prior) {
            __atomic_store_n(&s45_sample,0ULL,__ATOMIC_RELEASE);
            prior=gen;
            retry=0;
            lost=0;
        }
        if (now<retry) {
            uint64_t ms=(retry-now)/S45_MS;
            IOSleep((unsigned)(ms>100 ? 100 : ms ? ms : 1));
            continue;
        }
        unsigned cfg=gpio[0xa0/4];
        if (!s45_input(cfg)) {
            __atomic_store_n(&s45_sample,0ULL,__ATOMIC_RELEASE);
            if (!seen++) IOLog("Sumire TE unavailable tick=%llu cfg=%x\n",now,cfg);
            retry=now+10*19200000ULL;
            continue;
        }
        uint64_t sample=s45_read_sample();
        uint64_t predicted=s46_next(sample,now);
        bool tracking=predicted!=0;
        if (tracking && predicted-now>3*S45_MS) {
            IOSleep((unsigned)((predicted-now)/S45_MS)-2);
            continue;
        }
        S45Measure m={};
        unsigned reads=0,ones=0,edges=0,gaps=0;
        bool high=(gpio[0xa4/4]&1u)!=0;
        uint64_t before=mach_absolute_time(),begin=before,stamp=before,good=0;
        if (tracking && predicted<=begin) { ++slips; IOSleep(1); continue; }
        uint64_t end=tracking ? predicted+S45_MS : begin+92*S45_MS;
        /* No masking or change of scheduling policy. A preempted reader
         * must not manufacture an edge at the time it resumed. */
        while (stamp>=begin && stamp<end && reads<350000u) {
            unsigned v=gpio[0xa4/4];
            stamp=mach_absolute_time();
            if (v==0xffffffffu || stamp<before || !s45_awake(stamp,gen)) break;
            ++reads;
            bool level=(v&1u)!=0;
            ones+=level;
            if (stamp-before>1536u) ++gaps;
            else if (level && !high) {
                ++edges;
                if (tracking) {
                    good=s45_correct(sample,stamp);
                    if (good) break;
                } else if (s45_push(m,stamp)) {
                    good=s45_reference(stamp,(unsigned)((m.last-m.first+m.cycles/2)/m.cycles));
                    break;
                }
            }
            high=level;
            before=stamp;
        }
        if (!s45_awake(stamp,gen)) continue;
        if (stamp<begin || gpio[0xa0/4]!=cfg) {
            __atomic_store_n(&s45_sample,0ULL,__ATOMIC_RELEASE);
            IOSleep(300);
            continue;
        }
        ++tries;
        spent+=stamp-begin;
        uint64_t out=good;
        if (good) { ++updates; lost=0; }
        else {
            ++miss;
            ++lost;
            /* One late poll or one missing pulse cannot advance the phase.
             * Keep at most two misses within the original expiry time. */
            if (tracking && !edges && lost<=2 && s45_fresh(sample,stamp)) {
                out=sample;
                ++kept;
            }
        }
        __atomic_store_n(&s45_sample,out,__ATOMIC_RELEASE);
        __atomic_store_n(&s45_published,gen,__ATOMIC_RELEASE);
        if (tries<=4 || (!good && (miss<=6 || !(miss%10))) || (good && (!tracking || !(updates%40)))) {
            IOLog("Sumire sensor tick=%llu cfg=%x reads=%u ones=%u edges=%u gaps=%u dur_us=%u tracking=%u period=%u ok=%u miss=%u\n",
                stamp,cfg,reads,ones,edges,gaps,(unsigned)((stamp-begin)*10/192),
                (unsigned)tracking,(unsigned)(good&0xfffffu),updates,miss);
            IOLog("Sumire poll tick=%llu retained=%u slides=%u lost=%u window_us=%llu\n",
                stamp,kept,slips,lost,spent*10/192);
        }
        if (good) {
            retry=0;
            unsigned step=good&0xfffffu;
            IOSleep(13*step/S45_MS-2);
        } else if (tracking) {
            retry=0;
            IOSleep(out ? 13 : 65);
        } else {
            retry=stamp+s46_backoff(lost);
            IOSleep(100);
        }
    }
}
static void
s45_invalidate(void)
{
    __atomic_store_n(&s45_demand,0ULL,__ATOMIC_RELEASE);
    __atomic_store_n(&s45_force,0u,__ATOMIC_RELEASE);
    __atomic_fetch_add(&s45_generation,1u,__ATOMIC_ACQ_REL);
    __atomic_store_n(&s45_sample,0ULL,__ATOMIC_RELEASE);
}
static void
s45_demand_edge(uint64_t now)
{
    static bool started;
    if (!started) {
        started=true;
        thread_t thread;
        if (kernel_thread_start(s45_reader,NULL,&thread)==KERN_SUCCESS) thread_deallocate(thread);
        else IOLog("Sumire TE unavailable thread\n");
    }
    __atomic_store_n(&s45_demand,now+1500*S45_MS,__ATOMIC_RELEASE);
}
/* All scheduling state other than the command byte and reference belongs
 * to the display workloop. Never sleep or poll TLMM on this workloop. */
static struct {
    S45Plan pending;
    uint64_t next, cost, late_us;
    unsigned swap, epoch, total, missing, bypass, planned, hit, late, watchdog;
    unsigned stopped, deferred, peak, hist[5], wired, faults, span;
    bool asleep;
    uint64_t primeWake, primeTick;
    unsigned launchMode, launchPhase;
} s45;
static void
s45_wire(AppleCLCD *fb, uint64_t now)
{
    const volatile uint32_t *d=fb->fDsi0, *m=s45_mmcc;
    if (!s44.eligible || !s44_path(fb) || !d || d[2]==0xffffffffu) return;
    IOLog("Sumire wire tick=%llu trig=%x lane=%x lane_ctrl=%x phyerr=%x eot=%x clkout=%x cmd=%x dcs=%x stream=%x size=%x\n",
        now,d[0x84/4],d[0xa8/4],d[0xac/4],d[0xb4/4],d[0xcc/4],d[0xc4/4],
        d[0x40/4],d[0x44/4],d[0x58/4],d[0x5c/4]);
    if (!m) return;
    unsigned pclk=m[0x2314/4],byte=m[0x233c/4];
    IOLog("Sumire clocks tick=%llu vsync=%x src=%x cfg=%x mdp=%x pclk=%x byte=%x pcfg=%x m=%x n=%x d=%x bcfg=%x\n",
        now,m[0x2328/4],m[0x2080/4],m[0x2084/4],m[0x2044/4],pclk,byte,m[0x2004/4],
        m[0x2008/4],m[0x200c/4],m[0x2010/4],m[0x2124/4]);
    /* DSI0 20nm PHY starts at +0x500 in this existing 4 KiB map.
     * Its timing bank is not part of the shifted DSI host registers. */
    if ((pclk&0x80000001u)==1 && (byte&0x80000001u)==1 && (m[0x2308/4]&0x80000001u)==1) {
        const volatile uint32_t *t=d+0x640/4;
        IOLog("Sumire phy tick=%llu timing=%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x,%x\n",
            now,t[0],t[1],t[2],t[3],t[4],t[5],t[6],t[7],t[8],t[9],t[10],t[11]);
    }
}

static void
s45_status(uint64_t now)
{
    uint64_t ref=s45_read_sample();
    unsigned hz=s45_fresh(ref,now) ? (unsigned)(ref&0xfffffu) : 0;
    IOLog("Sumire sync tick=%llu mode=%u epoch=%u period=%u starts=%u plan=%u hit=%u late=%u stale=%u bypass=%u cancel=%u\n",
        now,s45_select,s45.epoch,hz,s45.total,s45.planned,s45.hit,s45.late,s45.missing,s45.bypass,s45.stopped);
    IOLog("Sumire phase45 tick=%llu epoch=%u q0=%u q1=%u q2=%u q3=%u unknown=%u us=%llu peak=%u late_us=%llu slow=%u wide=%u phyerr=%x\n",
        now,s45.epoch,s45.hist[0],s45.hist[1],s45.hist[2],s45.hist[3],s45.hist[4],
        s45.cost,s45.peak,s45.late_us,s45.watchdog,s45.span,s45.faults);
    s45.next=now+19200000ULL;
}
static void
s45_clear(void)
{
    if (s45.pending.mode) ++s45.stopped;
    s45.pending=S45Plan{};
    s45.swap=0;
}
static bool
s45_dark(AppleCLCD *fb,uint64_t now)
{
    IOLockLock(fb->fLock);
    bool dark=fb->fPowerOff || fb->fNeedBlank || fb->fWakeAt || now<fb->fLightAt;
    IOLockUnlock(fb->fLock);
    return dark;
}
/* Optional, bounded on-screen comparison. The counter and reference
 * patch are added only to the inactive 32-bit copy. Real swaps retain
 * priority. Extra starts never touch buffer contents, addresses or format. */
static struct {
    S45Plan echo;
    uint64_t start, stage, visible, last, next, sum;
    unsigned mode,action,generation,painted,shown,repeats,real,hit,late,drop,miss,peak;
} s46;
static void
s46_summary(uint64_t now,unsigned why)
{
    IOLog("Sumire sweep tick=%llu mode=%u reason=%u visible=%llu real=%u repeats=%u hit=%u late=%u missed=%u stale=%u us=%llu peak=%u\n",
        now,s46.mode,why,s46.visible,s46.real,s46.repeats,s46.hit,s46.late,s46.drop,s46.miss,s46.sum,s46.peak);
}
static bool
s46_idle_user(AppleCLCD *fb,uint64_t now)
{
    return !fb->fNeedBlank && !fb->fPowerOff && !fb->fWakeAt && now>=fb->fLightAt &&
        !fb->fFingerDown && fb->fAction==s46.action &&
        s46.generation==__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE);
}
static bool
s47_normal(AppleCLCD *fb)
{
    return fb->fUserlandTookOver && fb->fPresentNow && s44.eligible &&
        s44.mode=='E' && !s44.active && !s44.queued && s44_path(fb) &&
        !sumire_tx_select(0) && sumire_spacing()==300000ULL &&
        s44_eligible(fb->fWidth,fb->fHeight,fb->fRowBytes,fb->fBufPhys[0],fb->fBufPhys[1],
            fb->fFrontBuf,fb->fActivePipe[5]) && fb->fActivePipe[9]==S44_ROW &&
        fb->fActivePipe[12]==S44_RGB && fb->fActivePipe[13]==S44_PACK;
}
static bool
s46_route(AppleCLCD *fb)
{
    return s44.real && s47_normal(fb);
}
/* After blanking s44.real is zero. Restart only the existing TE reader
 * once per logical wake. Keep the display dark for replay and all tests
 * until noteKick sees the first actual swap. No transfer from this path. */
static void
s47_prime(AppleCLCD *fb,uint64_t now)
{
    if (s45_select!=1 || s46.mode) return;
    IOLockLock(fb->fLock);
    uint64_t wake=fb->fWakeAt;
    bool ready=wake && now>=wake && now>=fb->fLightAt &&
        !fb->fPowerOff && !fb->fNeedBlank && !fb->fFlipPending &&
        wake!=s45.primeWake && s47_normal(fb);
    if (ready) {
        s45.primeWake=wake;
        s45.primeTick=now;
        /* Paired with power transitions under fLock. The normal display
         * path owns thread creation. Never create or wait for a thread here. */
        __atomic_store_n(&s45_demand,now+1500*S45_MS,__ATOMIC_RELEASE);
    }
    IOLockUnlock(fb->fLock);
    if (ready) IOLog("Sumire wakeprime tick=%llu wake=%llu\n",now,wake);
}
static bool
s47_can_arm(AppleCLCD *fb,uint64_t now)
{
    IOLockLock(fb->fLock);
    uint64_t wake=fb->fWakeAt;
    bool allowed=!fb->fPowerOff && !fb->fNeedBlank && now>=fb->fLightAt &&
        (!wake || (s45_select==1 && wake==s45.primeWake && now>=s45.primeTick &&
                   !s46.mode && s47_normal(fb)));
    IOLockUnlock(fb->fLock);
    return allowed;
}

static unsigned
s46_series(AppleCLCD *fb,uint64_t now,unsigned request)
{
    if (!s46.mode && request!='7') return request;
    IOLockLock(fb->fLock);
    if (!s46.mode) {
        s46.action=fb->fAction;
        s46.generation=__atomic_load_n(&s45_generation,__ATOMIC_ACQUIRE);
    }
    bool active=s46_idle_user(fb,now);
    IOLockUnlock(fb->fLock);
    bool valid=active && s46_route(fb);
    if (!s46.mode) {
        if (!valid) {
            IOLog("Sumire sweeprefuse tick=%llu awake=%u\n",now,(unsigned)active);
            return 0;
        }
        s46.start=now;
        s46.mode=1;
        sumire_emit_mark('7');
    } else {
        unsigned why=0;
        if (request) why=1;
        else if (!valid) why=2;
        else if (now<s46.start || now-s46.start>=26*19200000ULL ||
                 (!s46.visible && now-s46.stage>1500*S45_MS)) why=3;
        else if (!s46.visible || now<s46.visible || now-s46.visible<4*19200000ULL ||
                 fb->fFlipPending) return 0;
        s46_summary(now,why);
        if (why || s46.mode==5) {
            s46={};
            return request>='0' && request<='6' ? request : (unsigned)'0';
        }
        ++s46.mode;
    }
    s46.stage=now;
    s46.echo=S45Plan{};
    s46.visible=s46.next=s46.last=s46.sum=0;
    s46.real=s46.repeats=s46.painted=s46.shown=s46.hit=s46.late=s46.peak=s46.drop=s46.miss=0;
    return '0'+s46.mode;
}
static void
s46_label(AppleCLCD *fb,unsigned slot,uintptr_t dst,uint32_t swap)
{
    if (!s46.mode || !swap || slot>1 || !dst || dst!=fb->fBufPixels[slot] ||
        slot==fb->fFrontBuf || !s46_route(fb)) return;
    /* Five fixed positions on a neutral field make the current phase
     * identifiable on a short recording without exposing a clock or ID. */
    for (unsigned y=136;y<232;++y) {
        volatile uint32_t *row=(volatile uint32_t *)(dst+(uint64_t)y*S44_ROW);
        for (unsigned x=300;x<780;++x) {
            unsigned n=(x-300)/96;
            bool dot=((x-300)%96>=16 && (x-300)%96<80 && y>=152 && y<216);
            row[x]=dot ? (n<s46.mode ? 0xffffffffu : 0xff505050u) : 0xff202020u;
        }
    }
    /* The measurement of the ordinary copy has already completed. Do
     * not count the deliberately changed pixels as post-copy drift. */
    sumire_screen[slot].swap=0;
    s46.painted=swap;
}
static void
s46_real(uint32_t swap,uint64_t stamp)
{
    if (!s46.mode) return;
    s46.echo=S45Plan{};
    s46.shown=0;
    ++s46.real;
    if (swap && swap==s46.painted) {
        s46.shown=swap;
        if (!s46.visible) {
            s46.visible=stamp;
            IOLog("Sumire squares tick=%llu mode=%u\n",stamp,s46.mode);
        }
    }
    s46.painted=0;
}
/* Schedule at most one copy-free START at a time. The lock spans only
 * final eligibility checks and the normal flush/start sequence. No GPIO
 * polling, sleeping or IODelay occurs while it is held. */
static void
s46_repeat(AppleCLCD *fb,uint64_t now)
{
    if (!s46.mode || !s46.shown || !s46.visible || s45_select!=s46.mode ||
        now<s46.visible || now-s46.visible>=4*19200000ULL || now<s46.start ||
        now-s46.start>=26*19200000ULL || !s46_route(fb)) return;
    s45_demand_edge(now);
    unsigned delay=0;
    IOLockLock(fb->fLock);
    if (!s46_idle_user(fb,now) || fb->fDirty || fb->fFlipPending) {
        s46.echo=S45Plan{};
        IOLockUnlock(fb->fLock);
        return;
    }
    uint64_t stamp=mach_absolute_time();
    uint64_t last=op2_fb_last_kick;
    if (last!=s46.last) s46.echo=S45Plan{};
    if (last && last<=stamp && stamp-last<20*S45_MS) {
        delay=sumire_timer_us(last+20*S45_MS,stamp);
    } else if (s44_idle_locked(fb,stamp)) {
        if (!s46.echo.mode) {
            s46.echo=s45_plan(stamp,last,300000u,s46.mode,s45_read_sample());
            s46.last=last;
        }
        if (!s46.echo.mode) ++s46.miss;
        else if (s46.mode!=5 && !s45_fresh(s45_read_sample(),stamp)) {
            ++s46.miss;
            s46.echo=S45Plan{};
        } else if (stamp>=s46.echo.due) {
            if (stamp-s46.echo.due>2*S45_MS) ++s46.drop;
            else {
                /* The front slot has not changed since its last real
                 * swap. The panel is idle and at least 20 ms have passed. */
                op2_fb_kick_panel(fb->fMdpCtl,fb->fPipeFlushBit);
                uint64_t end=mach_absolute_time();
                ++s44.extras;
                ++s46.repeats;
                if (s45_aligned(s46.echo,end)) ++s46.hit;
                else ++s46.late;
                uint64_t err=s45_diff(end,s46.echo.aim);
                unsigned us=(unsigned)((err>19200000ULL ? 19200000ULL : err)*10/192);
                if (us>s46.peak) s46.peak=us;
                s46.sum+=us;
                delay=20000;
            }
            s46.echo=S45Plan{};
        } else delay=s45_delay(s46.echo,stamp,s46.mode);
    }
    IOLockUnlock(fb->fLock);
    if (!delay) return;
    fb->fPresentNow->setTimeoutUS(delay);
    /* A real SwapEnd, sleep, or wake racing the timer always wins. */
    IOLockLock(fb->fLock);
    bool urgent=fb->fDirty || fb->fNeedBlank;
    IOLockUnlock(fb->fLock);
    if (urgent) fb->fPresentNow->setTimeoutUS(1);
}
static void
s45_tick(AppleCLCD *fb,uint64_t now)
{
    unsigned request=__atomic_exchange_n(&s45_requests,0u,__ATOMIC_ACQ_REL);
    bool was_sweep=s46.mode!=0;
    request=s46_series(fb,now,request);
    if (s45_dark(fb,now)) {
        if (was_sweep || s46.mode) {
            if (s46.mode) { s46_summary(now,2); s46={}; }
            s45_select=0;
            ++s45.epoch;
        }
        if (!s45.asleep) {
            s45.asleep=true;
            s45_invalidate();
            s45_clear();
            s45.wired=0;
        }
        s47_prime(fb,now);
        return;
    }
    s45.asleep=false;
    if (request>='0' && request<='6') {
        s45_status(now);
        s45_clear();
        s45_select=request-'0';
        ++s45.epoch;
        if (s45_select==0 || s45_select==6) s45_invalidate();
        if (s45_select==6) __atomic_store_n(&s45_force,1u,__ATOMIC_RELEASE);
        if (s45_select && s44.eligible) s45_demand_edge(now);
        uint64_t ref=s45_read_sample();
        IOLog("Sumire align tick=%llu mode=%u epoch=%u eligible=%u lock=%u\n",now,
            s45_select,s45.epoch,(unsigned)s44.eligible,(unsigned)s45_fresh(ref,now));
        sumire_emit_mark(request);
        s45_status(now);
    }
    if (!s44.eligible || s44.mode!='E' || s44.active) return;
    if (!s45.wired || (s45.wired==1 && op2_fb_present_count)) {
        s45.wired=op2_fb_present_count ? 2 : 1;
        s45_wire(fb,now);
        if (s45_select) s45_demand_edge(now);
    }
    if (fb->fDsi0) {
        unsigned err=fb->fDsi0[0xb4/4];
        if (err!=0xffffffffu) s45.faults|=err;
    }
    if (now>=s45.next && (s45.total || s45.wired==1)) {
        static unsigned last=~0u;
        if (last!=s45.total) { last=s45.total; s45_status(now); }
    }
}

/* The copy is finished. It is safe to release the client now. An armed
 * flip protects the back slot from newer swaps until its timer expires. */
static bool
s45_arm(AppleCLCD *fb,uint64_t now,uint32_t swap)
{
    s45_clear();
    if (!swap || !fb->fPresentNow || !s44.eligible || s44.mode!='E' || s44.active ||
        !s45_select || !s47_can_arm(fb,now) || !s44_path(fb)) return false;
    s45_demand_edge(now);
    if (s45_select==6 || sumire_tx_select(0) || sumire_spacing()!=300000ULL) {
        ++s45.bypass;
        return false;
    }
    uint64_t ref=s45_read_sample();
    S45Plan p=s45_plan(now,op2_fb_last_kick,300000u,s45_select,ref);
    if (!p.mode) {
        if (s45_select!=5 && !s45_fresh(ref,now)) ++s45.missing;
        else ++s45.bypass;
        return false;
    }
    s45.pending=p;
    s45.swap=swap;
    ++s45.planned;
    if (p.due>now) ++s45.deferred;
    return p.due>now;
}

static void
s45_sent(uint32_t swap,uint64_t before,uint64_t after)
{
    s46_real(swap,after);
    if (!swap) { s45_clear(); return; }
    ++s45.total;
    s45.launchPhase=s45_phase(s45_read_sample(),after);
    s45.launchMode=s45.swap==swap ? s45.pending.mode : 0;
    ++s45.hist[s45.launchPhase];
    /* The launch is bracketed by the clock reads immediately before
     * CTL_FLUSH and after CTL_START. Discard wide spans as timing hits. */
    bool wide=before>after || after-before>S45_MS/10;
    if (wide) ++s45.span;
    if (!s45.pending.mode) return;
    const S45Plan &p=s45.pending;
    if (s45.swap==swap && p.mode==s45_select && after>=p.ready) {
        uint64_t dt=after-p.ready;
        unsigned us=(unsigned)((dt>19200000ULL ? 19200000ULL : dt)*10/192);
        if (us>s45.peak) s45.peak=us;
        s45.cost+=us;
        if (!wide && s45_aligned(p,after)) ++s45.hit;
        else {
            ++s45.late;
            uint64_t diff=s45_diff(after,p.aim);
            s45.late_us+=(diff>19200000ULL ? 19200000ULL : diff)*10/192;
        }
        if (dt>25*S45_MS) ++s45.watchdog;
        s45.pending=S45Plan{};
        s45.swap=0;
    } else s45_clear();
}
static unsigned
s45_wait(uint64_t now,unsigned spacing)
{
    unsigned delay=s45_delay(s45.pending,now,s45_select);
    if (op2_fb_last_kick && op2_fb_last_kick<=now && now-op2_fb_last_kick<spacing) {
        unsigned minDelay=sumire_timer_us(op2_fb_last_kick+spacing,now);
        if (minDelay>delay) delay=minDelay;
    }
    return delay;
}
extern "C" void sumire_ui_mode(unsigned command);
void sumire_ui_mode(unsigned command)
{
    AppleCLCD *fb = op2_fb_instance;
    if (!fb || !fb->fLab) return;
    switch (command) {
    case 'A': __atomic_store_n(&sumire_filter, 0, __ATOMIC_RELAXED); break;
    case 'B': __atomic_store_n(&sumire_filter, 1, __ATOMIC_RELAXED); break;
    case 'Q': __atomic_store_n(&sumire_samples, 0, __ATOMIC_RELAXED); break;
    case 'S': __atomic_store_n(&sumire_samples, 1, __ATOMIC_RELAXED); break;
    case 'C': __atomic_store_n(&sumire_barrier, 1, __ATOMIC_RELAXED); break;
    case 'D': __atomic_store_n(&sumire_barrier, 0, __ATOMIC_RELAXED); break;
    case 'N': case 'R':
#if defined(ARM64_BOARD_SUMIRE)
        (void)sumire_io_priority(command);
#endif
        break;
    case 'T': case 'V': (void)sumire_pace_mode(command); break;
    case 'U': case 'W': (void)sumire_surface_mode(command); break;
    case 'F': case 'G': case 'P': (void)sumire_tx_select(command); break;
    case 'X': case 'Y': (void)sumire_probe_mode(command); break;
    case 'I': case 'O':
        /* The USB handler never acquires the surface lock. */
        __atomic_store_n(&sumire_use_request,command,__ATOMIC_RELEASE);
        return;
    case '0': case '1': case '2': case '3': case '4': case '5': case '6': case '7':
        __atomic_store_n(&s45_requests,command,__ATOMIC_RELEASE);
        return;
    case 'H': case 'J': case 'K': case 'L': case 'Z': case 'E':
        __atomic_store_n(&s44_request,command,__ATOMIC_RELEASE);
        return;
    case 'M': break;
    default: return;
    }
    sumire_emit_mark(command);
}
static void sumire_emit_mark(unsigned command)
{
#if defined(ARM64_BOARD_SUMIRE)
    IOLog("Sumire UI mark=%c tick=%llu filter=%u samples=%u prio=%u copywait=%u pace=%u read=%u tx=%u use=%u check=%u\n", (int)command, mach_absolute_time(),
        __atomic_load_n(&sumire_filter, __ATOMIC_RELAXED), __atomic_load_n(&sumire_samples, __ATOMIC_RELAXED),
        sumire_io_priority(0), __atomic_load_n(&sumire_barrier, __ATOMIC_RELAXED),
        sumire_pace_mode(0), sumire_surface_mode(0),sumire_tx_select(0),sumire_usage_select(0),sumire_probe_mode(0));
#endif
}

/* A completed physical press only. All writers run under the display
 * lock, after the HID enqueue. Bit zero is direction, the rest is time. */
static uint64_t s48_click, s48_begin;
static unsigned s48_held;
static void
s48_edge(unsigned key, bool down, uint64_t tick, bool ready)
{
    unsigned bit=key==0xe9 ? 1u : key==0xea ? 2u : 0u;
    if (!ready || !bit) {
        s48_begin=0;
        s48_held=0;
        __atomic_store_n(&s48_click,0ULL,__ATOMIC_RELEASE);
        return;
    }
    if (down) {
        __atomic_store_n(&s48_click,0ULL,__ATOMIC_RELEASE);
        s48_begin=s48_held ? 0 : tick;
        s48_held|=bit;
        return;
    }
    if (!(s48_held & bit)) return;
    s48_held&=~bit;
    if (!s48_held && s48_begin && tick>=s48_begin &&
        tick-s48_begin>=15*19200ULL && tick-s48_begin<=450*19200ULL &&
        s48_begin<=(~0ULL>>1))
        __atomic_store_n(&s48_click,(s48_begin<<1)|(bit==1),__ATOMIC_RELEASE);
    s48_begin=0;
}
extern "C" uint64_t sumire_volume_click(void);
uint64_t sumire_volume_click(void)
{
    return __atomic_load_n(&s48_click,__ATOMIC_ACQUIRE);
}

/* v49. Process only posted touch records, under fLock. A reader gets a
 * recent finished upward stroke, never the path, position or an input API. */
static uint64_t s49_swipe;
static struct {
    uint64_t first;
    unsigned x,y,dx,dy,steps;
} s49_pan;
static void
s49_motion(bool down,bool wasDown,unsigned x,unsigned y,uint64_t t,bool ready)
{
    if (!ready || (down && !wasDown)) {
        __atomic_store_n(&s49_swipe,0ULL,__ATOMIC_RELEASE);
        s49_pan={};
        if (ready && t && y>=64224u && y<=65535u && x<=65535u) {
            s49_pan.first=t;
            s49_pan.x=x;
            s49_pan.y=y;
        }
        return;
    }
    if (!s49_pan.first) return;
    if (!wasDown || t<s49_pan.first || t-s49_pan.first>800*19200ULL ||
        x>65535u || y>65535u) {
        s49_pan={};
        return;
    }
    unsigned dx=x>s49_pan.x ? x-s49_pan.x : s49_pan.x-x;
    unsigned dy=y<s49_pan.y ? s49_pan.y-y : 0;
    if (dx>s49_pan.dx) s49_pan.dx=dx;
    if (dy>s49_pan.dy) s49_pan.dy=dy;
    if (down) { ++s49_pan.steps; return; }
    bool ok=s49_pan.steps>=2 && t-s49_pan.first>=50*19200ULL &&
        dy>=7864u && dy>=s49_pan.dx && s49_pan.dy-dy<3277u;
    if (ok) __atomic_store_n(&s49_swipe,t,__ATOMIC_RELEASE);
    s49_pan={};
}
extern "C" uint64_t sumire_bottom_stroke(void);
uint64_t sumire_bottom_stroke(void)
{
    return __atomic_load_n(&s49_swipe,__ATOMIC_ACQUIRE);
}

extern "C" void sumire_fb_note_input(unsigned key, bool down, uint64_t stamp, unsigned x, unsigned y);
void sumire_fb_note_input(unsigned key, bool down, uint64_t stamp, unsigned x, unsigned y)
{
    AppleCLCD *fb = op2_fb_instance;
    if (!fb || !fb->fLock) return;
    IOLockLock(fb->fLock);
    if (!key) {
        if (!fb->fGestureLastInput) fb->fLastSubmission = 0;
        fb->fGestureLastInput = stamp;
        if (fb->fVolumeWindowStart && !fb->fVolumeTouch && stamp >= fb->fVolumeWindowStart) {
            fb->fVolumeTouch = true;
            IOLog("Sumire volume touch start=%llu age_ms=%llu\n", fb->fVolumeWindowStart,
                (stamp - fb->fVolumeWindowStart) / 19200);
        }
        ++fb->fGestureEvents;
    }
    if (fb->fLab)
        s49_motion(down,fb->fFingerDown,x,y,stamp,
            !key && !fb->fPowerOff && !fb->fWakeAt && !fb->fNeedBlank && stamp>=fb->fLightAt);
    if (key && fb->fLab)
        s48_edge(key,down,stamp,!fb->fPowerOff && !fb->fWakeAt && !fb->fNeedBlank);
    bool edge = key || down != fb->fFingerDown;
    if (!key) fb->fFingerDown = down;
    bool lab = fb->fLab;
    if (lab && down && edge) {
        ++fb->fAction;
        fb->fActionAt = stamp;
        fb->fFirstSwap = fb->fFirstKick = false;
        fb->fNextSample = stamp + 300 * 19200ULL;
    }
    if (lab) fb->fActionLast = stamp;
    unsigned seq = fb->fAction;
    bool off = fb->fPowerOff;
    IOLockUnlock(fb->fLock);
    if (lab && edge)
        IOLog("Sumire event id=%u key=%x down=%u tick=%llu off=%u\n",
            seq, key, unsigned(down), stamp, unsigned(off));
}

/* Only kicks of real post-input swaps count. An old early copy, blank
 * transfer, console repaint or coalesced swap is not a new response. */
void AppleCLCD::noteKick(uint32_t id)
{
    uint64_t now = mach_absolute_time();
    IOLockLock(fLock);
    bool first = fLab && !fPowerOff && fFirstSwap && !fFirstKick &&
        (int32_t)(id - fActionSwap) >= 0 && now >= fActionAt;
    if (first) fFirstKick = true;
    unsigned seq = fAction;
    uint64_t start = fActionAt;
    uint64_t wake = 0;
    if (!fPowerOff && !fNeedBlank && fWakeAt && now >= fWakeAt) {
        wake = fWakeAt;
        fWakeAt = 0;
        /* Never re-arm darkness once the 250 ms backstop has elapsed.
         * Expediting a wake can only move the deadline earlier. */
        uint64_t ready = now + 18 * 19200ULL;
        if (ready < fLightAt) fLightAt = ready;
    }
    IOLockUnlock(fLock);
    if (fLab) {
        sumire_delivered(id, now);
        sumire_tiles_kick(id, now);
    }
    if (first)
        IOLog("Sumire kick id=%u swap=%u tick=%llu dt_us=%llu\n", seq, id, now, (now - start) * 10 / 192);
    if (wake && fLab)
        IOLog("Sumire wakephase tick=%llu wake=%llu prime=%llu mode=%u plan=%u phase=%u\n",
            now,wake,s45.primeWake==wake ? s45.primeTick : 0ULL,
            s45_select,s45.launchMode,s45.launchPhase);
    if (wake)
        IOLog("Sumire wake first kick tick=%llu age_ms=%llu\n", now, (now - wake) / 19200);
}

/* Keep logical wake separate from the WLED. A blank back buffer is
 * transferred at sleep, so a slow first wake frame cannot expose old UI. */
extern "C" bool sumire_panel_dark(void);
bool sumire_panel_dark(void)
{
    AppleCLCD *fb = op2_fb_instance;
    if (!fb || !fb->fLock) return false;
    IOLockLock(fb->fLock);
    bool dark = fb->fPowerOff || fb->fNeedBlank || mach_absolute_time() < fb->fLightAt;
    IOLockUnlock(fb->fLock);
    return dark;
}

void
AppleCLCD::vsyncFired(OSObject *owner, IOTimerEventSource *sender)
{
	AppleCLCD *fb = (AppleCLCD *)owner;
	uint64_t now = mach_absolute_time();
    if (fb->fLab) {
        s44.boot=2; /* Only explicit H/J, never repeat the slow boot copy. */
        s44_tick(fb,now);
        s45_tick(fb,mach_absolute_time());
        if (s46.mode) s46_repeat(fb,mach_absolute_time());
        now=mach_absolute_time();
        unsigned req=__atomic_exchange_n(&sumire_use_request,0u,__ATOMIC_ACQ_REL);
        if (req) {
            (void)sumire_usage_select(req);
            sumire_emit_mark(req);
        }
    }
	uint64_t count = ++fb->fVsyncCount;
	uint64_t values[6] = {
		(uint32_t)count, (uint32_t)(count >> 32),
		(uint32_t)now, (uint32_t)(now >> 32),
		0, 0,
	};

	/* 60s display timeline: WHEN does the panel go black (timer vs event).
	 * ~20 lines/run; survives the ring. */
	if ((count % 3600) == 0 && op2_fb_instance != NULL &&
	    op2_fb_instance->fPixels != 0) {
		uint32_t tl_nz = 0, tl_n = 0;
		const uint32_t *px = (const uint32_t *)op2_fb_instance->fPixels;
		uint64_t total = (uint64_t)op2_fb_instance->fWidth *
		    (uint64_t)op2_fb_instance->fHeight;
		for (uint64_t i = 0; i < total && tl_n < 2000; i += 997) {
			if ((px[i] & 0x00FFFFFFu) != 0) {
				tl_nz++;
			}
			tl_n++;
		}
		IOLog("OP2 FB TL min%llu: presents=%llu kicks=%llu shown=%u panel_nz=%u\n",
		    count / 3600, op2_fb_present_count, op2_fb_kick_count,
		    op2_fb_last_shown, tl_nz);
	}

	/* Animate authentic Apple boot progress bar smoothly until real userland UI takes over */
	if (!fb->fUserlandTookOver && fb->fPixels != 0) {
		/* MSM8994 counter runs at 19.2 MHz (19200 ticks per ms) */
		uint64_t elapsed_ticks = now - fb->fBootStartMachTime;
		uint32_t elapsed_ms = (uint32_t)(elapsed_ticks / 19200);
		uint32_t target_pct = 0;
		if (elapsed_ms < 3000) {
			target_pct = (elapsed_ms * 35) / 3000;
		} else if (elapsed_ms < 8000) {
			target_pct = 35 + ((elapsed_ms - 3000) * 35) / 5000;
		} else if (elapsed_ms < 15000) {
			target_pct = 70 + ((elapsed_ms - 8000) * 25) / 7000;
		} else if (elapsed_ms < 20000) {
			target_pct = 95 + ((elapsed_ms - 15000) * 5) / 5000;
		} else {
			target_pct = 100;
		}

		if (target_pct > fb->fLastProgressPct) {
			fb->fLastProgressPct = target_pct;
			fb->drawProgressBar(target_pct);
		}
	}

	IOLockLock(fb->fLock);
	for (unsigned int i = 0; i < fb->fClients->getCount(); i++) {
		IOMobileFramebufferUserClient *client =
		    (IOMobileFramebufferUserClient *)fb->fClients->getObject(i);
		client->notify(OP2_FB_NOTIFY_VSYNC, values, 6);
	}
	bool flush = fb->fNeedBlank || (fb->fDirty && (count % fb->fFlushTicks) == 0);
    bool started = false;
    // The framebuffer workloop owns the present/kick counters. Count each interval
    // in actual timer ticks; keep three seconds of tail for delayed submissions.
    constexpr uint64_t second = 19200000;
    uint64_t elapsed = 0, presents = 0, kicks = 0;
    unsigned inputs = 0, swaps = 0;
    bool displayOff = fb->fPowerOff;
    uint64_t volumeAge = 0, maxGap = 0, finished = 0;
    if (fb->fVolumeWindowStart && now >= fb->fVolumeWindowStart) {
        volumeAge = now - fb->fVolumeWindowStart;
        
    }
    if (fb->fGestureLastInput) {
        if (!fb->fGestureStart) {
            started = true;
            fb->fGestureStart = now;
            fb->fGesturePresents = op2_fb_present_count;
            fb->fGestureKicks = op2_fb_kick_count-s44.extras;
        } else if (now - fb->fGestureStart >= second) {
            elapsed = now - fb->fGestureStart;
            inputs = fb->fGestureEvents;
            swaps = fb->fGestureSwaps;
            presents = op2_fb_present_count - fb->fGesturePresents;
            kicks = op2_fb_kick_count - s44.extras - fb->fGestureKicks;
            maxGap = fb->fMaxGap;
            fb->fMaxGap = 0;
            if (fb->fVolumeWindowStart) {
                if (!displayOff && swaps >= 2 && presents >= 2) ++fb->fActiveWindows;
                else fb->fActiveWindows = 0;
                if ((volumeAge >= 4 * second && fb->fActiveWindows >= 2) ||
                    volumeAge >= 90 * second || displayOff) {
                    finished = fb->fVolumeWindowStart;
                    fb->fVolumeWindowStart = 0;
                }
            }
            fb->fGestureEvents = fb->fGestureSwaps = 0;
            fb->fGesturePresents = op2_fb_present_count;
            fb->fGestureKicks = op2_fb_kick_count-s44.extras;
            fb->fGestureStart = now;
            if (!fb->fVolumeWindowStart && now >= fb->fGestureLastInput && now - fb->fGestureLastInput >= 3 * second)
                fb->fLastSubmission = fb->fGestureStart = fb->fGestureLastInput = 0;
        }
    }
    // Sample a gap during recent input, even if an earlier swap landed in
    // the same one-second interval. A quiet screen is not itself a stall.
    bool probe = false;
    unsigned action = fb->fAction;
    uint64_t since = fb->fLastSubmission > fb->fActionAt ? fb->fLastSubmission : fb->fActionAt;
    if (fb->fLab && !displayOff && fb->fActionAt && now >= fb->fActionLast &&
        now - fb->fActionLast <= 3 * second && now >= fb->fNextSample &&
        now >= since && now - since >= 300 * 19200ULL && now >= fb->fLastSample + 450 * 19200ULL &&
        __atomic_load_n(&sumire_samples, __ATOMIC_RELAXED)) {
        fb->fLastSample = now;
        fb->fNextSample = now + (now - since < second ? 550 : 950) * 19200ULL;
        probe = true;
    }
    unsigned merged = fb->fMerged;
    if (elapsed) fb->fMerged = 0;
    IOLockUnlock(fb->fLock);
    sender->setTimeoutUS(OP2_FB_VSYNC_US);
#if defined(ARM64_BOARD_SUMIRE)
    static uint64_t lastSample;
    if (probe) {
        IOLog("Sumire gap id=%u tick=%llu ms=%llu\n", action, now, (now - since) / 19200);
        sumire_ui_stall_request();
    } else if (!fb->fLab && elapsed && !displayOff && inputs && swaps == 0 && presents == 0 &&
        op2_fb_present_count && (!lastSample || now - lastSample >= 3 * second)) {
        lastSample = now;
        sumire_ui_stall_request();
    }
    if (fb->fLab && !displayOff && op2_fb_present_count >= 8) {
        static bool ready;
        if (!ready) {
            ready = true;
            sumire_tone_ready();
        }
    }
    if (fb->fLab && (started || elapsed)) {
        sumire_io_window(now, elapsed != 0);
        if (elapsed) {
            sumire_gpu_report(now);
            sumire_surface_report(now);
            sumire_usage_report(now);
            sumire_tx_report(now);
            s44_status(now);
            sumire_probe_report(now);
            sumire_tiles_report(now);
        }
        if (elapsed)
            IOLog("Sumire pixels tick=%llu checked=%u changed=%u large=%u aba=%u copywait=%u waited=%u late=%u copy_us=%llu\n",
                now, sumire_checked, sumire_changed, sumire_large, sumire_returns,
                __atomic_load_n(&sumire_barrier, __ATOMIC_RELAXED),
                __atomic_load_n(&sumire_done_wait, __ATOMIC_RELAXED),
                __atomic_load_n(&sumire_late_wait, __ATOMIC_RELAXED), sumire_copy_time * 10 / 192);
        if (elapsed)
            IOLog("Sumire frames tick=%llu id=%u merged=%u thin=%u held=%u replaced=%u filter=%u\n",
                now, action, merged, fb->fThin, fb->fHeld, fb->fReplaced,
                __atomic_load_n(&sumire_filter, __ATOMIC_RELAXED));
    }
#endif
    if (finished) {
        sumire_volume_finish(finished);
        IOLog("Sumire volume end start=%llu age_ms=%llu off=%u active=%u\n",
            finished, volumeAge / 19200, unsigned(displayOff), swaps);
    }
    if (elapsed)
        IOLog("Sumire UI interval: ms=%llu input=%u submitted=%u present=%llu kicks=%llu off=%u volume_ms=%llu max_gap_us=%llu\n",
            elapsed / 19200, inputs, swaps, presents, kicks, unsigned(displayOff), volumeAge / 19200, maxGap * 10 / 192);
    if (flush) {
		fb->presentPending();   /* safety net; SwapEnd normally presents at once */
	}
}

/* Minimum spacing between DSI kicks: a command-mode transfer must finish
 * before the next START, or the START is lost and the panel keeps a stale
 * frame. V uses the old 15.625 ms, T tests 20 ms. */

static uint64_t op2_fb_perf_n, op2_fb_perf_sum_us, op2_fb_perf_max_us;
static uint64_t op2_fb_perf_deferred, op2_fb_perf_early, op2_fb_swapwait_timeouts, op2_fb_swapwait_waits;
static bool op2_fb_hwscale_active = false;  /* VIG scaler currently programmed (must be cleared for copy path) */
static uint64_t op2_fb_hwscale_count = 0;
static void op2_fb_thumb(OP2Surface *s, uint64_t pc);

void
AppleCLCD::presentNowFired(OSObject *owner, __unused IOTimerEventSource *sender)
{
	((AppleCLCD *)owner)->presentPending();
}

/* Workloop context only (vsync timer or present-now timer). */
void
AppleCLCD::presentPending(void)
{
    uint64_t now = mach_absolute_time();
    const uint64_t spacing = sumire_spacing();
    /* fFlipPending and the scanout registers belong to this workloop.
     * A sleep request invalidates stale content, but never blocks SwapWait. */
    IOLockLock(fLock);
    bool blank = fNeedBlank, asleep = fPowerOff;
    if (asleep && fDirty) {
        fDirty = false;
        if ((int32_t)(fLastSwapEndID - fCompletedSwapID) > 0)
            fCompletedSwapID = fLastSwapEndID;
        IOLockWakeup(fLock, &fCompletedSwapID, false);
    }
    bool newer = fDirty;
    IOLockUnlock(fLock);
    if (fLab && fPresentNow && !blank && !asleep && (newer || fFlipPending)) {
        unsigned delay=sumire_tx_retry(now);
        if (delay) {
            fPresentNow->setTimeoutUS(delay);
            return;
        }
    }
    if (blank) {
        if (fLab) { s45_clear(); s44.boot=2; s44_finish(now,2); }
        sumire_screen[0].swap=sumire_screen[1].swap=0;
        fFlipPending = fShortHold = fGoodBottom = false;
        if (fLab) {
            sumire_delivered(0, now);
            sumire_tiles_kick(0, now);
        }
        if (op2_fb_last_kick && now - op2_fb_last_kick < spacing) {
            if (fPresentNow) fPresentNow->setTimeoutUS(sumire_timer_us(op2_fb_last_kick + spacing, now));
            return;
        }
        uint32_t idx = fDoubleBuffer ? (fFrontBuf ^ 1) : fFrontBuf;
        if (fBufPixels[idx] && fActivePipe) {
            bzero((void *)fBufPixels[idx], (size_t)fRowBytes * fHeight);
            fFlipIdx = idx;
            fFlipPixels = fBufPixels[idx];
            fFlipPhys = fBufPhys[idx];
            fFlipSwap = 0;
            fFlipPending = true;
            flipAndKick();
        }
        IOLockLock(fLock);
        fNeedBlank = false;
        if (!fPowerOff) fLightAt = mach_absolute_time() + 18 * 19200ULL;
        IOLockUnlock(fLock);
        IOLog("Sumire blank tick=%llu\n", mach_absolute_time());
        if (newer && fPresentNow) fPresentNow->setTimeoutUS(1);
        return;
    }
    if (asleep) { if (fLab) s45_clear(); return; }
    if (fLab && s46.mode && !newer && !fFlipPending) {
        s46_repeat(this,now);
        return;
    }
    /* A new swap may arrive while the complete back slot is waiting for
     * TE. Let the older copied slot launch first. Keep fDirty untouched
     * until the next normal present path consumes the most recent record. */
    if (fLab && fFlipPending && s45.pending.mode) {
        unsigned delay=s45_wait(now,(unsigned)spacing);
        if (delay && fPresentNow) {
            fPresentNow->setTimeoutUS(delay);
            return;
        }
        IOLockLock(fLock);
        bool skip=fPowerOff || fNeedBlank;
        IOLockUnlock(fLock);
        if (skip) {
            s45_clear();
            if (fPresentNow) fPresentNow->setTimeoutUS(1);
            return;
        }
        flipAndKick();
        if (!newer) return;
        now=mach_absolute_time();
    }
    if (fFlipPending && fShortHold && !newer && now < fHoldUntil) {
        if (fPresentNow) fPresentNow->setTimeoutUS((uint32_t)((fHoldUntil - now) * 10 / 192 + 1));
        return;
    }
    bool early = false;
	if (op2_fb_last_kick != 0 && (now - op2_fb_last_kick) < spacing) {
		uint64_t wait_ticks = spacing - (now - op2_fb_last_kick);
		op2_fb_perf_deferred++;
		if (fPresentNow != NULL) {
			fPresentNow->setTimeoutUS((uint32_t)(wait_ticks * 10 / 192) + 50);
		}
		/* Too soon to kick, but copy the frame now (into the back buffer,
		 * which the panel is not reading) so the client can reuse its
		 * buffer; a deferred copy read it mid-render: the flashes. */
		if (!fDoubleBuffer) {
			return;
		}
		early = true;
    } else if (fFlipPending && !newer) {
        flipAndKick();
        return;
    }

	uint8_t *rec = NULL;
	IOLockLock(fLock);
	if (fDirty) {
		rec = fPresentRecord;
		memcpy(rec, fPending, OP2_FB_SWAP_REC_SIZE);
		fDirty = false;
	}
	IOLockUnlock(fLock);
	if (rec == NULL) {
		return;
	}

	uint32_t swapID = 0;
	memcpy(&swapID, rec + 0x40, 4);
	uint64_t t0 = mach_absolute_time();
	fEarlyCopy = early;
	fEarlyRejected = false;
    present(rec);
    fEarlyCopy = false;
    if (fFlipPending && fPresentNow) {
        uint64_t tick = mach_absolute_time();
        uint64_t due = fShortHold ? fHoldUntil : op2_fb_last_kick + spacing;
        if (fLab && s45.pending.mode && s45.pending.due>due) due=s45.pending.due;
        IOLockLock(fLock);
        bool queued = fDirty || fNeedBlank;
        IOLockUnlock(fLock);
        fPresentNow->setTimeoutUS(queued ? 1 : sumire_timer_us(due, tick));
    }
	uint64_t us = ((mach_absolute_time() - t0) * 10) / 192;
	if (early && fEarlyRejected) {
		/* Not a back-buffer frame: put it back for the timer to present. */
		IOLockLock(fLock);
		if (!fDirty) {
			memcpy(fPending, rec, OP2_FB_SWAP_REC_SIZE);
			fDirty = true;
		}
		IOLockUnlock(fLock);
		return;
	}
	if (early) {
		op2_fb_perf_early++;
	}

	IOLockLock(fLock);
	if ((int32_t)(swapID - fCompletedSwapID) > 0) {
		fCompletedSwapID = swapID;
	}
	IOLockWakeup(fLock, &fCompletedSwapID, false);
	IOLockUnlock(fLock);

	op2_fb_perf_n++;
	op2_fb_perf_sum_us += us;
	if (us > op2_fb_perf_max_us) {
		op2_fb_perf_max_us = us;
	}
	if ((op2_fb_perf_n % 600) == 0) {
		IOLog("OP2 FB PERF: presents=%llu avg=%lluus max=%lluus deferred=%llu early=%llu swapwait waits=%llu timeouts=%llu dbl=%d\n",
		    op2_fb_perf_n, op2_fb_perf_sum_us / 600, op2_fb_perf_max_us,
		    op2_fb_perf_deferred, op2_fb_perf_early, op2_fb_swapwait_waits, op2_fb_swapwait_timeouts,
		    (int)fDoubleBuffer);
		op2_fb_perf_sum_us = 0;
		op2_fb_perf_max_us = 0;
	}
}

void
AppleCLCD::addClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	fClients->setObject(client);
	IOLockUnlock(fLock);
}

void
AppleCLCD::removeClient(IOMobileFramebufferUserClient *client)
{
	IOLockLock(fLock);
	unsigned int i = fClients->getNextIndexOfObject(client, 0);
	if (i != (unsigned int)-1) {
		fClients->removeObject(i);
	}
	IOLockUnlock(fLock);
}

static uint32_t
get32(const uint8_t *p, uint32_t off)
{
	uint32_t v;
	memcpy(&v, p + off, 4);
	return v;
}

/*
 * Strided non-zero sample of a surface's pixels (every 8th pixel, capped).
 * Tells "userland renders blanks" apart from "kernel copies the wrong
 * memory". Fully bounds-checked; safe for any userland-created surface.
 */
static uint32_t
op2_fb_sample_nz(OP2Surface *s, uint32_t cap)
{
	uint32_t nz = 0;
	if (s == NULL) {
		return 0;
	}
	uintptr_t psrc = s->kernelAddress();
	uint32_t pbpe = s->bytesPerElement ? s->bytesPerElement : 4;
	if (psrc == 0 || pbpe != 4 || s->memory == NULL ||
	    s->width == 0 || s->height == 0 ||
	    (uint64_t)s->bytesPerRow < (uint64_t)s->width * 4 ||
	    (uint64_t)s->offset + (uint64_t)s->height * s->bytesPerRow > s->memory->getLength()) {
		return 0;
	}
	for (uint32_t y = 0; y < s->height && nz <= cap; y += 8) {
		const uint32_t *row = (const uint32_t *)(psrc + s->offset +
		    (uint64_t)y * s->bytesPerRow);
		for (uint32_t x = 0; x < s->width; x += 8) {
			if ((row[x] & 0x00ffffff) != 0 && ++nz > cap) {
				break;
			}
		}
	}
	return nz;
}

/* Same band count, but on a raw buffer (the downsample destination). */
#define OP2_FB_BANDS 8
static void
op2_fb_band_nz_raw(uintptr_t base, uint32_t w, uint32_t h, uint32_t stride,
    uint32_t out[OP2_FB_BANDS])
{
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++)
		out[b] = 0;
	if (base == 0 || w == 0 || h == 0 || stride < w * 4)
		return;
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++) {
		uint32_t y0 = (uint32_t)((uint64_t)h * b / OP2_FB_BANDS);
		uint32_t y1 = (uint32_t)((uint64_t)h * (b + 1) / OP2_FB_BANDS);
		uint32_t nz = 0;
		for (uint32_t y = y0; y < y1; y += 4) {
			const uint32_t *row = (const uint32_t *)(base + (uint64_t)y * stride);
			for (uint32_t x = 0; x < w; x += 4) {
				if ((row[x] & 0x00ffffff) != 0)
					nz++;
			}
		}
		out[b] = nz;
	}
}

/*
 * Per-band non-zero sample: divides the surface into BANDS horizontal
 * bands and counts non-zero pixels in each (every 4th pixel per band,
 * every 4th row). Used to find where the rendered picture ends inside a
 * 1242x2208 surface -- e.g. a zero band at the bottom that CA never drew.
 */
#define OP2_FB_BANDS 8
static void
op2_fb_band_nz(OP2Surface *s, uint32_t out[OP2_FB_BANDS])
{
	uintptr_t psrc;
	uint32_t pbpe;

	for (uint32_t b = 0; b < OP2_FB_BANDS; b++)
		out[b] = 0;
	if (s == NULL)
		return;
	psrc = s->kernelAddress();
	pbpe = s->bytesPerElement ? s->bytesPerElement : 4;
	if (psrc == 0 || pbpe != 4 || s->memory == NULL ||
	    s->width == 0 || s->height == 0 ||
	    (uint64_t)s->bytesPerRow < (uint64_t)s->width * 4 ||
	    (uint64_t)s->offset + (uint64_t)s->height * s->bytesPerRow > s->memory->getLength())
		return;
	for (uint32_t b = 0; b < OP2_FB_BANDS; b++) {
		uint32_t y0 = (uint32_t)((uint64_t)s->height * b / OP2_FB_BANDS);
		uint32_t y1 = (uint32_t)((uint64_t)s->height * (b + 1) / OP2_FB_BANDS);
		uint32_t nz = 0;
		for (uint32_t y = y0; y < y1; y += 4) {
			const uint32_t *row = (const uint32_t *)(psrc + s->offset +
			    (uint64_t)y * s->bytesPerRow);
			for (uint32_t x = 0; x < s->width; x += 4) {
				if ((row[x] & 0x00ffffff) != 0)
					nz++;
			}
		}
		out[b] = nz;
	}
}

/*
 * Bottom-half non-zero sample (rows height/2..height, every 8th pixel).
 * Catches the "bottom half flashes black" frame: top half rendered, bottom
 * half still zeros because the GPU had not finished when we scanned out.
 * Same bounds discipline as op2_fb_sample_nz.
 */
static uint32_t
op2_fb_sample_nz_bottom(OP2Surface *s, uint32_t cap)
{
	uint32_t nz = 0;
	if (s == NULL) {
		return 0;
	}
	uintptr_t psrc = s->kernelAddress();
	uint32_t pbpe = s->bytesPerElement ? s->bytesPerElement : 4;
	if (psrc == 0 || pbpe != 4 || s->memory == NULL ||
	    s->width == 0 || s->height == 0 ||
	    (uint64_t)s->bytesPerRow < (uint64_t)s->width * 4 ||
	    (uint64_t)s->offset + (uint64_t)s->height * s->bytesPerRow > s->memory->getLength()) {
		return 0;
	}
	for (uint32_t y = s->height / 2; y < s->height && nz <= cap; y += 8) {
		const uint32_t *row = (const uint32_t *)(psrc + s->offset +
		    (uint64_t)y * s->bytesPerRow);
		for (uint32_t x = 0; x < s->width; x += 8) {
			if ((row[x] & 0x00ffffff) != 0 && ++nz > cap) {
				break;
			}
		}
	}
	return nz;
}

static uint64_t op2_fb_swap_count;
static uint64_t op2_fb_present_no_target;
static uint64_t op2_fb_direct_cur;   /* pipe SRC0 set by direct scanout, 0 = copy mode */

/*
 * Swap records the latest frame submitted by userland (IOMobileFramebufferSwapEnd).
 */
void
AppleCLCD::swap(const uint8_t *rec)
{
	op2_fb_swap_count++;
	if (op2_fb_swap_count <= 8 || (op2_fb_swap_count % 100) == 0) {
		IOLog("OP2 FB: swap %llu (id40=%u, s44=%u, maskC8=0x%x)\n",
		    op2_fb_swap_count, get32(rec, 0x40),
		    get32(rec, 0x44), get32(rec, 0xc8));
	}
	if (op2_fb_swap_count <= 10 || (op2_fb_swap_count % 30) == 0) {
		setProperty("OP2SwapCount", op2_fb_swap_count, 64);
	}

    IOLockLock(fLock);
    if (fDirty) ++fMerged;
    memcpy(fPending, rec, OP2_FB_SWAP_REC_SIZE);
    fDirty = true;
    fLastSwapEndID = get32(rec, 0x40);
    if (fPowerOff) {
        fDirty = false;
        if ((int32_t)(fLastSwapEndID - fCompletedSwapID) > 0)
            fCompletedSwapID = fLastSwapEndID;
        IOLockWakeup(fLock, &fCompletedSwapID, false);
        IOLockUnlock(fLock);
        return;
    }
    uint64_t submitted = mach_absolute_time();
    bool first = fLab && !fPowerOff && fActionAt && !fFirstSwap && submitted >= fActionAt;
    unsigned seq = fAction;
    uint64_t start = fActionAt;
    uint32_t id = fLastSwapEndID;
    if (first) {
        fFirstSwap = true;
        fActionSwap = id;
    }
    if (fLab && fActionAt && !fGestureLastInput)
        fLastSubmission = submitted;
	if (fGestureLastInput) {
        uint64_t now = mach_absolute_time();
        if (fLastSubmission && now - fLastSubmission > fMaxGap)
            fMaxGap = now - fLastSubmission;
        fLastSubmission = now;
        ++fGestureSwaps;
        if (fVolumeWindowStart && !fVolumeFrame) {
            fVolumeFrame = true;
            IOLog("Sumire volume first swap start=%llu age_ms=%llu\n", fVolumeWindowStart,
                (now - fVolumeWindowStart) / 19200);
        }
    }
	IOLockUnlock(fLock);
    if (first)
        IOLog("Sumire submit id=%u swap=%u tick=%llu dt_us=%llu\n", seq, id, submitted, (submitted - start) * 10 / 192);
    if (fPresentNow != NULL && fFlushTicks <= 1) {
        fPresentNow->setTimeoutUS(1);
        /* In v39 SwapWait almost never slept. C is a bounded diagnostic
         * wait for the workloop's copy, not for a GPU command or for DSI.
         * D restores the normal asynchronous return. Never wait in gate. */
        if (fLab && id && fDoubleBuffer && __atomic_load_n(&sumire_barrier, __ATOMIC_RELAXED) &&
            !fWorkLoop->inGate()) {
            uint64_t deadline = 0;
            clock_interval_to_deadline(18, kMillisecondScale, &deadline);
            IOLockLock(fLock);
            if (!fPowerOff && (int32_t)(id - fCompletedSwapID) > 0) {
                __atomic_add_fetch(&sumire_done_wait, 1, __ATOMIC_RELAXED);
                while (!fPowerOff && (int32_t)(id - fCompletedSwapID) > 0) {
                    if (IOLockSleepDeadline(fLock, &fCompletedSwapID, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
                        __atomic_add_fetch(&sumire_late_wait, 1, __ATOMIC_RELAXED);
                        break;
                    }
                }
            }
            IOLockUnlock(fLock);
        }
    }
}

/*
 * Present active swap layers to the physical panel memory.
 *
 * In iOS 12 (iPhone 6 Plus, n56ap, 16H81), the swap record structure passed to
 * IOMobileFramebufferSwapEnd (selector 5, size 0x278) layout is:
 *   rec + 0x40: swap ID
 *   rec + 0x44: layer 0 surface ID (fallback 0x54)
 *   rec + 0x48: layer 1 surface ID (fallback 0x58)
 *   rec + 0x4c: layer 2 surface ID (fallback 0x5c)
 *   rec + 0x50: layer 0 source rect (int sx, sy, w, h)
 *   rec + 0xc8: layer enable bitmask (fallback 0x104)
 */
/*
 * VIG0 hardware downscale (MDP5 phase-step scaler): fetch a full 1242x2208
 * Retina surface and scale it to the 1080x1920 panel in the display pipe.
 * Zero CPU copy. Returns true when the pipe was programmed (caller skips the
 * CPU copy/flip); false selects the legacy CPU path (and switches the scaler
 * back off if a previous frame had turned it on).
 * Preconditions are verified at runtime every frame: boot-arg on, VIG pipe,
 * physically contiguous surface covering the whole frame, pipe OUT_SIZE
 * already the panel size. Register map: MDP5 VIG pipe +0x00 SRC_SIZE,
 * +0x04 SRC_IMG_SIZE, +0x0C OUT_SIZE, +0x14 SRC0, +0x24 STRIDE, +0x204
 * SCALE_CONFIG (X_EN|Y_EN + bilinear all components), +0x210/0x214
 * PHASE_STEP = 2^21 * src/dst per axis (Linux mdp5 calc_phase_step).
 */
/*
 * High-Quality Bilinear Subpixel Downsampler (1242x2208 -> 1080x1920):
 * 1080 = 54 blocks of 20 pixels; 1242 = 54 blocks of 23 pixels.
 * Uses exact fixed-point subpixel weights (w0 + w1 = 256) across color channels.
 * Bilinear area filtering eliminates aliasing, shimmering, and jagged edges.
 */
static inline __unused uint32_t   /* kept for reference; the per-frame CPU path must not blend */
op2_blend_pixel(uint32_t p0, uint32_t p1, uint32_t w0, uint32_t w1)
{
	uint32_t rb0 = p0 & 0x00FF00FFu;
	uint32_t ag0 = (p0 >> 8) & 0x00FF00FFu;
	uint32_t rb1 = p1 & 0x00FF00FFu;
	uint32_t ag1 = (p1 >> 8) & 0x00FF00FFu;
	uint32_t rb = ((rb0 * w0 + rb1 * w1) >> 8) & 0x00FF00FFu;
	uint32_t ag = (((ag0 * w0 + ag1 * w1) >> 8) & 0x00FF00FFu) << 8;
	return rb | ag;
}

static bool
op2_fb_try_hwscale(AppleCLCD *fb, OP2Surface *s, uint64_t direct_phys, uint64_t segLen)
{
	static int32_t sHwScale = -1;   /* -1 = boot-arg not yet parsed */
	if (sHwScale < 0) {
		uint32_t hw = 0;   /* Default 0: hardware scaler requires source inside LK carveout */
		PE_parse_boot_argn("op2fb_hwscale", &hw, sizeof(hw));
		sHwScale = (hw != 0) ? 1 : 0;
	}
	if (sHwScale <= 0) {
		return false;
	}
	bool want = (sHwScale != 0 && fb->fPipeHasScaler && s != NULL &&
	    s->width == 1242 && s->height == 2208 && fb->fActivePipe != NULL);
	uint32_t outSize = 0;
	if (want) {
		outSize = fb->fActivePipe[0x0C / 4];
		if (outSize != (uint32_t)(((uint64_t)fb->fHeight << 16) | fb->fWidth))
			want = false;
	}
	uint64_t frameLen = 0;
	if (want) {
		if (s->bytesPerRow < (uint64_t)s->width * 4)
			want = false;
		else {
			frameLen = (uint64_t)s->bytesPerRow * s->height;
			if (direct_phys == 0 || s->offset + frameLen > segLen)
				want = false;
			/*
			 * Qualcomm MSM8994 MDP5 hardware pipe DMA can ONLY access memory within
			 * the Little Kernel continuous splash carveout window (0x03400000 to 0x05600000).
			 * Fetching from general DRAM causes MDP5 AXI bus faults / underflows,
			 * wedging DSI command transfers and leaving the physical panel frozen.
			 */
			if (direct_phys < OP2_CARVEOUT_BASE || (direct_phys + s->offset + frameLen) > (OP2_CARVEOUT_BASE + OP2_CARVEOUT_SIZE))
				want = false;
		}
	}
	if (!want) {
		if (op2_fb_hwscale_active) {
			fb->fActivePipe[0x204 / 4] = 0;
			op2_fb_hwscale_active = false;
		}
		return false;
	}
	/* GPU source synchronized before the first pixel sample. */
	/*
	 * Isolation mode (op2fb_hwscale=2): 1:1 direct fetch of the surface's
	 * top-left 1080x1920 with the scaler OFF. If the panel refreshes with a
	 * cropped image, the pipe reads GPU memory fine and the scaler block is
	 * at fault; if it stays stale, the pipe cannot read this memory at all.
	 */
	{
		static int32_t sHwScaleMode = 0;    /* 1 = downscale, 2 = 1:1 fetch test */
		if (sHwScaleMode == 0) {
			uint32_t m = 1;
			PE_parse_boot_argn("op2fb_hwscale", &m, sizeof(m));
			sHwScaleMode = (m == 2) ? 2 : 1;
		}
		if (sHwScaleMode == 2) {
			fb->fActivePipe[0x204 / 4] = 0;   /* scaler off */
			fb->fActivePipe[0x00 / 4] = (uint32_t)(((uint64_t)fb->fHeight << 16) | fb->fWidth);
			fb->fActivePipe[0x04 / 4] = (uint32_t)(((uint64_t)fb->fHeight << 16) | fb->fWidth);
			fb->fActivePipe[0x14 / 4] = (uint32_t)(direct_phys + s->offset);
			fb->fActivePipe[0x24 / 4] = (uint32_t)s->bytesPerRow;
			op2_fb_hwscale_active = false;
			op2_fb_direct_cur = direct_phys + s->offset;
			static uint32_t sFetchLogged = 0;
			if (++sFetchLogged <= 5 || (sFetchLogged % 60) == 0) {
				IOLog("OP2 FB: VIG0 1:1 direct fetch surf %u at 0x%llx (%ux%u stride %u, switch #%u)\n",
				    s->id, direct_phys + s->offset, s->width, s->height, s->bytesPerRow, sFetchLogged);
			}
			return true;
		}
	}
	fb->fActivePipe[0x00 / 4] = (uint32_t)(((uint64_t)s->height << 16) | s->width);
	fb->fActivePipe[0x04 / 4] = (uint32_t)(((uint64_t)s->height << 16) | s->width);
	fb->fActivePipe[0x14 / 4] = (uint32_t)(direct_phys + s->offset);
	fb->fActivePipe[0x24 / 4] = (uint32_t)s->bytesPerRow;
	{
		uint32_t step = (uint32_t)(((uint64_t)(1u << 21) * 1242) / 1080);
		fb->fActivePipe[0x210 / 4] = step;
		fb->fActivePipe[0x214 / 4] = step;
		/*
		 * NOTE (evening): programming the C12 steps (0x218/0x21C) and the
		 * init phases (0x220-0x22C) wedged the pipe on MSM8994 (no frames,
		 * userland parked). The C03 steps alone drive the panel correctly,
		 * verified live. Leave the rest at reset/LK values.
		 */
	}
	fb->fActivePipe[0x204 / 4] = 0x00055153u;   /* X_EN|Y_EN, bilinear all components */
	op2_fb_hwscale_active = true;
	op2_fb_hwscale_count++;
	op2_fb_direct_cur = direct_phys + s->offset;
	static uint32_t sHwScaleLogged = 0;
	if (++sHwScaleLogged <= 5 || (sHwScaleLogged % 60) == 0) {
		IOLog("OP2 FB: VIG0 hardware downscale surf %u at 0x%llx (%ux%u stride %u, switch #%u)\n",
		    s->id, direct_phys + s->offset, s->width, s->height, s->bytesPerRow, sHwScaleLogged);
	}
	return true;
}

void
AppleCLCD::setReadbackSurface(OP2Surface *surface, uint64_t phys)
{
	if (surface != NULL)
		surface->retain();
	IOLockLock(fLock);
	OP2Surface *previous = fReadbackSurface;
	fReadbackSurface = surface;
	fReadbackSurfacePhys = phys;
	IOLockUnlock(fLock);
	if (previous != NULL)
		previous->release();
}
void
AppleCLCD::present(const uint8_t *rec)
{
	uint64_t pc = ++op2_fb_present_count;
	memcpy(op2_fb_last_rec, rec, sizeof(op2_fb_last_rec));
	op2_fb_last_pc = pc;
	if (!fConsolePaused) {
		int quiet = 0;
		fConsolePaused = true;
		if (PE_parse_boot_argn("op2fb_noconsole", &quiet, sizeof(quiet)) && quiet != 0) {
			PE_Video video;
			PE_current_console(&video);
			PE_initialize_console(&video, kPEDisableScreen);
		}
	}

	uint32_t mask = get32(rec, 0xc8);
	if (mask == 0) {
		mask = get32(rec, 0x104);
	}

	uint32_t target_id = 0;
	/* Check layers 0..2 for active surface */
	for (uint32_t l = 0; l < 3; l++) {
		if (mask & (1u << l)) {
			uint32_t id = get32(rec, 0x44 + 4 * l);
			if (id == 0) {
				id = get32(rec, 0x54 + 4 * l);
			}
			if (id >= 2 && id < OP2_SURFACE_MAX_ID) {
				target_id = id;
				break;
			}
		}
	}

	static uint32_t sLastPresentedID = 0;

	/* Fallback: if swap record had no surface ID specified, maintain previous active surface */
	if (target_id == 0 && !op2_gpu_renders() && sLastPresentedID != 0) {
		target_id = sLastPresentedID;
	}

	if (target_id == 0 && fClientUI) {
		/*
		 * GPU-less or early swap policy: if swap record had no target
		 * surface, scan for an active client surface with non-zero pixels.
		 */
		OP2Surface *best = NULL;
		uint32_t best_nz = 100;
		uint32_t highest_fullscreen_id = 0;
		for (uint32_t sid = 2; sid < 256; sid++) {
			OP2Surface *cand = op2_surface_copy(sid);
			if (cand == NULL) {
				continue;
			}
			if (cand->width >= 1000 && cand->height >= 1000) {
				highest_fullscreen_id = cand->id;
				uint32_t nz = op2_fb_sample_nz(cand, 5000);
				if (nz > best_nz) {
					best_nz = nz;
					if (best != NULL) {
						best->release();
					}
					best = cand;
					cand = NULL;
				}
			}
			if (cand != NULL) {
				cand->release();
			}
		}
		if (best != NULL) {
			target_id = best->id;
			best->release();
		} else if (highest_fullscreen_id != 0) {
			target_id = highest_fullscreen_id;
		}
	}

	if (target_id == 0) {
		/* No layer resolved: mask parsing may be wrong for this userland. */
		if (++op2_fb_present_no_target <= 4 || (op2_fb_present_no_target % 60) == 0) {
			IOLog("OP2 FB: present #%llu no target (mask 0x%x id44=%u id48=%u id4c=%u)\n",
			    pc, mask, get32(rec, 0x44), get32(rec, 0x48), get32(rec, 0x4c));
		}
		return;
	}

	OP2Surface *s = (target_id == (fSurface ? fSurface->id : 1)) ? fSurface : op2_surface_copy(target_id);
	if (s == NULL) {
		return;
	}

	if (target_id != sLastPresentedID) {
		/* The render server double-buffers, so this flips every frame:
		 * log only the first few (IOLog per frame cost real CPU). */
		static uint32_t sSwitchLogged = 0;
		sLastPresentedID = target_id;
		if (++sSwitchLogged <= 6) {
			IOLog("OP2 FB: *** DISPLAY SWITCHED TO SURFACE %u (%ux%u) ***\n",
			    target_id, s->width, s->height);
		}
	}

	if (!fUserlandTookOver && target_id >= 2) {
		fUserlandTookOver = true;
		IOLog("OP2 FB: *** DISPLAY HAND-OFF TO USERLAND (surface %u, %ux%u) ***\n",
		    target_id, s->width, s->height);
	}

    /* GPU writes are not coherent with cached CPU mappings. Validate before
     * the first sample. Never search unrelated client buffers on the GPU. */
    bool gpuFrame = op2_gpu_renders();
    if (gpuFrame && s != fSurface) {
        uintptr_t base = s->kernelAddress();
        uint64_t row = s->bytesPerRow, len = row * s->height;
        if (!s->memory || !base || !s->width || !s->height ||
            (s->bytesPerElement && s->bytesPerElement != 4) ||
            row < (uint64_t)s->width * 4 || s->offset >= s->memory->getLength() ||
            len > s->memory->getLength() - s->offset) {
            s->release();
            return;
        }
        op2_civac((vm_offset_t)(base + s->offset), (vm_size_t)len);
    }
    uint32_t shown_id = target_id;
	if (fClientUI && s != fSurface && (op2_fb_sample_nz(s, 5000) == 0 || (s->height >= fHeight && op2_fb_sample_nz_bottom(s, 64) == 0))) {
		/*
		 * GPU-less policy (boot-arg op2fb_client_ui=1): the render
		 * server cannot composite without a GPU, so its target stays
		 * blank or half-black (status bar only). Clients still rasterize
		 * into their own full-screen surfaces on CPU; show the fullest
		 * one instead of a black or half-black frame.
		 */
		OP2Surface *best = NULL;
		uint32_t best_nz = 100; /* minimum content threshold */
		for (uint32_t sid = 2; sid < 256; sid++) {
			if (sid == target_id) {
				continue;
			}
			OP2Surface *cand = op2_surface_copy(sid);
			if (cand == NULL) {
				continue;
			}
			if (cand->width >= 1000 && cand->height >= 1000) {
				uint32_t nz = op2_fb_sample_nz(cand, 5000);
				if (nz > best_nz) {
					best_nz = nz;
					if (best != NULL) {
						best->release();
					}
					best = cand;
					cand = NULL;
				}
			}
			if (cand != NULL) {
				cand->release();
			}
		}
		if (best != NULL) {
			s->release(); /* s is a copy here, never fSurface */
			s = best;
			shown_id = best->id;
		}
	}
	static uint32_t sLastShown = 0;
	if (shown_id != sLastShown) {
		static uint32_t sShownLogged = 0;
		sLastShown = shown_id;
		op2_fb_last_shown = shown_id;
		setProperty("OP2LastShown", (uint64_t)shown_id, 32);
		if (++sShownLogged <= 6 || shown_id != target_id) {
			IOLog("OP2 FB: now showing surface %u (swap target %u)\n",
			    shown_id, target_id);
		}
	}

	uint32_t shown_nz = op2_fb_sample_nz(s, 5000);
	op2_fb_last_nz = shown_nz;

	{
		static uint32_t sBandLogged = 0;
		if (++sBandLogged <= 3 || (sBandLogged % 600) == 0) {
			uint32_t bands[OP2_FB_BANDS];
			op2_fb_band_nz(s, bands);
			IOLog("OP2 FB: bands surf %u %ux%u #%llu: %u/%u/%u/%u/%u/%u/%u/%u\n",
			    shown_id, s->width, s->height, pc,
			    bands[0], bands[1], bands[2], bands[3],
			    bands[4], bands[5], bands[6], bands[7]);
		}
	}

	if (pc <= 10 || (pc % 30) == 0) {
		setProperty("OP2PresentCount", pc, 64);
		setProperty("OP2LastShown", (uint64_t)shown_id, 32);
		setProperty("OP2LastNZ", (uint64_t)shown_nz, 32);
		setProperty("OP2UserlandTookOver", fUserlandTookOver);
		setProperty("OP2HwScaleActive", op2_fb_hwscale_active);
		setProperty("OP2HwScaleCount", op2_fb_hwscale_count, 64);
	}

    /* A dark bottom half can be legitimate. B holds one abrupt change
     * for up to two refresh periods in the back buffer. The next swap
     * replaces it, or the timer flips the original pixels unchanged. */
    bool fullGPU = gpuFrame && s != fSurface && s->width == 1242 && s->height == 2208;
    bool thin = fullGPU && (!shown_nz || !op2_fb_sample_nz_bottom(s, 64));
    bool hold = fLab && thin && fGoodBottom && fDoubleBuffer && fActivePipe &&
        fPresentNow && __atomic_load_n(&sumire_filter, __ATOMIC_RELAXED);
    if (thin && (++fThin <= 10 || fThin % 60 == 0))
        IOLog("Sumire thin tick=%llu swap=%u target=%u nz=%u hold=%u n=%u\n",
            mach_absolute_time(), get32(rec, 0x40), target_id, shown_nz, unsigned(hold), fThin);

	if (pc <= 4 || (pc % 60) == 0) {
		/* Rate-limited to protect the 256 KB ramoops window. */
		IOLog("OP2 FB: present #%llu surf %u (%ux%u bpr %u) mask 0x%x shown %u nz~%u\n",
		    pc, target_id, s->width, s->height, s->bytesPerRow, mask, shown_id, shown_nz);
	}

	static bool sHasNonZeroUI = false;
	if (shown_nz > 0 || (fullGPU && sHasNonZeroUI && fDoubleBuffer)) {
        sHasNonZeroUI = true;
	} else {
		/*
		 * Incoming frame has no visible RGB pixels.
		 * If we haven't seen a non-zero frame yet, preserve the Apple boot splash!
		 * If we've already seen a non-zero frame, preserve the active UI!
		 * Under NO circumstances should an all-zero buffer be scanned out or copied to the panel.
		 */
		static uint32_t sPreserveLog = 0;
		if (++sPreserveLog <= 5 || (sPreserveLog % 60) == 0) {
			IOLog("OP2 FB: preserving display (surface %u has no RGB pixels, non_zero=%d)\n",
			    shown_id, (int)sHasNonZeroUI);
		}
		if (s != fSurface) {
			s->release();
		}
		return;
	}

	uint64_t direct_phys = 0;
	IOPhysicalLength segLen = 0;
	if (s->memory != NULL) {
		direct_phys = (uint64_t)s->memory->getPhysicalSegment(0, &segLen);
	}
	op2_fb_last_direct_phys = direct_phys;

	bool directOK = !fDoubleBuffer && direct_phys >= OP2_CARVEOUT_BASE &&
	    (direct_phys + s->offset + (uint64_t)s->bytesPerRow * s->height) <= (OP2_CARVEOUT_BASE + OP2_CARVEOUT_SIZE) &&
	    segLen >= (uint64_t)s->bytesPerRow * s->height &&
	    s->width == fWidth && s->height == fHeight && fActivePipe != NULL;
	if (fEarlyCopy) {
		/* Early copy is only safe into the back buffer: full frames with
		 * double buffering, never direct scanout (the panel would read the
		 * client's buffer) or partial updates (they write the front buffer).
		 * The hardware scaler is skipped here; such frames take the CPU copy. */
		bool ff = (s->width == 1242 && s->height == 2208) ||
		    (s->width >= fWidth && s->height >= fHeight);
		if (directOK || !fDoubleBuffer || !ff) {
			fEarlyRejected = true;
			if (s != fSurface) {
				s->release();
			}
			return;
		}
	}

	if (directOK) {
		/*
		 * Phase 8 ZERO-COPY HARDWARE DIRECT SCANOUT:
		 * Surface is physically contiguous in hardware DMA memory.
		 * Point MDP5 hardware pipe directly to the surface's physical address.
		 */
		if (direct_phys != op2_fb_direct_cur) {
			op2_fb_direct_cur = direct_phys;
			fActivePipe[0x14 / 4] = (uint32_t)direct_phys;
			fActivePipe[0x24 / 4] = s->bytesPerRow;
			fActivePipe[0x00 / 4] = (s->height << 16) | s->width;
			fActivePipe[0x04 / 4] = (s->height << 16) | s->width;
			fActivePipe[0x30 / 4] = 0x000236ffu;
			fActivePipe[0x34 / 4] = 0x03020001u;
			static uint32_t sDirectScanoutLogged = 0;
			if (++sDirectScanoutLogged <= 5 || (sDirectScanoutLogged % 60) == 0) {
				IOLog("OP2 FB: direct hardware scanout surf %u at 0x%llx (%ux%u stride %u, switch #%u)\n",
				    shown_id, direct_phys, s->width, s->height, s->bytesPerRow, sDirectScanoutLogged);
			}
		}
	} else if (!fDoubleBuffer && !fEarlyCopy && op2_fb_try_hwscale(this, s, direct_phys, segLen)) {
		/* VIG0 scales the surface straight to the panel: no CPU copy,
		 * no back-buffer flip. Shared tail below releases, barriers, kicks. */
	} else {
		/*
		 * Copy / downsample path. Full-screen frames go to the back
		 * buffer (the one the panel is not reading) and are flipped in
		 * after the copy; partial frames update the front buffer as before.
		 */
		bool fullFrame = (s->width == 1242 && s->height == 2208) ||
		    (s->width >= fWidth && s->height >= fHeight);
		uint32_t dstIdx = fDoubleBuffer ? (fFrontBuf ^ 1) : fFrontBuf;
		uintptr_t dstPixels = fBufPixels[dstIdx] != 0 ? fBufPixels[dstIdx] : fPixels;
		uint64_t dstPhys = fBufPhys[dstIdx] != 0 ? fBufPhys[dstIdx] : fPhys;

		if (!dstPixels || !s->kernelAddress() || !s->memory || !s->width || !s->height ||
            (s->bytesPerElement && s->bytesPerElement != 4) ||
            (uint64_t)s->bytesPerRow < (uint64_t)s->width * 4 ||
            (uint64_t)s->offset + (uint64_t)(s->height - 1) * s->bytesPerRow +
                (uint64_t)s->width * 4 > s->memory->getLength()) {
            if (s != fSurface) s->release();
            return;
        }
        if (fLab && fDoubleBuffer && dstIdx<2) {
            s44.staged=0;
            if (fWidth==1080 && fHeight==1920)
                sumire_check_old(dstIdx,dstPixels,fRowBytes);
            else sumire_screen[dstIdx].swap=0;
        }
        // A partial update must preserve the rest of the currently displayed frame.
        if (fDoubleBuffer && !fullFrame)
            memcpy((void *)dstPixels, (const void *)fPixels, (size_t)fRowBytes * fHeight);
        uintptr_t src = s->kernelAddress();
        uint32_t bpe = s->bytesPerElement ? s->bytesPerElement : 4;

		if (src != 0 && bpe == 4 && dstPixels != 0) {
			if (s->width == 1242 && s->height == 2208) {
				static uint32_t sy_map[1920];
				static bool maps_ready = false;
				if (!maps_ready) {
					for (int32_t y = 0; y < 1920; y++) {
						sy_map[y] = (uint32_t)(((uint64_t)y * 2208 + 1104) / 1920);
					}
					maps_ready = true;
				}
				uint64_t last_retina = (uint64_t)s->offset + (uint64_t)2207 * s->bytesPerRow + (uint64_t)1242 * 4;
                if (s->memory != NULL && last_retina <= s->memory->getLength()) {
                    bool sample = fLab && fullGPU && fHeight == 1920 && fWidth == 1080;
                    if (sample)
                        sumire_grid(src + s->offset, s->bytesPerRow, sy_map, get32(rec, 0x40), target_id, false);
                    uint32_t copy_id=get32(rec,0x40);
                    unsigned format=sample ? s44_copy_begin(this,dstIdx,copy_id) : 0;
                    uint64_t t0 = mach_absolute_time();
                    if (format) {
                        unsigned stride=s44_layout(format).stride;
                        uintptr_t base=s44.aux+s44_offset(dstIdx);
                        for (unsigned y=0;y<S44_H;++y) {
                            const uint32_t *line=(const uint32_t *)(src+s->offset+(uint64_t)sy_map[y]*s->bytesPerRow);
                            s44_convert(format,line,(uint32_t *)(dstPixels+(uint64_t)y*fRowBytes),
                                (uint32_t *)(base+(uint64_t)y*stride),y);
                        }
                        s44_copy_done(format,dstIdx,copy_id,dstPixels,t0);
                    } else for (int32_t y = 0; y < (int32_t)fHeight; y++) {
						uint32_t sy_coord = sy_map[y];
						const uint32_t *src_row = (const uint32_t *)(src + s->offset + (uint64_t)sy_coord * s->bytesPerRow);
						uint32_t *dst_row = (uint32_t *)(dstPixels + (uint64_t)y * fRowBytes);

						/*
						 * High-Speed 20-pixel Block Downsampler (1242 -> 1080):
						 * 1080 = 54 blocks of 20 pixels; 1242 = 54 blocks of 23 pixels.
						 * Block pattern: 7 contiguous pixels, skip 1, 7 contiguous pixels, skip 1, 6 contiguous pixels, skip 2.
						 * Aligned 64-bit pair loads/stores with zero lookup table overhead.
						 * (2026-11-16: restored. A per-pixel bilinear blend replaced it on 2026-11-15 and took ~335 ms a
						 * frame instead of ~6 ms -- the "everything is slow" of that week. Better quality belongs in
						 * the MDP scaler (op2fb_hwscale), not in a CPU loop.)
						 */
						for (int32_t b = 0; b < 54; b++) {
							const uint32_t *sp = src_row + b * 23;
							uint32_t *dp = dst_row + b * 20;

							const uint64_t *sp64 = (const uint64_t *)(uintptr_t)sp;
							uint64_t *dp64 = (uint64_t *)(uintptr_t)dp;

							/* Pixels 0..5 (3x 64-bit) + pixel 6 */
							dp64[0] = sp64[0];
							dp64[1] = sp64[1];
							dp64[2] = sp64[2];
							dp[6]   = sp[6];

							/* Pixel 7 (skip sp[7]) */
							dp[7]   = sp[8];

							/* Pixels 8..13 (3x 64-bit) from sp[9..14] */
							const uint64_t *sp_mid64 = (const uint64_t *)(uintptr_t)(sp + 9);
							uint64_t *dp_mid64 = (uint64_t *)(uintptr_t)(dp + 8);
							dp_mid64[0] = sp_mid64[0];
							dp_mid64[1] = sp_mid64[1];
							dp_mid64[2] = sp_mid64[2];

							/* Pixels 14..19 (3x 64-bit) from sp[16..21] (skip sp[15]) */
							const uint64_t *sp_end64 = (const uint64_t *)(uintptr_t)(sp + 16);
							uint64_t *dp_end64 = (uint64_t *)(uintptr_t)(dp + 14);
							dp_end64[0] = sp_end64[0];
							dp_end64[1] = sp_end64[1];
							dp_end64[2] = sp_end64[2];
							/* sp[22] is skipped */
						}
					}
					{
                        if (sample) {
                            sumire_copy_time += mach_absolute_time() - t0;
                            sumire_grid(src + s->offset, s->bytesPerRow, sy_map, get32(rec, 0x40), target_id, true);
                            sumire_tiles_sample(src + s->offset, s->bytesPerRow, sy_map, get32(rec, 0x40), target_id);
                            if (fDoubleBuffer) {
                                __asm__ volatile("dsb sy" ::: "memory");
                                sumire_check_copy(dstIdx,dstPixels,fRowBytes,src+s->offset,s->bytesPerRow,sy_map,get32(rec,0x40));
                                if (s46.mode) s46_label(this,dstIdx,dstPixels,get32(rec,0x40));
                            }
                        }
						static uint32_t sDstBandLogged = 0;
						if (++sDstBandLogged <= 3 || (sDstBandLogged % 600) == 0) {
							uint32_t db[OP2_FB_BANDS];
							op2_fb_band_nz_raw(dstPixels, fWidth, fHeight,
							    fRowBytes, db);
							IOLog("OP2 FB: dst bands %ux%u: %u/%u/%u/%u/%u/%u/%u/%u\n",
							    fWidth, fHeight,
							    db[0], db[1], db[2], db[3],
							    db[4], db[5], db[6], db[7]);
						}
					}
					uint64_t dt = mach_absolute_time() - t0;
					uint32_t us = (uint32_t)((dt * 10) / 192);
					static uint32_t sDownsampleLogged = 0;
					if (++sDownsampleLogged <= 5 || (sDownsampleLogged % 60) == 0) {
						IOLog("OP2 FB: downsample 1242x2208->1080x1920 took %u us (frame #%u)\n", us, sDownsampleLogged);
					}
				}
			} else {
				int32_t w = (int32_t)s->width;
				int32_t h = (int32_t)s->height;
				if (w > (int32_t)fWidth) w = (int32_t)fWidth;
				if (h > (int32_t)fHeight) h = (int32_t)fHeight;
				uint64_t last = (uint64_t)s->offset + (uint64_t)(h - 1) * s->bytesPerRow + (uint64_t)w * 4;
				if (w > 0 && h > 0 && s->memory != NULL && last <= s->memory->getLength()) {
					uint32_t line_bytes = (uint32_t)w * 4;
					for (int32_t y = 0; y < h; y++) {
						const void *src_line = (const void *)(src + s->offset + (uint64_t)y * s->bytesPerRow);
						void *dst_line = (void *)(dstPixels + (uint64_t)y * fRowBytes);
						memcpy(dst_line, src_line, line_bytes);
					}
				}
			}
		}

		/* Flip: make the freshly written buffer the scanout source. The
		 * FLUSH in op2_fb_kick_panel latches SRC0 before START. In early-copy
		 * mode the flip and kick wait for flipAndKick(). */
		__asm__ volatile("dsb sy" ::: "memory");
        if (fFlipPending && fShortHold) {
            ++fReplaced;
            if (fReplaced <= 8 || (fReplaced % 60) == 0)
                IOLog("Sumire replace old=%u new=%u thin=%u tick=%llu\n",
                    fFlipSwap, get32(rec, 0x40), unsigned(thin), mach_absolute_time());
        }
        fFlipPending = fShortHold = false;
        fGoodBottom = fullGPU && !thin;
        if (hold) {
            ++fHeld;
            fShortHold = true;
            fEarlyCopy = true;
            fHoldUntil = mach_absolute_time() + 32 * 19200ULL;
            fPresentNow->setTimeoutUS(32000);
        } else if (fLab && fDoubleBuffer && fullGPU && fullFrame && fActivePipe &&
                   s45_arm(this,mach_absolute_time(),get32(rec,0x40))) {
            fEarlyCopy=true;
        }
        if (fEarlyCopy) {
            fFlipSwap = get32(rec, 0x40);
            fFlipPending = true;
			fFlipIdx = dstIdx;
			fFlipPixels = dstPixels;
			fFlipPhys = dstPhys;
		} else if (fActivePipe != NULL) {
			fActivePipe[0x00 / 4] = (fHeight << 16) | fWidth;
			fActivePipe[0x04 / 4] = (fHeight << 16) | fWidth;
			fActivePipe[0x08 / 4] = 0;
			fActivePipe[0x0c / 4] = (fHeight << 16) | fWidth;
			fActivePipe[0x10 / 4] = 0;
			fActivePipe[0x14 / 4] = (uint32_t)dstPhys;
			fActivePipe[0x24 / 4] = fRowBytes;
			fActivePipe[0x30 / 4] = 0x000236ffu;
			fActivePipe[0x34 / 4] = 0x03020001u;
			if (fPipeHasScaler) {
				fActivePipe[0x204 / 4] = 0;
			}
		}
		if (!fEarlyCopy) {
			op2_fb_direct_cur = 0;
			fFrontBuf = dstIdx;
			fPixels = dstPixels;
		}
	}

	if (!op2_gpu_renders() && (pc % 240) == 0)
		op2_fb_thumb(s, pc);

	/* Memory barrier to ensure all write-combined stores drain to DRAM */
	__asm__ volatile("dsb sy" ::: "memory");

	/* Kick command-mode panel to send newly swapped frame to display GRAM */
	if (!fEarlyCopy) {
    if (fLab) {
        uint64_t tick=mach_absolute_time();
        s44_real(this,get32(rec,0x40),tick);
        s44_observe(this,tick,false);
        sumire_tx_observe(fDsi0,tick,get32(rec,0x40),true);
    }
		op2_fb_kick_panel(fMdpCtl, fPipeFlushBit);
    if (fLab) {
        s45_sent(get32(rec,0x40),op2_fb_last_kick,mach_absolute_time());
        sumire_tx_observe(fDsi0,op2_fb_last_kick,get32(rec,0x40),false);
    }
        setReadbackSurface(directOK ? s : NULL, directOK ? direct_phys : 0);
        noteKick(get32(rec, 0x40));
	}
	if (s != fSurface) {
		s->release();
	}
}

/* Workloop context. Finish an early-copied frame: point the pipe at the
 * back buffer, flip, kick. Caller guarantees the kick spacing has elapsed. */
void
AppleCLCD::flipAndKick(void)
{
	if (!fFlipPending) {
		return;
	}
	fFlipPending = fShortHold = false;
	__asm__ volatile("dsb sy" ::: "memory");
	if (fActivePipe != NULL) {
		fActivePipe[0x00 / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x04 / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x08 / 4] = 0;
		fActivePipe[0x0c / 4] = (fHeight << 16) | fWidth;
		fActivePipe[0x10 / 4] = 0;
		fActivePipe[0x14 / 4] = (uint32_t)fFlipPhys;
		fActivePipe[0x24 / 4] = fRowBytes;
		fActivePipe[0x30 / 4] = 0x000236ffu;
		fActivePipe[0x34 / 4] = 0x03020001u;
		if (fPipeHasScaler) {
			fActivePipe[0x204 / 4] = 0;
		}
	}
	op2_fb_direct_cur = 0;
	fFrontBuf = fFlipIdx;
	fPixels = fFlipPixels;
	__asm__ volatile("dsb sy" ::: "memory");
    if (fLab) {
        uint64_t tick=mach_absolute_time();
        s44_real(this,fFlipSwap,tick);
        s44_observe(this,tick,false);
        sumire_tx_observe(fDsi0,tick,fFlipSwap,true);
    }
	op2_fb_kick_panel(fMdpCtl, fPipeFlushBit);
    if (fLab) {
        s45_sent(fFlipSwap,op2_fb_last_kick,mach_absolute_time());
        sumire_tx_observe(fDsi0,op2_fb_last_kick,fFlipSwap,false);
    }
	setReadbackSurface(NULL, 0);
    if (fFlipSwap) noteKick(fFlipSwap);
}

/*
 * Log a tiny grayscale thumbnail of the presented frame (48x27, one hex
 * digit per pixel) so the screen content is verifiable from the log alone:
 * UI vs black vs garbage, without eyes on the panel. Every 240th present.
 */
static void
op2_fb_thumb(OP2Surface *s, uint64_t pc)
{
	if (s == NULL || s->width < 48 || s->height < 27 || s->memory == NULL)
		return;
	uintptr_t psrc = s->kernelAddress();
	if (psrc == 0)
		return;
	uint64_t need = s->offset + (uint64_t)s->height * s->bytesPerRow;
	if (need > s->memory->getLength())
		return;
	uint32_t xs = s->width / 48, ys = s->height / 27;
	if (xs < 1)
		xs = 1;
	if (ys < 1)
		ys = 1;
	char line[128];
	for (uint32_t r = 0; r < 27; r++) {
		const uint32_t *row = (const uint32_t *)(psrc + s->offset +
		    (uint64_t)(r * ys) * s->bytesPerRow);
		for (uint32_t c = 0; c < 48; c++) {
			uint32_t px = row[c * xs];
			uint32_t lum = ((px & 0xff) + ((px >> 8) & 0xff) + ((px >> 16) & 0xff)) / 3;
			line[c] = "0123456789abcdef"[lum >> 4];
		}
		line[48] = '\0';
		IOLog("OP2 FB THUMB #%llu r%u: %s\n", pc, r, line);
	}
}

/*
 * Display getters for input/digitizer synchronization:
 */
extern "C" uint32_t op2_fb_get_last_shown(void);
extern "C" uint32_t op2_fb_get_last_nz(void);

uint32_t
op2_fb_get_last_shown(void)
{
	return op2_fb_last_shown;
}

uint32_t
op2_fb_get_last_nz(void)
{
	return op2_fb_last_nz;
}

extern "C" bool op2_fb_is_power_off(void);
extern "C" uint64_t op2_fb_get_last_kick(void);

bool
op2_fb_is_power_off(void)
{
	AppleCLCD *fb = op2_fb_instance;
	if (!fb || !fb->fLock) return false;
	IOLockLock(fb->fLock);
	bool off = fb->fPowerOff;
	IOLockUnlock(fb->fLock);
	return off;
}

uint64_t
op2_fb_get_last_kick(void)
{
	return op2_fb_last_kick;
}

/*
 * Deadline-dump display verdict: proves lit-UI vs black pixels from the log
 * alone (no eyes needed). Samples panel memory directly; lock-free MMIO read.
 */
extern "C" void op2_fb_dump_stats(void);
extern "C" void
op2_fb_dump_stats(void)
{
	/* kprintf-only in here: the deadline dump runs with interrupts
	 * disabled and IOLog asserts there (run177). */
	uint32_t panel_nz = 0, samples = 0;
	uint64_t presents = op2_fb_present_count, kicks = op2_fb_kick_count;
	uint32_t shown = op2_fb_last_shown, w = 0, h = 0;
	uint32_t active_phys = (op2_fb_instance != NULL && op2_fb_instance->fActivePipe != NULL) ?
	    op2_fb_instance->fActivePipe[0x14 / 4] : 0;

	if (op2_fb_instance != NULL && op2_fb_instance->fPixels != 0) {
		w = op2_fb_instance->fWidth;
		h = op2_fb_instance->fHeight;
		const uint32_t *px = (const uint32_t *)op2_fb_instance->fPixels;
		uint64_t total = (uint64_t)w * h;
		for (uint64_t i = 0; i < total && samples < 2000; i += 997) {
			if ((px[i] & 0x00FFFFFFu) != 0) {
				panel_nz++;
			}
			samples++;
		}
	}
	printf("OP2 FB STATS: presents=%llu kicks=%llu shown=%u active_phys=0x%08x direct_phys=0x%08llx panel=%ux%u panel_nz=%u/%u lastnz=%u hwscale=%d hwscale_count=%llu\n",
	    presents, kicks, shown, active_phys, op2_fb_last_direct_phys, w, h, panel_nz, samples, op2_fb_last_nz, (int)op2_fb_hwscale_active, op2_fb_hwscale_count);
	/* Output directly via printf to be captured in persistent ramoops buffer */
	printf("OP2 FB LAST begin rec=%llu size=%u\n",
	    op2_fb_last_pc, (uint32_t)sizeof(op2_fb_last_rec));
	for (uint32_t off = 0; off + 16 <= (uint32_t)sizeof(op2_fb_last_rec); off += 16) {
		printf("OP2 FB LAST %u: %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
		    off,
		    op2_fb_last_rec[off+0], op2_fb_last_rec[off+1],
		    op2_fb_last_rec[off+2], op2_fb_last_rec[off+3],
		    op2_fb_last_rec[off+4], op2_fb_last_rec[off+5],
		    op2_fb_last_rec[off+6], op2_fb_last_rec[off+7],
		    op2_fb_last_rec[off+8], op2_fb_last_rec[off+9],
		    op2_fb_last_rec[off+10], op2_fb_last_rec[off+11],
		    op2_fb_last_rec[off+12], op2_fb_last_rec[off+13],
		    op2_fb_last_rec[off+14], op2_fb_last_rec[off+15]);
	}
	printf("OP2 FB LAST end\n");
}

bool
IOMobileFramebufferUserClient::initWithTask(task_t owningTask, void *securityID, UInt32 type)
{
	if (!IOUserClient::initWithTask(owningTask, securityID, type)) {
		return false;
	}
	fTask = owningTask;
#if defined(ARM64_BOARD_SUMIRE)
	char name[32];
	proc_selfname(name, sizeof(name));
	IOLog("Sumire FB client init: %s type=%u\n", name, type);
#endif
	return true;
}

bool
IOMobileFramebufferUserClient::start(IOService *provider)
{
	fFB = OSDynamicCast(AppleCLCD, provider);
	if (fFB == NULL || !IOUserClient::start(provider)) {
		return false;
	}
	fFB->addClient(this);
#if defined(ARM64_BOARD_SUMIRE)
	char name[32];
	proc_selfname(name, sizeof(name));
	IOLog("Sumire FB client attached: %s\n", name);
#endif
	return true;
}

IOReturn
IOMobileFramebufferUserClient::clientClose(void)
{
	if (fFB != NULL) {
		fFB->removeClient(this);
		IOLockLock(fFB->fLock);
		mach_port_t old = fPort;
		fPort = MACH_PORT_NULL;
		IOLockUnlock(fFB->fLock);
		if (old != MACH_PORT_NULL) {
			releaseNotificationPort(old);
		}
	}
	terminate();
	return kIOReturnSuccess;
}

IOReturn
IOMobileFramebufferUserClient::registerNotificationPort(mach_port_t port, __unused UInt32 type,
    __unused io_user_reference_t refCon)
{
	mach_port_t old;
	IOLockLock(fFB->fLock);
	old = fPort;
	fPort = port;
	IOLockUnlock(fFB->fLock);
	if (old != MACH_PORT_NULL) {
		releaseNotificationPort(old);
	}
	return kIOReturnSuccess;
}

/* Called with the framebuffer lock held. */
void
IOMobileFramebufferUserClient::notify(uint32_t type, const uint64_t *values, uint32_t count)
{
	OSAsyncReference64 ref;

	if (type >= OP2_FB_NOTIFY_TYPES || fFunc[type] == 0 || fPort == MACH_PORT_NULL) {
		return;
	}
	bzero(ref, sizeof(ref));
	setAsyncReference64(ref, fPort, (mach_vm_address_t)fFunc[type], fRefcon[type], fTask);
	sendAsyncResult64WithOptions(ref, kIOReturnSuccess, (io_user_reference_t *)values, count,
	    kIOUserNotifyOptionCanDrop);
}

static uint64_t op2_fb_logged;        /* selectors already logged (< 64) */

IOReturn
IOMobileFramebufferUserClient::externalMethod(uint32_t selector, IOExternalMethodArguments *args,
    __unused IOExternalMethodDispatch *dispatch, __unused OSObject *target,
    __unused void *reference)
{
#if defined(ARM64_BOARD_SUMIRE)
	static unsigned traceCount = 0;
	if (__atomic_fetch_add(&traceCount, 1, __ATOMIC_RELAXED) < 64) {
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("Sumire FB call: %s selector=%u input=%u/%u output=%u/%u\n", name, selector,
		    args->scalarInputCount, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize);
	}
#endif

	IOReturn ret = kIOReturnSuccess;
	uint64_t out[2] = { 0, 0 };
	uint32_t outCount = 0;

	if (args->structureOutputDescriptor == NULL && args->structureOutput != NULL) {
		bzero(args->structureOutput, args->structureOutputSize);
	}

	switch (selector) {
#if defined(ARM64_BOARD_SUMIRE)
	case 99: {
		if (args->scalarInputCount != 1 || args->scalarInput[0] > 5 ||
		    args->scalarOutput == NULL || args->scalarOutputCount < 11)
			return kIOReturnBadArgument;
		IOLockLock(fFB->fLock);
		for (unsigned i = 0; i < 11; ++i)
			args->scalarOutput[i] = 0;
		args->scalarOutput[10] = static_cast<uint32_t>(
		    sumire_clearpad_sample(args->scalarOutput, static_cast<unsigned>(args->scalarInput[0])));
		IOLockUnlock(fFB->fLock);
		args->scalarOutputCount = 11;
		return kIOReturnSuccess;
	}
#endif
	case 98: {
		constexpr unsigned count = sizeof(op2_fb_boot_pipeline) / sizeof(uint64_t);
		if (args->scalarOutput == NULL || args->scalarOutputCount < count || args->scalarInputCount != 1 || args->scalarInput[0] > 1)
			return kIOReturnBadArgument;
		if (args->scalarInput[0] == 0)
			memcpy(args->scalarOutput, op2_fb_boot_pipeline, sizeof(op2_fb_boot_pipeline));
		else
			op2_fb_read_pipeline(args->scalarOutput, fFB->fActivePipe,
			    fFB->fMdpCtl, fFB->fDsi0, fFB->fPipeFlushBit);
		args->scalarOutputCount = count;
		return kIOReturnSuccess;
	}
	case 97: { /* Sumire diagnostic: programmed MDP scanout state */
		if (args->scalarOutput == NULL || args->scalarOutputCount < 8) {
			return kIOReturnBadArgument;
		}
		IOLockLock(fFB->fLock);
		volatile uint32_t *pipe = fFB->fActivePipe;
		if (pipe == NULL) {
			IOLockUnlock(fFB->fLock);
			return kIOReturnNotReady;
		}
		const unsigned front = fFB->fFrontBuf;
		/* Resolve the software front buffer before checking direct scanout. */
		uint64_t readbackPhys = 0;
		if (front < 2 && fFB->fPixels == fFB->fBufPixels[front]) {
			readbackPhys = fFB->fBufPhys[front];
		} else if (fFB->fPixels == fFB->fBufPixels[0]) {
			readbackPhys = fFB->fBufPhys[0];
		} else if (fFB->fPixels == fFB->fBufPixels[1]) {
			readbackPhys = fFB->fBufPhys[1];
		}
		uint32_t readbackStride = fFB->fRowBytes;
		if (fFB->fReadbackSurface != NULL && fFB->fReadbackSurfacePhys == pipe[0x14 / 4]) {
			readbackPhys = fFB->fReadbackSurfacePhys;
			readbackStride = fFB->fReadbackSurface->bytesPerRow;
		}
		args->scalarOutput[0] = pipe[0x14 / 4];
		args->scalarOutput[1] = pipe[0x24 / 4];
		args->scalarOutput[2] = pipe[0x30 / 4];
		args->scalarOutput[3] = pipe[0x34 / 4];
		args->scalarOutput[4] = readbackPhys;
		args->scalarOutput[5] = readbackStride;
		args->scalarOutput[6] = front;
		args->scalarOutput[7] = fFB->fCompletedSwapID;
		args->scalarOutputCount = 8;
		IOLockUnlock(fFB->fLock);
		return kIOReturnSuccess;
	}
	case kOP2FBDebugCopyPanel: {
		IOLockLock(fFB->fLock);
		OP2Surface *surface = fFB->fReadbackSurface;
		if (surface != NULL)
			surface->retain();
		const bool direct = surface != NULL && fFB->fActivePipe != NULL &&
		    fFB->fReadbackSurfacePhys == fFB->fActivePipe[0x14 / 4];
		uintptr_t pixels = fFB->fPixels;
		uint32_t stride = fFB->fRowBytes;
		IOLockUnlock(fFB->fLock);

		if (direct) {
			stride = surface->bytesPerRow;
			pixels = surface->kernelAddress();
			if ((uint64_t)stride * fFB->fHeight > surface->allocSize)
				pixels = 0;
		}
		const uint64_t len = (uint64_t)fFB->fHeight * stride;
		IOMemoryDescriptor *md = args->structureOutputDescriptor;
		if (pixels == 0 || (surface != NULL && !direct)) {
			ret = kIOReturnNotReady;
		} else if (md == NULL || md->getLength() < len) {
			ret = kIOReturnNoSpace;
		} else if ((ret = md->prepare()) == kIOReturnSuccess) {
			const auto written = md->writeBytes(0, (const void *)pixels, len);
			md->complete();
			if (written == len)
				args->structureOutputDescriptorSize = (uint32_t)len;
			else
				ret = kIOReturnUnderrun;
		}
		if (surface != NULL)
			surface->release();
		out[0] = fFB->fWidth;
		out[1] = stride;
		outCount = 2;
		break;
	}
	case kOP2FBGetLayerDefaultSurface:
		out[0] = op2_surface_port_in_task(fFB->fSurface, fTask);
		outCount = 1;
		break;
	case kOP2FBSwapBegin:
		IOLockLock(fFB->fLock);
		out[0] = ++fFB->fSwapID;
		IOLockUnlock(fFB->fLock);
		outCount = 1;
		break;
	case kOP2FBSwapEnd: {
		uint8_t rec[OP2_FB_SWAP_REC_SIZE];
		bzero(rec, sizeof(rec));
		if (args->structureInputDescriptor != NULL ||
		    args->structureInputSize < 0x278) {
			ret = kIOReturnBadArgument;
			break;
		}
		uint32_t cplen = args->structureInputSize < sizeof(rec) ? (uint32_t)args->structureInputSize : (uint32_t)sizeof(rec);
		memcpy(rec, args->structureInput, cplen);
		fFB->swap(rec);
		break;
	}
	case kOP2FBGetID:
		out[0] = 1;
		outCount = 1;
		break;
	case kOP2FBGetDisplaySize:
		/*
		 * On iPhone 6 Plus (n56ap), UIKit renders at 3x Retina (1242x2208).
		 * Reporting 1242x2208 matches native n56ap display geometry and
		 * prevents CoreAnimation from dropping [1242x2208] render surfaces.
		 */
		out[0] = 1242;
		out[1] = 2208;
		outCount = 2;
		break;
	case kOP2FBRequestPowerChange:
		if (args->scalarInputCount >= 1) {
			bool off = args->scalarInput[0] == 0;
			static int sKeepOn = -1;
			if (sKeepOn == -1) {
				#if defined(ARM64_BOARD_SUMIRE)
                sKeepOn = 0;
#else
                sKeepOn = 1;
#endif
				PE_parse_boot_argn("op2fb_keepon", &sKeepOn, sizeof(sKeepOn));
			}
			if (sKeepOn != 0 && off) {
				IOLog("OP2 FB: userland display sleep requested (op2fb_keepon active, panel stays on)\n");
				break;
			}
            uint64_t tick = mach_absolute_time();
            IOLockLock(fFB->fLock);
            bool change = off != fFB->fPowerOff;
            if (change) {
                fFB->fPowerOff = off;
                if (fFB->fLab) {
                    s48_edge(0,false,tick,false);
                    s49_motion(false,false,0,0,tick,false);
                }
                if (fFB->fLab) s45_invalidate();
                fFB->fFadeStep = 0;
                if (off) {
                    if (fFB->fDirty) {
                        fFB->fDirty = false;
                        if ((int32_t)(fFB->fLastSwapEndID - fFB->fCompletedSwapID) > 0)
                            fFB->fCompletedSwapID = fFB->fLastSwapEndID;
                        IOLockWakeup(fFB->fLock, &fFB->fCompletedSwapID, false);
                    }
                    fFB->fNeedBlank = true;
                    fFB->fWakeAt = 0;
                    fFB->fLightAt = 0;
                    fFB->fActionAt = 0;
                    fFB->fFingerDown = false;
                    fFB->fFirstSwap = false;
                } else {
                    /* Do not replay an unlocked surface. No fresh swap is
                     * required to enable the lamp over a cleared buffer. */
                    fFB->fWakeAt = tick;
                    fFB->fLightAt = tick + 250 * 19200ULL;
                }
            }
            IOLockUnlock(fFB->fLock);
            if (change && fFB->fPresentNow) fFB->fPresentNow->setTimeoutUS(1);
            IOLog("OP2 FB: display %s tick=%llu changed=%u\n", off ? "off" : "on", tick, unsigned(change));
		}
		break;
	case kOP2FBIsMainDisplay:
		out[0] = 1;
		outCount = 1;
		break;
	case kOP2FBGetDotPitch:
		out[0] = OP2_FB_DOT_PITCH;
		outCount = 1;
		break;
	case kOP2FBSurfaceIsReplaceable:
		out[0] = 1;
		outCount = 1;
		break;
	case kOP2FBSupportedFrameInfo:
		if (args->scalarInputCount >= 1 && args->scalarInput[0] > 0) {
			ret = kIOReturnBadArgument;
			break;
		}
		out[0] = 1; /* 1 mode supported */
		outCount = 1;
		if (args->structureOutput != NULL && args->structureOutputSize >= 64) {
			uint32_t *fi = (uint32_t *)args->structureOutput;
			fi[0] = 1242;                 /* Retina logical display width */
			fi[1] = 2208;                 /* Retina logical display height */
			fi[2] = 60;                   /* refresh rate 60 Hz */
			fi[3] = 0;                    /* flags */
			fi[4] = OP2_FB_FORMAT_BGRA;   /* format */
			fi[5] = 1242 * 4;             /* 4968 */
		}
		break;
	case kOP2FBChangeFrameInfo:
		ret = kIOReturnSuccess;
		break;
	case kOP2FBNotifications:
		if (args->scalarInputCount >= 3 && args->scalarInput[2] < OP2_FB_NOTIFY_TYPES) {
			uint32_t type = (uint32_t)args->scalarInput[2];
			bool changed = (fFunc[type] != args->scalarInput[0]);
			IOLockLock(fFB->fLock);
			fFunc[type] = args->scalarInput[0];
			fRefcon[type] = args->scalarInput[1];
			IOLockUnlock(fFB->fLock);
			if (changed) {
				/* backboardd flaps these thousands of times per
				 * run (type 5 on/off per commit); log the first
				 * 8 so the 260KB ring keeps the TL history. */
				static int op2_fb_note_logged = 0;
				if (op2_fb_note_logged < 8) {
					char name[32];
					op2_fb_note_logged++;
					proc_selfname(name, sizeof(name));
					IOLog("OP2 FB: %s notifications type %u %s\n",
					    name, type,
					    args->scalarInput[0] ? "on" : "off");
				}
			}
		}
		break;
	case kOP2FBSwapWait: {
		/* (swap token, timeout, flags): block until the frame for this
		 * token has been copied out of the render server's buffer, so it
		 * cannot start drawing into memory we are still reading. */
		uint64_t want = args->scalarInputCount >= 1 ? args->scalarInput[0] : 0;
		static uint32_t sWaitLogged = 0;
		if (sWaitLogged < 6) {
			sWaitLogged++;
			IOLog("OP2 FB: SwapWait(%llu, %llu, %llu) ended=%u done=%u\n", want,
			    args->scalarInputCount >= 2 ? args->scalarInput[1] : 0,
			    args->scalarInputCount >= 3 ? args->scalarInput[2] : 0,
			    fFB->fLastSwapEndID, fFB->fCompletedSwapID);
		}
		if (!fFB->fSwapWaitEnabled || want == 0) {
			break;
		}
		uint32_t w = (uint32_t)want;
		IOLockLock(fFB->fLock);
		int32_t ahead = (int32_t)(fFB->fLastSwapEndID - w);
		if (ahead >= 0 && ahead < 16 && (int32_t)(w - fFB->fCompletedSwapID) > 0) {
			uint64_t deadline = 0;
			clock_interval_to_deadline(50, kMillisecondScale, &deadline);
			op2_fb_swapwait_waits++;
			while ((int32_t)(w - fFB->fCompletedSwapID) > 0) {
				if (IOLockSleepDeadline(fFB->fLock, &fFB->fCompletedSwapID,
				    deadline, THREAD_UNINT) == THREAD_TIMED_OUT) {
					op2_fb_swapwait_timeouts++;
					break;
				}
			}
		}
		IOLockUnlock(fFB->fLock);
		break;
	}
	default:
		break;
	}

	for (uint32_t i = 0; i < args->scalarOutputCount; i++) {
		args->scalarOutput[i] = i < outCount ? out[i] : 0;
	}
	static uint64_t op2_fb_logged_high = 0;
	bool should_log = false;
	if (selector < 64) {
		if (!(op2_fb_logged & (1ULL << selector))) {
			op2_fb_logged |= 1ULL << selector;
			should_log = true;
		}
	} else if (selector < 128) {
		uint32_t bit = selector - 64;
		if (!(op2_fb_logged_high & (1ULL << bit))) {
			op2_fb_logged_high |= 1ULL << bit;
			should_log = true;
		}
	}
	if (should_log) {
		char name[32];
		proc_selfname(name, sizeof(name));
		IOLog("OP2 FB: %s sel %u in %u/%u out %u/%u -> 0x%x\n", name, selector,
		    args->scalarInputCount, args->structureInputSize,
		    args->scalarOutputCount, args->structureOutputSize, ret);
	}
	return ret;
}
#endif /* ARM64_BOARD_CONFIG_MSM8994 */

