#include "op2_rpm.h"
/*
 * Polled BLSP1 QUP2 I2C master for OnePlus 2 (MSM8994) + Synaptics S3320 probe.
 *
 * Touch controller: Synaptics S3320 (RMI4) at 7-bit addr 0x20 on i2c_2
 * (BLSP1 QUP2, base 0xf9924000, 400 kHz from 19.2 MHz XO-derived core clk).
 * I2C pins GPIO 6 (SDA) / GPIO 7 (SCL), func 3. ATTN on GPIO 96.
 * Reference: OnePlusOSS android_kernel_oneplus_msm8994 (5.1.1):
 *   drivers/i2c/busses/i2c-qup.c (QUP programming),
 *   drivers/clk/qcom/clock-gcc-8994.c + clock-local2.c (GCC CBCR/RCG),
 *   arch/arm64/boot/dts/14049_HW_14 device trees (bus/pins/GPIOs).
 *
 * Stage 1: pinmux + clocks + QUP init + RMI4 PDT/F01/F11 probe, all polled
 * (no interrupts). Evidence goes to the kernel log (ramoops).
 */

#include <pexpert/arm64/board_config.h>

#if defined(ARM64_BOARD_CONFIG_MSM8994)
#include <IOKit/IOService.h>
#include <IOKit/IOKitKeys.h>
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

extern "C" vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern "C" void op2_digitizer_post(uint32_t touchDown, uint32_t x_fp16, uint32_t y_fp16, uint32_t z_raw);
extern "C" void op2_home_button_post(uint32_t down);
extern "C" bool op2_fb_is_power_off(void);
extern "C" uint64_t op2_fb_get_last_kick(void);

/* Physical bases (MSM8994) */
#define OP2_QUP2_PHYS           0xf9924000ULL
#define OP2_QUP2_SIZE           0x1000
#define OP2_GCC_PHYS            0xfc400000ULL
#define OP2_GCC_SIZE            0x2000
#define OP2_TLMM_PHYS           0xfd510000ULL
#define OP2_TLMM_SIZE           0x4000

/* GCC registers (clock-gcc-8994.c) */
#define OP2_GCC_BLSP1_AHB_CBCR          0x05C4
#define OP2_GCC_BLSP1_QUP2_I2C_CBCR     0x06C8
#define OP2_GCC_BLSP1_QUP2_I2C_CMD_RCGR 0x06E0
#define OP2_GCC_BLSP1_QUP2_I2C_CFG_RCGR 0x06E4
#define OP2_GCC_CBCR_ENABLE             (1U << 0)
#define OP2_GCC_CBCR_CLK_OFF            (1U << 31)

/* TLMM (pinctrl-msm-tlmm.c, 8974 family: gp offset 0x1000, stride 0x10) */
#define OP2_TLMM_GP_OFF(pin)    (0x1000 + (pin) * 0x10)
#define OP2_TLMM_CFG(pin)       (OP2_TLMM_GP_OFF(pin) + 0x0)
#define OP2_TLMM_INOUT(pin)     (OP2_TLMM_GP_OFF(pin) + 0x4)
#define OP2_TLMM_CFG_FUNC_SHFT  2
#define OP2_TLMM_CFG_DRV_SHFT   6

/* QUP registers (i2c-qup.c) */
enum {
	kQupConfig       = 0x00,
	kQupState        = 0x04,
	kQupIoMode       = 0x08,
	kQupSwReset      = 0x0C,
	kQupOperational  = 0x18,
	kQupErrorFlags   = 0x1C,
	kQupErrorFlagsEn = 0x20,
	kQupOutFifoCnt   = 0x10C,
	kQupOutFifoBase  = 0x110,
	kQupMxReadCnt    = 0x208,
	kQupInFifoCnt    = 0x214,
	kQupInFifoBase   = 0x218,
	kQupI2cClkCtl    = 0x400,
	kQupI2cStatus    = 0x404,
};

enum {
	kQupResetState   = 0,
	kQupRunState     = 1,
	kQupPauseState   = 3,
	kQupStateMask    = 3,
	kQupStateValid   = 1U << 2,
	kQupOpReset      = 0xFF0,
	kQupI2cStatReset = 0xFFFFFC,
	kQupOutSvc       = 1U << 8,
	kQupInSvc        = 1U << 9,
	kQupMxInputDone  = 1U << 11,
	kQupPackEn       = 1U << 15,
	kQupUnpackEn     = 1U << 14,
	kQupMiniCoreI2c  = 2U << 8,
	kQupNVal         = 0xF,
	kQupOutStart     = 1U << 8,
	kQupOutData      = 2U << 8,
	kQupOutStop      = 3U << 8,
	kQupOutRec       = 4U << 8,
	kQupI2cNack      = 1U << 3,
	kQupOutNotEmpty  = 1U << 4,
	kQupInNotEmpty   = 1U << 5,
	kQupErrEn        = 0x7C,
	kI2cStatBusActive = 1U << 8,
	kI2cStatErrMask  = 0x38000FC,
};

/* 400 kHz from 19.2 MHz: fs_div = (19200000/400000/2)-3 = 21, hs_div = 3 */
#define OP2_QUP_CLK_CTL_400K    ((3U << 8) | 21U)
#define OP2_SYNA_ADDR           0x20

class OP2I2C : public IOService {
	OSDeclareDefaultStructors(OP2I2C);

	volatile uint32_t *fQup;
	volatile uint32_t *fGcc;
	volatile uint32_t *fTlmm;

		bool start(IOService *provider) APPLE_KEXT_OVERRIDE;
#if defined(ARM64_BOARD_SUMIRE)
public:
	int sampleClearPad(uint64_t *out, unsigned mode);
	uint16_t fClearPadQuery;
	uint16_t fClearPadData;
	uint16_t fClearPadAttention;
	uint16_t fClearPadF01Control;
	uint16_t fClearPadF01Data;
protected:
#endif

	static inline uint32_t rd(volatile uint32_t *b, uint32_t off);
	static inline void wr(volatile uint32_t *b, uint32_t off, uint32_t v);
	bool gccBranchOn(uint32_t cbcr);
	bool qupPollState(uint32_t want);
	bool qupSetState(uint32_t state);
	void qupReset(void);
	/* Combined write-then-read (repeated START, no STOP between).
	 * Returns 0 on success, 1 on NACK (no device), -1 on HW error. */
	int qupWrRd(uint8_t addr, const uint8_t *wbuf, uint32_t wlen,
	    uint8_t *rbuf, uint32_t rlen);
	int synaRead(uint8_t reg, uint8_t *buf, uint32_t len);
	int synaWrite(uint8_t reg, uint8_t val);
	void synaProbe(void);
	bool synaInit(void);
	void pollLoop(void) __attribute__((noreturn));
	static void pollThread(void *param, wait_result_t res) __attribute__((noreturn));
};

OSDefineMetaClassAndStructors(OP2I2C, IOService);

#if defined(ARM64_BOARD_SUMIRE)


struct ClearPadFunction {
    uint16_t query, command, control, data;
    unsigned interruptFirst, interruptCount;
};

struct ClearPadFunctions {
    ClearPadFunction f01, f12;
    uint8_t irqOwner[8];
};

// RMI4 page selection is a separate write. Each PDT read sends only
// the low register byte, followed by a repeated-start read.
template <typename Transfer>
static int clearpad_scan(Transfer transfer, uint8_t pageCount, ClearPadFunctions &out)
{
    constexpr uint8_t address = 0x2c;
    out = {};
    if (pageCount == 0)
        return -1;

    ClearPadFunctions found = {};
    bool haveF01 = false, haveF12 = false;
    unsigned irqPosition = 0;
    int result = 0;
    for (unsigned page = 0; page < pageCount && !(haveF01 && haveF12 && irqPosition >= 8); ++page) {
        const uint8_t select[] = {0xff, static_cast<uint8_t>(page)};
        result = transfer(address, select, sizeof(select), nullptr, 0);
        if (result != 0)
            break;
        for (int offset = 0xe9; offset >= 0x05; offset -= 6) {
            const uint8_t reg = static_cast<uint8_t>(offset);
            uint8_t entry[6] = {};
            result = transfer(address, &reg, 1, entry, sizeof(entry));
            if (result != 0 || entry[5] == 0)
                break;
            const uint16_t base = static_cast<uint16_t>(page << 8);
            const ClearPadFunction function = {
                static_cast<uint16_t>(base | entry[0]),
                static_cast<uint16_t>(base | entry[1]),
                static_cast<uint16_t>(base | entry[2]),
                static_cast<uint16_t>(base | entry[3]),
                irqPosition, static_cast<unsigned>(entry[4] & 7u)
            };
            for (unsigned i = 0; i < function.interruptCount && irqPosition + i < 8; ++i)
                found.irqOwner[irqPosition + i] = entry[5];
            irqPosition += function.interruptCount;
            if (entry[5] == 0x01 && !haveF01) {
                found.f01 = function;
                haveF01 = true;
            }
            if (entry[5] == 0x12 && !haveF12) {
                found.f12 = function;
                haveF12 = true;
            }
        }
        if (result != 0)
            break;
    }
    const uint8_t pageZero[] = {0xff, 0};
    const int restore = transfer(address, pageZero, sizeof(pageZero), nullptr, 0);
    if (result != 0)
        return result;
    if (restore != 0)
        return restore;
    if (!haveF01 || !haveF12)
        return -1;
    out = found;
    return 0;
}

#endif

uint32_t
OP2I2C::rd(volatile uint32_t *b, uint32_t off)
{
	__asm__ volatile("dsb sy" ::: "memory");
	return b[off / 4];
}

void
OP2I2C::wr(volatile uint32_t *b, uint32_t off, uint32_t v)
{
	b[off / 4] = v;
	__asm__ volatile("dsb sy" ::: "memory");
}

bool
OP2I2C::gccBranchOn(uint32_t cbcr)
{
	uint32_t v = rd(fGcc, cbcr);
	IOLog("OP2I2C: GCC CBCR 0x%x before 0x%08x\n", cbcr, v);
	wr(fGcc, cbcr, v | OP2_GCC_CBCR_ENABLE);
	for (int i = 0; i < 1000; i++) {
		v = rd(fGcc, cbcr);
		if ((v & OP2_GCC_CBCR_CLK_OFF) == 0) {
			IOLog("OP2I2C: GCC CBCR 0x%x on (0x%08x)\n", cbcr, v);
			return true;
		}
		IOSleep(1);
	}
	IOLog("OP2I2C: GCC CBCR 0x%x stuck OFF (0x%08x)\n", cbcr, v);
	return false;
}

bool
OP2I2C::qupPollState(uint32_t want)
{
	for (int i = 0; i < 2000; i++) {
		uint32_t s = rd(fQup, kQupState);
		if ((s & kQupStateValid) && ((s & kQupStateMask) == want)) {
			return true;
		}
		if ((i & 0xFF) == 0xFF) {
			IOSleep(1);
		}
	}
	return false;
}

bool
OP2I2C::qupSetState(uint32_t state)
{
	wr(fQup, kQupState, state);
	return qupPollState(state);
}

void
OP2I2C::qupReset(void)
{
	wr(fQup, kQupSwReset, 1);
	qupPollState(kQupResetState);
	wr(fQup, kQupConfig, 0);
	wr(fQup, kQupOperational, kQupOpReset);
	wr(fQup, kQupErrorFlagsEn, kQupErrEn);
	wr(fQup, kQupConfig, kQupMiniCoreI2c | kQupNVal);
	wr(fQup, kQupI2cClkCtl, 0);
	wr(fQup, kQupI2cStatus, kQupI2cStatReset);
}

int
OP2I2C::qupWrRd(uint8_t addr, const uint8_t *wbuf, uint32_t wlen,
    uint8_t *rbuf, uint32_t rlen)
{
	uint16_t entries[40];
	uint32_t n = 0;

	if (wlen > sizeof(entries) / sizeof(entries[0]) - 4 || rlen > 80) {
		return -1;
	}
	/* Write phase: START+W, DATA..., last DATA (rd follows) or STOP */
	entries[n++] = (uint16_t)(kQupOutStart | (uint16_t)(addr << 1));
	for (uint32_t i = 0; i < wlen; i++) {
		uint16_t tag = kQupOutData;
		if (i == wlen - 1 && rlen == 0) {
			tag = kQupOutStop;
		}
		entries[n++] = (uint16_t)(tag | wbuf[i]);
	}
	/* Read phase: START+R, REC+len */
	if (rlen > 0) {
		entries[n++] = (uint16_t)(kQupOutStart | (uint16_t)(addr << 1) | 1);
		entries[n++] = (uint16_t)(kQupOutRec | (rlen & 0xFF));
	}

	qupReset();
	wr(fQup, kQupIoMode, kQupPackEn | kQupUnpackEn);
	if (rlen > 0) {
		wr(fQup, kQupMxReadCnt, rlen);
	}
	if (!qupSetState(kQupRunState)) {
		IOLog("OP2I2C: RUN(1) failed, state 0x%x\n",
		    rd(fQup, kQupState));
		return -1;
	}
	wr(fQup, kQupI2cClkCtl, OP2_QUP_CLK_CTL_400K);
	if (!qupSetState(kQupPauseState)) {
		IOLog("OP2I2C: PAUSE failed, state 0x%x\n",
		    rd(fQup, kQupState));
		return -1;
	}
	/* Fill OUT FIFO: two 16-bit entries per 32-bit write, low first */
	for (uint32_t i = 0; i < n; i += 2) {
		uint32_t w = entries[i];
		if (i + 1 < n) {
			w |= (uint32_t)entries[i + 1] << 16;
		}
		wr(fQup, kQupOutFifoBase, w);
	}
	if (!qupSetState(kQupRunState)) {
		IOLog("OP2I2C: RUN(2) failed, state 0x%x\n",
		    rd(fQup, kQupState));
		return -1;
	}

#if defined(ARM64_BOARD_SUMIRE)
	if (rlen > 32) {
		unsigned received = 0;
		for (unsigned attempt = 0; attempt < 500; ++attempt) {
			if ((rd(fQup, kQupI2cStatus) & kI2cStatErrMask) ||
			    (rd(fQup, kQupErrorFlags) & 0x7f))
				return -1;
			uint32_t op = rd(fQup, kQupOperational);
			while (received < rlen && (op & kQupInNotEmpty)) {
				const uint32_t data = rd(fQup, kQupInFifoBase);
				rbuf[received++] = data & 0xff;
				if (received < rlen)
					rbuf[received++] = (data >> 16) & 0xff;
				op = rd(fQup, kQupOperational);
			}
			wr(fQup, kQupOperational, op & (kQupInSvc | kQupOutSvc));
			if (received == rlen && (op & kQupMxInputDone))
				return 0;
			IODelay(50);
		}
		return -1;
	}
#endif

	/* Poll completion: service flags or bus idle; watch error regs */
	uint32_t want = (rlen > 0) ? (kQupMxInputDone | kQupInSvc) : kQupOutSvc;
	bool done = false;
	uint32_t istatus = 0, estatus = 0, op = 0;
	for (int i = 0; i < 500; i++) {
		istatus = rd(fQup, kQupI2cStatus);
		estatus = rd(fQup, kQupErrorFlags);
		op = rd(fQup, kQupOperational);
		if (istatus & kI2cStatErrMask) {
			break;
		}
		if (estatus & 0x7F) {
			break;
		}
#if defined(ARM64_BOARD_SUMIRE)
		// OUT_SVC can arrive before the STOP tag reaches the wire.
		const bool transferDone = rlen > 0 ? (op & want) != 0 :
		    !(op & kQupOutNotEmpty) && !(istatus & kI2cStatBusActive);
#else
		const bool transferDone = (op & want) != 0;
#endif
		if (transferDone) {
			done = true;
			break;
		}
		IOSleep(1);
	}
	/* Ack (W1C) service flags */
	wr(fQup, kQupOperational, kQupOutSvc | kQupInSvc);
	if (istatus & kI2cStatErrMask) {
		IOLog("OP2I2C: I2C_STATUS error 0x%08x (NACK=%d)\n",
		    istatus, (estatus & kQupI2cNack) != 0);
		return (estatus & kQupI2cNack) ? 1 : -1;
	}
	if (estatus & 0x7F) {
		IOLog("OP2I2C: QUP ERROR_FLAGS 0x%08x (NACK=%d)\n",
		    estatus, (estatus & kQupI2cNack) != 0);
		return (estatus & kQupI2cNack) ? 1 : -1;
	}
	if (!done) {
		IOLog("OP2I2C: timeout op=0x%x istatus=0x%x\n", op, istatus);
		return -1;
	}

	/* Drain IN FIFO (UNPACK strips tags; 2 bytes per word) */
	if (rlen > 0) {
		uint32_t pos = 0;
		uint32_t dval = 0;
		for (uint32_t i = 0; i < rlen; i++) {
			if ((i & 1) == 0) {
				if ((rd(fQup, kQupOperational) & kQupInNotEmpty) == 0) {
					IOLog("OP2I2C: IN FIFO underrun at %u/%u\n",
					    i, rlen);
					return -1;
				}
				dval = rd(fQup, kQupInFifoBase);
				rbuf[pos++] = (uint8_t)(dval & 0xFF);
			} else {
				rbuf[pos++] = (uint8_t)((dval >> 16) & 0xFF);
			}
		}
	}
	return 0;
}

int
OP2I2C::synaRead(uint8_t reg, uint8_t *buf, uint32_t len)
{
	return qupWrRd(OP2_SYNA_ADDR, &reg, 1, buf, len);
}

int
OP2I2C::synaWrite(uint8_t reg, uint8_t val)
{
	uint8_t w[2] = { reg, val };
	return qupWrRd(OP2_SYNA_ADDR, w, 2, NULL, 0);
}

/* S3320 register map (fixed, from synaptics_driver_s3320.c) */
enum {
	kSynaF01Data = 0x04, /* data0=status, data1=irq flags */
	kSynaF01Ctrl = 0x0E, /* ctrl0=device control */
	kSynaF01Cmd  = 0x26, /* cmd0: 0x01 = soft reset */
	kSynaF12Data = 0x06, /* 8 bytes/finger, 10 fingers */
	kSynaF12Irq  = 0x04, /* F12 interrupt flag bit in data01 */
};

bool
OP2I2C::synaInit(void)
{
	/* Device control: normal operation + nosleep + configured (0x84).
	 * Writing the configured bit clears "reset occurred" status. */
	uint8_t ctrl0 = 0;
	if (synaRead(kSynaF01Ctrl, &ctrl0, 1) != 0) {
		IOLog("OP2I2C: init: ctrl0 read failed\n");
		return false;
	}
	uint8_t mode = (uint8_t)((ctrl0 & 0xF8) | 0x84);
	if (synaWrite(kSynaF01Ctrl, mode) != 0) {
		IOLog("OP2I2C: init: mode write failed\n");
		return false;
	}
	/* Clear pending interrupts, then enable all sources (0x7F) */
	uint8_t clr = 0;
	if (synaRead((uint8_t)(kSynaF01Data + 1), &clr, 1) != 0) {
		IOLog("OP2I2C: init: irq clear failed\n");
		return false;
	}
	if (synaWrite((uint8_t)(kSynaF01Ctrl + 1), 0x7F) != 0) {
		IOLog("OP2I2C: init: irq enable failed\n");
		return false;
	}
	uint8_t st[2] = { 0xA5, 0xA5 };
	if (synaRead(kSynaF01Data, st, 2) != 0) {
		IOLog("OP2I2C: init: status re-read failed\n");
		return false;
	}
	uint32_t attn = rd(fTlmm, OP2_TLMM_INOUT(96)) & 1;
	IOLog("OP2I2C: init done: ctrl0 %02x->%02x status=%02x irq=%02x ATTN=%u (want status 00 ATTN 1)\n",
	    ctrl0, mode, st[0], st[1], attn);
	return st[0] == 0;
}

void
OP2I2C::pollThread(void *param, wait_result_t res)
{
	(void)res;
	((OP2I2C *)param)->pollLoop();
}

void
OP2I2C::pollLoop(void)
{
	bool prevDown = false;
	bool homeTouch = false;
	/* 1885: narrow virtual Home strip along the very bottom center edge (glass bezel) */
	uint32_t kHomeStripY = 1885;
	PE_parse_boot_argn("op2_homey", &kHomeStripY, sizeof(kHomeStripY));
	/* op2hs=0 (Home strip): no virtual Home key, every touch goes to iOS. For the iPhone X gesture navigation
	 * (MobileGestalt HomeButtonType 2): SpringBoard's own home gesture wants the swipe from the bottom edge. */
	uint32_t homeStrip = 1;
	PE_parse_boot_argn("op2hs", &homeStrip, sizeof(homeStrip));
	IOLog("OP2I2C: virtual Home strip %s (y >= %u)\n", homeStrip ? "on" : "off", kHomeStripY);
	uint32_t lastX = 0, lastY = 0;
	uint32_t polls = 0, posts = 0, moveLogs = 0;
	uint32_t errCount = 0;

	IOLog("OP2I2C: touch poll thread started (20ms)\n");
	for (;;) {
		IOSleep(20);
		polls++;

		/* Check Physical Chin Ceramic Home Button (GPIO 90, active HIGH) */
		if (fTlmm != NULL) {
			static bool prevFpcDown = false;
			uint32_t fpcVal = rd(fTlmm, OP2_TLMM_INOUT(90)) & 1;
			bool fpcDown = (fpcVal != 0);
			if (fpcDown != prevFpcDown) {
				op2_home_button_post(fpcDown ? 1 : 0);
				IOLog("OP2I2C: Hardware Chin Home Button %s (GPIO 90 = %u)\n",
				    fpcDown ? "DOWN" : "UP  ", fpcVal);
				prevFpcDown = fpcDown;
			}
		}

		uint8_t w[2];
		if (synaRead(kSynaF01Data, w, 2) != 0) {
			if (++errCount < 6) {
				IOLog("OP2I2C: poll: F01 word read failed\n");
			}
			continue;
		}
		uint8_t status = w[0], irq = w[1];
		if (status != 0) {
			/* Soft reset (F01 cmd0=0x01), 170ms, re-init */
			if (errCount++ < 6) {
				IOLog("OP2I2C: poll: status=%02x, soft reset\n", status);
			}
			synaWrite(kSynaF01Cmd, 0x01);
			IOSleep(170);
			synaInit();
			continue;
		}
		if ((polls % 1500) == 0) {
			uint32_t attn = rd(fTlmm, OP2_TLMM_INOUT(96)) & 1;
			IOLog("OP2I2C: poll heartbeat polls=%u posts=%u ATTN=%u status=%02x irq=%02x\n",
			    polls, posts, attn, status, irq);
		}
		/* Read fingers on F12 interrupt, or while down (catches UP). */
		if ((irq & kSynaF12Irq) == 0 && !prevDown) {
			continue;
		}
		uint8_t f[8];
		if (synaRead(kSynaF12Data, f, sizeof(f)) != 0) {
			if (++errCount < 6) {
				IOLog("OP2I2C: poll: F12 read failed\n");
			}
			continue;
		}
		uint32_t fs = f[0] & 0x03;
		bool down = (fs == 1 || fs == 2);
		uint32_t x = (uint32_t)(((f[2] & 0x0F) << 8) | f[1]);
		uint32_t y = (uint32_t)(((f[4] & 0x0F) << 8) | f[3]);
		if (x > 1079) {
			x = 1079;
		}
		if (y > 1919) {
			y = 1919;
		}

		uint32_t dx = (x > lastX) ? (x - lastX) : (lastX - x);
		uint32_t dy = (y > lastY) ? (y - lastY) : (lastY - y);
		bool moved = (dx + dy) > 8;
		if (down != prevDown || (down && moved)) {
			/* Device zeroes coords on lift; report UP at last point */
			uint32_t px = down ? x : lastX;
			uint32_t py = down ? y : lastY;
			uint32_t xfp = (px * 65536U) / 1080U;
			uint32_t yfp = (py * 65536U) / 1920U;
			/*
			 * Virtual Home key: a touch that STARTS on the bottom edge
			 * strip, centre third (where the glass meets the home key).
			 * The whole touch is consumed as Home and never reaches iOS
			 * as a tap, so it cannot hit the dock or start a Control
			 * Center swipe, and dock taps (above the strip) never press
			 * Home. Old code: any y>1820 was BOTH a tap and a Home press.
			 */
			if (down && !prevDown) {
				bool is_idle = op2_fb_is_power_off();
				if (is_idle) {
					homeTouch = true;
					IOLog("OP2I2C: tap-to-wake: screen is off, waking with Home key\n");
				} else {
					/* Virtual Home: bottom bezel edge AND center zone (x between 420 and 660) */
					homeTouch = homeStrip && (py >= kHomeStripY) && (px >= 420 && px <= 660);
				}
			}
			if (homeTouch) {
				if (down != prevDown) {
					op2_home_button_post(down ? 1 : 0);
					IOLog("OP2I2C: Home key %s (px=%u py=%u)\n",
					    down ? "DOWN" : "UP  ", px, py);
				}
			} else {
				op2_digitizer_post(down ? 1 : 0, xfp, yfp, f[5]);
			}
			if (!down) {
				homeTouch = false;
			}
			posts++;
			if (down != prevDown || (moveLogs++ % 50) == 0) {
				IOLog("OP2I2C: finger %s x=%u y=%u z=%u (polls=%u posts=%u)\n",
				    down ? "DOWN" : "UP  ", px, py, (unsigned)f[5],
				    polls, posts);
			}
			prevDown = down;
			if (down) {
				lastX = x;
				lastY = y;
			}
		}
	}
}

void
OP2I2C::synaProbe(void)
{
	/*
	 * S3320 register map (from synaptics_driver_s3320.c
	 * synaptics_read_register_map + live /dev/rmi1 reads in TWRP):
	 * the PDT is shifted by one from the RMI4 "standard": entries at
	 * 0xDD (F12), 0xE3 (F01), 0xE9 (F34). A 0xEE walk finds fn=00.
	 * F12: q=0x48 c=0x00 ctrl=0x14 data=0x06
	 * F01: q=0x2B c=0x26 ctrl=0x0E data=0x04
	 */
	uint8_t f01Query = 0x2B, f01Data = 0x04, f01Ctrl = 0x0E;
	uint8_t f12Query = 0x48, f12Data = 0x06, f12Ctrl = 0x14;

	/* Force page 0 (prior OS may leave the page register elsewhere) */
	uint8_t pagesel[2] = { 0xFF, 0x00 };
	int psrc = qupWrRd(OP2_SYNA_ADDR, pagesel, 2, NULL, 0);
	IOLog("OP2I2C: page-select rc=%d\n", psrc);

	/* Verify map: F12 descriptor at 0xDD must end with fn=0x12 */
	uint8_t desc[6];
	if (synaRead(0xDD, desc, sizeof(desc)) != 0) {
		IOLog("OP2I2C: F12 descriptor read failed\n");
		return;
	}
	IOLog("OP2I2C: F12 desc=%02x %02x %02x %02x %02x fn=%02x\n",
	    desc[0], desc[1], desc[2], desc[3], desc[4], desc[5]);
	if (desc[5] != 0x12 || desc[0] != f12Query) {
		IOLog("OP2I2C: F12 descriptor mismatch, aborting\n");
		return;
	}
	(void)f01Ctrl; (void)f12Query;

	/* F01 queries: [0]=mfr(0x01 Synaptics), [2..3]=fw, [11..20]=product id */
	uint8_t q[21];
	if (synaRead(f01Query, q, sizeof(q)) != 0) {
		IOLog("OP2I2C: F01 query read failed\n");
		return;
	}
	IOLog("OP2I2C: F01 mfr=%02x prod=%.10s fw=%02x%02x serial=%02x%02x%02x\n",
	    q[0], (const char *)&q[11], q[2], q[3], q[4], q[5], q[6]);

	/* F01 data0: device status */
	uint8_t st;
	if (synaRead(f01Data, &st, 1) == 0) {
		IOLog("OP2I2C: F01 status=0x%02x (0x00=awake, flashprog bit6=%d)\n",
		    st, (st >> 6) & 1);
	}

	/* F12 (S3320 2D): ctrl+0..3 = max_x/max_y (LE), data = 8B/finger */
	{
		uint8_t c8[14];
		if (synaRead(f12Ctrl, c8, sizeof(c8)) == 0) {
			uint32_t mx = (uint32_t)c8[0] | ((uint32_t)c8[1] << 8);
			uint32_t my = (uint32_t)c8[2] | ((uint32_t)c8[3] << 8);
			IOLog("OP2I2C: F12 max_x=%u max_y=%u\n", mx, my);
		}
		uint8_t d0[8];
		if (synaRead(f12Data, d0, sizeof(d0)) == 0) {
			IOLog("OP2I2C: F12 finger0=%02x x=%u y=%u z=%u\n",
			    d0[0],
			    (unsigned)(((d0[2] & 0x0F) << 8) | d0[1]),
			    (unsigned)(((d0[4] & 0x0F) << 8) | d0[3]),
			    (unsigned)d0[5]);
		}
	}
}

#if defined(ARM64_BOARD_SUMIRE)
static OP2I2C *sumireClearPad;
extern "C" int sumire_clearpad_sample(uint64_t *out, unsigned mode);

extern "C" int
sumire_clearpad_sample(uint64_t *out, unsigned mode)
{
	return sumireClearPad ? sumireClearPad->sampleClearPad(out, mode) : -2;
}

int
OP2I2C::sampleClearPad(uint64_t *out, unsigned mode)
{
	constexpr uint32_t coreClock = 0x08c8;
	const uint32_t ahb = rd(fGcc, OP2_GCC_BLSP1_AHB_CBCR);
	const uint32_t core = rd(fGcc, coreClock);
	const uint32_t sda = rd(fTlmm, OP2_TLMM_CFG(27));
	const uint32_t scl = rd(fTlmm, OP2_TLMM_CFG(28));
	int status = -3;
	if (gccBranchOn(OP2_GCC_BLSP1_AHB_CBCR) && gccBranchOn(coreClock)) {
		wr(fTlmm, OP2_TLMM_CFG(27), (sda & ~0x3ffu) | (3u << 2));
		wr(fTlmm, OP2_TLMM_CFG(28), (scl & ~0x3ffu) | (3u << 2));
		auto selectPage = [this](uint16_t address) {
			const uint8_t select[] = {0xff, static_cast<uint8_t>(address >> 8)};
			return qupWrRd(0x2c, select, sizeof(select), NULL, 0);
		};
		if (mode == 5) {
			const uint8_t reg = static_cast<uint8_t>(fClearPadAttention);
			uint8_t mask[2] = {};
			status = fClearPadAttention ? selectPage(fClearPadAttention) : -5;
			if (status == 0)
				status = qupWrRd(0x2c, &reg, 1, mask, sizeof(mask));
			out[0] = mask[0] | (static_cast<unsigned>(mask[1]) << 8);
			out[1] = fClearPadAttention;
		} else if (mode == 0) {
			const uint8_t reg = static_cast<uint8_t>(fClearPadData);
			uint8_t bytes[80];
			status = selectPage(fClearPadData);
			if (status == 0)
				status = qupWrRd(0x2c, &reg, 1, bytes, sizeof(bytes));
			if (status == 0) {
				for (unsigned i = 0; i < sizeof(bytes); ++i)
					out[i / 8] |= static_cast<uint64_t>(bytes[i]) << ((i % 8) * 8);
			}
		} else if (mode == 4) {
			const uint8_t control = static_cast<uint8_t>(fClearPadF01Control);
			uint8_t ctrl0 = 0;
			status = selectPage(fClearPadF01Control);
			if (status == 0)
				status = qupWrRd(0x2c, &control, 1, &ctrl0, 1);
			if (status == 0) {
				out[0] = ctrl0;
				const uint8_t configured[] = {control, static_cast<uint8_t>((ctrl0 & ~3u) | 0x80u)};
				if (configured[1] != ctrl0)
					status = qupWrRd(0x2c, configured, sizeof(configured), NULL, 0);
			}
			if (status == 0) {
				status = qupWrRd(0x2c, &control, 1, &ctrl0, 1);
				out[1] = ctrl0;
			}
			if (status == 0) {
				status = selectPage(fClearPadF01Data);
				const uint8_t reg = static_cast<uint8_t>(fClearPadF01Data);
				uint8_t state = 0;
				if (status == 0)
					status = qupWrRd(0x2c, &reg, 1, &state, 1);
				out[2] = state;
			}
		} else {
			if (mode == 2)
				out[6] = rd(fTlmm, OP2_TLMM_INOUT(42));
			const uint16_t descriptor = fClearPadQuery + 7;
			const uint16_t regs[][3] = {
				{fClearPadData, static_cast<uint16_t>(fClearPadData + 1), static_cast<uint16_t>(fClearPadData + 2)},
				{fClearPadQuery, static_cast<uint16_t>(fClearPadQuery + 3), static_cast<uint16_t>(fClearPadQuery + 6)},
				{fClearPadF01Control, fClearPadF01Data, fClearPadF01Data},
				{descriptor, static_cast<uint16_t>(descriptor + 1), static_cast<uint16_t>(descriptor + 2)},
			};
			for (unsigned i = 0; i < 3; ++i) {
				if (mode == 2 && i == 2) {
					out[4] = rd(fTlmm, OP2_TLMM_INOUT(42));
					out[5] = rd(fTlmm, OP2_TLMM_INOUT(109));
					break;
				}
				const uint16_t address = regs[mode][i];
				const uint8_t select[] = {0xff, static_cast<uint8_t>(address >> 8)};
				status = qupWrRd(0x2c, select, sizeof(select), NULL, 0);
				if (status != 0)
					break;
				const uint8_t reg = static_cast<uint8_t>(address);
				uint8_t bytes[8] = {};
				const unsigned length = mode == 2 ? 2 : (mode == 3 && i == 0 ? 1 : 8);
				status = qupWrRd(0x2c, &reg, 1, bytes, length);
				if (status != 0)
					break;
				for (unsigned j = 0; j < length; ++j)
					out[i * 2 + j / 4] |= static_cast<uint64_t>(bytes[j]) << ((j % 4) * 8);
			}
		}
		wr(fTlmm, OP2_TLMM_CFG(27), sda);
		wr(fTlmm, OP2_TLMM_CFG(28), scl);
	}
	wr(fGcc, coreClock, core);
	wr(fGcc, OP2_GCC_BLSP1_AHB_CBCR, ahb);
	return status;
}
#endif
bool
OP2I2C::start(IOService *provider)
{
	if (!IOService::start(provider)) {
		return false;
	}

#if defined(ARM64_BOARD_SUMIRE)
	uint32_t probe = 0;
	if (!PE_parse_boot_argn("sumire_touch_probe", &probe, sizeof(probe)) || probe != 1)
		return false;

	constexpr uint32_t qup6Clock = 0x08c8;
	fQup = (volatile uint32_t *)ml_io_map(0xf9928000ULL, OP2_QUP2_SIZE);
	fGcc = (volatile uint32_t *)ml_io_map(OP2_GCC_PHYS, OP2_GCC_SIZE);
	fTlmm = (volatile uint32_t *)ml_io_map(OP2_TLMM_PHYS, OP2_TLMM_SIZE);
	volatile uint32_t *arb = (volatile uint32_t *)ml_io_map(0xfc4cf000ULL, 0x1000);
	if (arb != NULL) {
		const uint32_t version = rd(arb, 0);
		setProperty("ClearPadSpmiVersion", version, 32);
		if (version != 0 && version < 0x20010000u) {
			auto snapshot = [this, arb](uint16_t address, const char *key, const char *resultKey) {
				constexpr uint32_t channel = 0x800;
				const uint32_t command = (1u << 27) | (1u << 20) | (uint32_t(address) << 4) | 3u;
				wr(arb, channel, command);
				uint32_t result = 0;
				for (unsigned attempt = 0; attempt < 1000; ++attempt) {
					result = rd(arb, channel + 0x08);
					if (result & 1u)
						break;
					IODelay(1);
				}
				setProperty(resultKey, result, 32);
				if ((result & 0x0fu) == 1)
					setProperty(key, rd(arb, channel + 0x18), 32);
			};
			snapshot(0x5544, "ClearPadL22Control", "ClearPadL22ReadStatus");
			snapshot(0x1d44, "ClearPadS4Control", "ClearPadS4ReadStatus");
		}
	}
	int status = -2;
	if (fQup != NULL && fGcc != NULL && fTlmm != NULL) {
		const uint32_t ahb = rd(fGcc, OP2_GCC_BLSP1_AHB_CBCR);
		const uint32_t core = rd(fGcc, qup6Clock);
		const uint32_t sda = rd(fTlmm, OP2_TLMM_CFG(27));
		const uint32_t scl = rd(fTlmm, OP2_TLMM_CFG(28));
		setProperty("ClearPadResetLevel", rd(fTlmm, OP2_TLMM_INOUT(109)) & 1, 32);
		setProperty("ClearPadIRQLevel", rd(fTlmm, OP2_TLMM_INOUT(42)) & 1, 32);
		setProperty("ClearPadClockConfig", rd(fGcc, 0x08e4), 32);
		status = -3;
		if (gccBranchOn(OP2_GCC_BLSP1_AHB_CBCR) && gccBranchOn(qup6Clock)) {
			// Function 3, 2 mA, no internal pull. Restore boot settings after the scan.
			const uint32_t cfgMask = 0x3ffu;
			wr(fTlmm, OP2_TLMM_CFG(27), (sda & ~cfgMask) | (3u << 2));
			wr(fTlmm, OP2_TLMM_CFG(28), (scl & ~cfgMask) | (3u << 2));
			ClearPadFunctions functions;

			auto transfer = [this](uint8_t address, const uint8_t *write,
			    uint32_t writeLength, uint8_t *read, uint32_t readLength) {
				return qupWrRd(address, write, writeLength, read, readLength);
			};
			// Sony DTB maps ClearPad touch_vdd to PM8994 L22.
			const uint32_t loadKey = 0x0000616du; // "ma"
			const uint32_t loadMilliamps = 15;
			const bool acknowledged = op2_rpm_request(OP2_RPM_SET_ACTIVE,
			    OP2_RPM_RSC_LDOA, 22, &loadKey, &loadMilliamps, 1);
			setProperty("ClearPadLoadVoteAck", acknowledged ? 1u : 0u, 32);
			if (acknowledged)
				IOSleep(10);
			/* Sony pinctrl drives GPIO109 high during reset and low when active. */
			constexpr uint32_t resetCfg = OP2_TLMM_CFG(109);
			constexpr uint32_t resetIo = OP2_TLMM_INOUT(109);
			const uint32_t gpioMode = (rd(fTlmm, resetCfg) & ~cfgMask) | (1u << 9);
			wr(fTlmm, resetIo, 1u << 1);
			wr(fTlmm, resetCfg, gpioMode);
			IOSleep(400);
			setProperty("ClearPadResetAssertedLevel", rd(fTlmm, resetIo) & 1, 32);
			wr(fTlmm, resetIo, 0);
			IOSleep(200);
			setProperty("ClearPadResetReleasedLevel", rd(fTlmm, resetIo) & 1, 32);
			status = clearpad_scan(transfer, 5, functions);
			uint32_t skipReset = 0;
			PE_parse_boot_argn("sumire_touch_skip_reset", &skipReset, sizeof(skipReset));
			setProperty("ClearPadSoftResetSkipped", skipReset == 1 ? 1u : 0u, 32);
			if (status == 0 && skipReset != 1) {
				const uint16_t command = functions.f01.command;
				const uint8_t page[] = {0xff, static_cast<uint8_t>(command >> 8)};
				const uint8_t reset[] = {static_cast<uint8_t>(command), 1};
				status = qupWrRd(0x2c, page, sizeof(page), NULL, 0);
				if (status == 0)
					status = qupWrRd(0x2c, reset, sizeof(reset), NULL, 0);
				if (status == 0) {
					IOSleep(20);
					status = clearpad_scan(transfer, 5, functions);
				}
				setProperty("ClearPadSoftResetStatus", static_cast<uint32_t>(status), 32);
			}
			if (status == 0) {
				fClearPadQuery = functions.f12.query;
				fClearPadData = functions.f12.data;
				fClearPadAttention = 0;
				fClearPadF01Control = functions.f01.control;
				fClearPadF01Data = functions.f01.data;
				sumireClearPad = this;
				setProperty("ClearPadF01Query", functions.f01.query, 32);
				setProperty("ClearPadF01Data", functions.f01.data, 32);
				setProperty("ClearPadF12Query", functions.f12.query, 32);
				setProperty("ClearPadF12Control", functions.f12.control, 32);
				setProperty("ClearPadF12Data", functions.f12.data, 32);
				setProperty("ClearPadF12IRQFirst", functions.f12.interruptFirst, 32);
				setProperty("ClearPadF12IRQCount", functions.f12.interruptCount, 32);
				setProperty("ClearPadIRQ1Owner", functions.irqOwner[1], 32);
				setProperty("ClearPadIRQ6Owner", functions.irqOwner[6], 32);

				// F12 Control descriptor follows Query descriptor by three registers.
				auto readRegister = [this](uint16_t address, uint8_t *bytes, unsigned count) {
					const uint8_t page[] = {0xff, static_cast<uint8_t>(address >> 8)};
					const uint8_t reg = static_cast<uint8_t>(address);
					int result = qupWrRd(0x2c, page, sizeof(page), NULL, 0);
					return result == 0 ? qupWrRd(0x2c, &reg, 1, bytes, count) : result;
				};
				auto writeRegister = [this](uint16_t address, uint8_t value) {
					const uint8_t page[] = {0xff, static_cast<uint8_t>(address >> 8)};
					int result = qupWrRd(0x2c, page, sizeof(page), NULL, 0);
					if (result != 0)
						return result;
					const uint8_t request[] = {static_cast<uint8_t>(address), value};
					return qupWrRd(0x2c, request, sizeof(request), NULL, 0);
				};
				uint8_t f01Before[2] = {}, f01After[2] = {}, f01Control[2] = {};
				int init = readRegister(functions.f01.data, f01Before, sizeof(f01Before));
				if (init == 0)
					init = readRegister(functions.f01.control, f01Control, sizeof(f01Control));
				if (init == 0 && (f01Before[0] == 0x81 || f01Before[0] == 0)) {
					const uint8_t awake = (f01Control[0] & 0x78u) | 0x84u;
					init = writeRegister(functions.f01.control, awake);
					if (init == 0)
						init = writeRegister(functions.f01.control + 1, 0x7f);
					if (init == 0) {
						IOSleep(10);
						init = readRegister(functions.f01.control, f01Control, sizeof(f01Control));
					}
					if (init == 0)
						init = readRegister(functions.f01.data, f01After, sizeof(f01After));
				} else if (init == 0) {
					init = -8;
				}
				setProperty("ClearPadF01InitResult", static_cast<uint32_t>(init), 32);
				setProperty("ClearPadF01Before", f01Before[0], 32);
				setProperty("ClearPadF01After", f01After[0], 32);
				setProperty("ClearPadF01ControlAfter", f01Control[0], 32);
				setProperty("ClearPadF01IrqMaskAfter", f01Control[1], 32);
				// Use the same F12 reporting register as Sony's resume path.
				const uint16_t reportAddress = functions.f12.control + 7;
				uint8_t report[5] = {static_cast<uint8_t>(reportAddress)};
				int reportStatus = readRegister(reportAddress, report + 1, 4);
				if (reportStatus == 0) {
					setProperty("ClearPadReportBefore", report[3], 32);
					if (report[3] == 2) {
						report[3] = 0;
						reportStatus = qupWrRd(0x2c, report, sizeof(report), NULL, 0);
						IOSleep(10);
						if (reportStatus == 0)
							reportStatus = readRegister(reportAddress, report + 1, 4);
					}
					if (reportStatus == 0)
						setProperty("ClearPadReportAfter", report[3], 32);
				}
				setProperty("ClearPadReportStatus", static_cast<uint32_t>(reportStatus), 32);
				const uint16_t dataDescriptor = functions.f12.query + 7;
				uint8_t dataPresenceSize = 0, dataPresence[16] = {};
				int attentionStatus = readRegister(dataDescriptor, &dataPresenceSize, 1);
				if (attentionStatus == 0 && (dataPresenceSize < 3 || dataPresenceSize > sizeof(dataPresence)))
					attentionStatus = -4;
				if (attentionStatus == 0)
					attentionStatus = readRegister(dataDescriptor + 1, dataPresence, dataPresenceSize);
				if (attentionStatus == 0) {
					const unsigned start = dataPresence[0] ? 1 : 3;
					if (dataPresenceSize < start + 2 || !(dataPresence[start + 1] & 0x80)) {
						attentionStatus = -5;
					} else {
						unsigned offset = 0;
						for (unsigned index = 0; index < 15; ++index)
							offset += (dataPresence[start + index / 8] >> (index % 8)) & 1u;
						fClearPadAttention = functions.f12.data + offset;
						setProperty("ClearPadData15Address", fClearPadAttention, 32);
					}
				}
				setProperty("ClearPadData15Status", static_cast<uint32_t>(attentionStatus), 32);
				const uint16_t descriptor = functions.f12.query + 4;
				uint8_t size = 0, presence[16] = {};
				int controlStatus = readRegister(descriptor, &size, 1);
				if (controlStatus == 0 && (size < 4 || size > sizeof(presence)))
					controlStatus = -4;
				if (controlStatus == 0)
					controlStatus = readRegister(descriptor + 1, presence, size);
				if (controlStatus == 0) {
					const unsigned start = presence[0] ? 1 : 3;
					if (size < start + 3 || !(presence[start + 2] & 0x80)) {
						controlStatus = -5;
					} else {
						unsigned offset = 0;
						for (unsigned index = 0; index < 23; ++index)
							offset += (presence[start + index / 8] >> (index % 8)) & 1u;
						const uint16_t address = functions.f12.control + offset;
						uint8_t value[2] = {};
						controlStatus = readRegister(address, value, sizeof(value));
						if (controlStatus == 0) {
							setProperty("ClearPadControl23Address", address, 32);
							setProperty("ClearPadControl23Objects", value[0], 32);
							setProperty("ClearPadControl23Slots", value[1], 32);
						}
					}
				}
				setProperty("ClearPadControl23Status", static_cast<uint32_t>(controlStatus), 32);
				// Verify the function descriptor before issuing the Sony resume command.
				uint8_t f54[6] = {};
				int calibration = readRegister(0x01e9, f54, sizeof(f54));
				if (calibration == 0 && (f54[5] != 0x54 || f54[1] != 0x3f))
					calibration = -5;
				uint8_t command = 0;
				if (calibration == 0)
					calibration = readRegister(0x013f, &command, 1);
				if (calibration == 0 && command != 0)
					calibration = -6;
				if (calibration == 0) {
					const uint8_t request[] = {0x3f, 0x02};
					calibration = qupWrRd(0x2c, request, sizeof(request), NULL, 0);
				}
				if (calibration == 0) {
					for (unsigned attempt = 0; attempt < 100; ++attempt) {
						IOSleep(10);
						calibration = readRegister(0x013f, &command, 1);
						if (calibration != 0 || !(command & 2))
							break;
					}
					if (calibration == 0 && (command & 2))
						calibration = -7;
				}
				setProperty("ClearPadCalibrationStatus", static_cast<uint32_t>(calibration), 32);
				const uint8_t pageZero[] = {0xff, 0};
				qupWrRd(0x2c, pageZero, sizeof(pageZero), NULL, 0);
			}
			wr(fTlmm, OP2_TLMM_CFG(27), sda);
			wr(fTlmm, OP2_TLMM_CFG(28), scl);
		}
		wr(fGcc, qup6Clock, core);
		wr(fGcc, OP2_GCC_BLSP1_AHB_CBCR, ahb);
	}
	setProperty("ClearPadProbeStatus", static_cast<uint32_t>(status), 32);
	registerService();
	return true;
#else
	fQup = (volatile uint32_t *)ml_io_map(OP2_QUP2_PHYS, OP2_QUP2_SIZE);
	fGcc = (volatile uint32_t *)ml_io_map(OP2_GCC_PHYS, OP2_GCC_SIZE);
	fTlmm = (volatile uint32_t *)ml_io_map(OP2_TLMM_PHYS, OP2_TLMM_SIZE);
	if (fQup == NULL || fGcc == NULL || fTlmm == NULL) {
		IOLog("OP2I2C: mapping failed\n");
		return false;
	}

	/* ATTN gpio96 level before touching anything (1 = idle/powered?) */
	uint32_t attn = rd(fTlmm, OP2_TLMM_INOUT(96));
	IOLog("OP2I2C: TLMM gpio96 ATTN level=%u (INOUT=0x%x)\n",
	    attn & 1, attn);

	/* 1v8 enable gpio74 -> output HIGH (OP2 driver: tpd_hw_pwron).
	 * Powers the ATTN pull-up (and touch IO rail switch). */
	uint32_t c74 = rd(fTlmm, OP2_TLMM_CFG(74));
	uint32_t io74 = rd(fTlmm, OP2_TLMM_INOUT(74));
	wr(fTlmm, OP2_TLMM_CFG(74), c74 | (1U << 9)); /* DIR=output */
	wr(fTlmm, OP2_TLMM_INOUT(74), io74 | (1U << 1)); /* OUT=1 */
	IOSleep(10);
	uint32_t attn2 = rd(fTlmm, OP2_TLMM_INOUT(96)) & 1;
	IOLog("OP2I2C: gpio74 1v8 CFG %08x->%08x IO %08x->%08x; reset31 CFG=%08x IO=%08x; ATTN now=%u\n",
	    c74, rd(fTlmm, OP2_TLMM_CFG(74)), io74, rd(fTlmm, OP2_TLMM_INOUT(74)),
	    rd(fTlmm, OP2_TLMM_CFG(31)), rd(fTlmm, OP2_TLMM_INOUT(31)), attn2);

	/* Hardware Chin Home Button (FPC1150 fingerprint sensor):
	 * GPIO 41: 1.8V power rail enable -> output HIGH
	 * GPIO 89: sensor reset -> output HIGH
	 * GPIO 90: touch IRQ -> input */
	uint32_t c41 = rd(fTlmm, OP2_TLMM_CFG(41));
	wr(fTlmm, OP2_TLMM_CFG(41), c41 | (1U << 9)); /* DIR=output */
	wr(fTlmm, OP2_TLMM_INOUT(41), rd(fTlmm, OP2_TLMM_INOUT(41)) | (1U << 1)); /* OUT=1 */

	uint32_t c89 = rd(fTlmm, OP2_TLMM_CFG(89));
	wr(fTlmm, OP2_TLMM_CFG(89), c89 | (1U << 9)); /* DIR=output */
	wr(fTlmm, OP2_TLMM_INOUT(89), rd(fTlmm, OP2_TLMM_INOUT(89)) | (1U << 1)); /* OUT=1 */

	uint32_t c90 = rd(fTlmm, OP2_TLMM_CFG(90));
	wr(fTlmm, OP2_TLMM_CFG(90), c90 & ~(1U << 9)); /* DIR=input */
	IOLog("OP2I2C: Chin Home Button (GPIO 90) initialized: CFG=%08x IO=%08x\n",
	    rd(fTlmm, OP2_TLMM_CFG(90)), rd(fTlmm, OP2_TLMM_INOUT(90)));

	/* I2C pins 6/7: keep aboot's proven-good CFG (0x2cc: func3, 8mA).
	 * Do NOT rewrite drive strength: TWRP touch works with this value. */
	uint32_t c6 = rd(fTlmm, OP2_TLMM_CFG(6));
	uint32_t c7 = rd(fTlmm, OP2_TLMM_CFG(7));
	IOLog("OP2I2C: gpio6/7 CFG %08x/%08x (left as-is)\n", c6, c7);

	/* RCG state (expect 0 = XO/19.2MHz); clocks on */
	IOLog("OP2I2C: QUP2 RCG CFG=0x%x CMD=0x%x\n",
	    rd(fGcc, OP2_GCC_BLSP1_QUP2_I2C_CFG_RCGR),
	    rd(fGcc, OP2_GCC_BLSP1_QUP2_I2C_CMD_RCGR));
	if (!gccBranchOn(OP2_GCC_BLSP1_AHB_CBCR)) {
		return false;
	}
	if (!gccBranchOn(OP2_GCC_BLSP1_QUP2_I2C_CBCR)) {
		return false;
	}

	/* QUP sanity: IO_MODE fifo sizes, reset, state */
	uint32_t iom = rd(fQup, kQupIoMode);
	IOLog("OP2I2C: QUP IO_MODE=0x%x STATE=0x%x\n", iom, rd(fQup, kQupState));
	qupReset();
	IOLog("OP2I2C: QUP post-reset STATE=0x%x\n", rd(fQup, kQupState));

	synaProbe();
	synaInit();

	thread_t th = THREAD_NULL;
	kern_return_t kr = kernel_thread_start(OP2I2C::pollThread, this, &th);
	IOLog("OP2I2C: poll thread spawn kr=%d\n", kr);
	if (th != THREAD_NULL) {
		thread_deallocate(th);
	}

	registerService();
	IOLog("OP2I2C: started\n");
	return true;
#endif
}

#endif /* ARM64_BOARD_CONFIG_MSM8994 */




