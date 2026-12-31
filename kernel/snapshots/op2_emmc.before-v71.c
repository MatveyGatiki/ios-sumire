/*
 * OnePlus 2 (MSM8994) Internal eMMC 5.0 / SDHCI Persistent Storage Controller
 * Darwin/XNU Block Device Driver
 *
 * Conditional Read/Write Capability:
 * - Boot argument 'emmcrw=1' or 'rootrw=1' enables write operations.
 * - Defaults to strict read-only safety mode if flags are absent to prevent
 *   accidental partition corruption during early bring-up.
 * - Features hardware CMD12 abort recovery, DAT0 busy line status polling,
 *   and automatic 3x retries on CRC or timeout faults.
 */
#if defined(ARM64_BOARD_CONFIG_MSM8994)
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <miscfs/devfs/devfs.h>
#include <kern/locks.h>
#include <kern/clock.h>
#include <vm/pmap.h>
#include <vm/vm_kern.h>
#include <pexpert/pexpert.h>
#include <pexpert/device_tree.h>
#include <libkern/libkern.h>

int op2_emmc_rootdev(dev_t *dev);
extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern uint64_t ml_get_timebase(void);

#define SDHC_REG_BASE    0xf9824900UL
#define SDHC_CORE_BASE   0xf9824000UL
#define TLMM_SDC1_CTL_REG 0xfd512044UL

/* Core MSM SDCC Registers */
#define CORE_POWER            0x00
#define CORE_SW_RST           (1 << 7)
#define CORE_MCI_VERSION      0x50
#define CORE_HC_MODE          0x78
#define HC_MODE_EN            (1 << 0)
#define FF_CLK_SW_RST_DIS     (1 << 13)
#define CORE_PWRCTL_STATUS    0xDC
#define CORE_PWRCTL_CLEAR     0xE4
#define CORE_PWRCTL_CTL       0xE8
#define CORE_PWRCTL_BUS_ON    (1 << 1)
#define CORE_PWRCTL_BUS_OFF   (1 << 0)
#define CORE_PWRCTL_IO_LOW    (1 << 2)
#define CORE_PWRCTL_IO_HIGH   (1 << 3)
#define CORE_PWRCTL_BUS_SUCCESS (1 << 0)
#define CORE_PWRCTL_IO_SUCCESS  (1 << 2)

#define CORE_DLL_CONFIG       0x100
#define CORE_DLL_PDN          (1 << 29)
#define CORE_DLL_RST          (1 << 30)

#define CORE_VENDOR_SPEC      0x10C
#define CORE_CLK_PWRSAVE      (1 << 1)
#define CORE_HC_MCLK_SEL_DFLT (2 << 8)
#define CORE_HC_MCLK_SEL_MASK (3 << 8)
#define CORE_IO_PAD_PWR_SWITCH_EN (1 << 15)
#define CORE_IO_PAD_PWR_SWITCH (1 << 16)
#define CORE_HC_SELECT_IN_EN  (1 << 18)
#define CORE_HC_SELECT_IN_MASK (7 << 19)

/* Standard SDHCI Registers */
#define SDHCI_BLOCK_SIZE      0x04
#define SDHCI_BLOCK_COUNT     0x06
#define SDHCI_ARGUMENT        0x08
#define SDHCI_TRANSFER_MODE   0x0C
#define SDHCI_COMMAND         0x0E
#define SDHCI_RESPONSE        0x10
#define SDHCI_BUFFER          0x20
#define SDHCI_PRESENT_STATE   0x24
#define SDHCI_HOST_CONTROL    0x28
#define  SDHCI_CTRL_4BITBUS   (1 << 1)
#define  SDHCI_CTRL_8BITBUS   (1 << 5)
#define SDHCI_POWER_CONTROL   0x29
#define SDHCI_CLOCK_CONTROL   0x2C
#define SDHCI_TIMEOUT_CONTROL 0x2E
#define SDHCI_SOFTWARE_RESET  0x2F
#define  SDHCI_RESET_CMD      0x02
#define  SDHCI_RESET_DATA     0x04
#define SDHCI_INT_STATUS      0x30
#define SDHCI_INT_ENABLE      0x34
#define SDHCI_SIGNAL_ENABLE   0x38
#define SDHCI_HOST_CONTROL2   0x3E
#define SDHCI_HOST_VERSION    0xFE

/* Present State bits */
#define SDHCI_CMD_INHIBIT     (1u << 0)
#define SDHCI_DATA_INHIBIT    (1u << 1)
#define SDHCI_BUFFER_WRITE_EN (1u << 10)
#define SDHCI_BUFFER_READ_EN  (1u << 11)
#define SDHCI_DAT0_LEVEL      (1u << 20) /* PRESENT_STATE DAT[0] line level */

/* Transfer Mode bits */
#define SDHCI_TRNS_BLK_CNT_EN (1u << 1)
#define SDHCI_TRNS_READ       (1u << 4)

/* Command flags */
#define SDHCI_CMD_RESP_NONE       0x00
#define SDHCI_CMD_RESP_LONG       0x01
#define SDHCI_CMD_RESP_SHORT      0x02
#define SDHCI_CMD_RESP_SHORT_BUSY 0x03
#define SDHCI_CMD_CRC_CHECK       (1u << 3)
#define SDHCI_CMD_INDEX_CHECK     (1u << 4)
#define SDHCI_CMD_DATA_PRESENT    (1u << 5)

/* Interrupt Status bits */
#define SDHCI_INT_RESPONSE    (1u << 0)
#define SDHCI_INT_DATA_END    (1u << 1)
#define SDHCI_INT_SPACE_AVAIL (1u << 4)
#define SDHCI_INT_DATA_AVAIL  (1u << 5)
#define SDHCI_INT_ERROR       (1u << 15)

#define EMMC_SECTOR_SIZE      512u

struct gpt_header {
	uint64_t signature;           /* "EFI PART" */
	uint32_t revision;
	uint32_t header_size;
	uint32_t header_crc32;
	uint32_t reserved;
	uint64_t my_lba;
	uint64_t alternate_lba;
	uint64_t first_usable_lba;
	uint64_t last_usable_lba;
	uint8_t  disk_guid[16];
	uint64_t partition_entry_lba;
	uint32_t num_partition_entries;
	uint32_t sizeof_partition_entry;
	uint32_t partition_entry_array_crc32;
} __attribute__((packed));

struct gpt_entry {
	uint8_t  type_guid[16];
	uint8_t  unique_guid[16];
	uint64_t starting_lba;
	uint64_t ending_lba;
	uint64_t attributes;
	uint16_t partition_name[36];
} __attribute__((packed));

struct op2_emmc_info {
	vm_offset_t regs;
	vm_offset_t core_regs;
	uint64_t first_block;
	uint64_t nblocks;
	uint32_t secsize;
	int bmajor;
	int cmajor;
	dev_t bdev;
	bool ready;
};

static struct op2_emmc_info op2_emmc;
static uint8_t op2_sector_buf[EMMC_SECTOR_SIZE] __attribute__((aligned(64)));

static lck_grp_t *op2_emmc_grp = NULL;
static lck_mtx_t *op2_emmc_lock = NULL;
static int op2_emmc_in_recovery = 0; /* card-side abort recursion guard */
static uint64_t op2_emmc_recoveries = 0;
static int op2_emmc_dat0_wait(void);
static void op2_emmc_card_abort(void);

static inline uint32_t sdhc_rd32(uint32_t off)
{
	return *(volatile uint32_t *)(op2_emmc.regs + off);
}

static inline void sdhc_wr32(uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(op2_emmc.regs + off) = val;
}

static inline uint16_t sdhc_rd16(uint32_t off)
{
	return *(volatile uint16_t *)(op2_emmc.regs + off);
}

static inline void sdhc_wr16(uint32_t off, uint16_t val)
{
	*(volatile uint16_t *)(op2_emmc.regs + off) = val;
}

static inline uint8_t sdhc_rd8(uint32_t off)
{
	return *(volatile uint8_t *)(op2_emmc.regs + off);
}

static inline void sdhc_wr8(uint32_t off, uint8_t val)
{
	*(volatile uint8_t *)(op2_emmc.regs + off) = val;
}

static inline uint32_t __unused sdhc_core_rd32(uint32_t off)
{
	return *(volatile uint32_t *)(op2_emmc.core_regs + off);
}

static inline void __unused sdhc_core_wr32(uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(op2_emmc.core_regs + off) = val;
}

static void sdhc_set_clock(uint32_t freq_hz)
{
	uint16_t clk = sdhc_rd16(SDHCI_CLOCK_CONTROL);
	sdhc_wr16(SDHCI_CLOCK_CONTROL, clk & ~0x0004);

	uint32_t base_clk = 200000000;
	uint32_t div = base_clk / (2 * freq_hz);
	if (div > 0x3FF) div = 0x3FF;
	if (div == 0) div = 1;

	uint16_t clk_val = ((div & 0xFF) << 8) | (((div >> 8) & 0x3) << 6);
	sdhc_wr16(SDHCI_CLOCK_CONTROL, clk_val | 0x0001);

	uint64_t start = ml_get_timebase();
	while (!(sdhc_rd16(SDHCI_CLOCK_CONTROL) & 0x0002)) {
		if (ml_get_timebase() - start > 50000ULL * 192ULL / 10ULL)
			break;
		__asm__ volatile("isb");
	}

	sdhc_wr16(SDHCI_CLOCK_CONTROL, clk_val | 0x0001 | 0x0004);
	delay(10000);
}

#if defined(ARM64_BOARD_SUMIRE)
static bool sumire_emmc_probe_clock;

static int sumire_sdhc_clock(bool fast)
{
	/* GCC SDCC1 RCG: 19.2 MHz XO / 12 * 1/4 = 400 kHz. */
	volatile uint32_t *gcc = (volatile uint32_t *)ml_io_map(0xfc400000, 0x1000);
	if (!gcc)
		return ENXIO;

	volatile uint32_t *rcg = gcc + 0x4d0 / sizeof(uint32_t);
	enum { command, config, m, n, d };
	const uint32_t cfg_mask = (1u << 20) | (3u << 12) | (7u << 8) | 31u;
	const uint32_t old_cfg = rcg[config];

	sdhc_wr16(SDHCI_CLOCK_CONTROL, 0);
	rcg[m] = (rcg[m] & ~0xffu) | 1u;
	rcg[n] = (rcg[n] & ~0xffu) | (fast ? 0xfeu : 0xfcu);
	rcg[d] = (rcg[d] & ~0xffu) | (fast ? 0xfdu : 0xfbu);
	rcg[config] = (old_cfg & ~cfg_mask) | (2u << 12) | (fast ? (1u << 8) | 29u : 23u);
	__asm__ volatile("dmb sy" ::: "memory");
	rcg[command] |= 1u;
	const uint64_t start = ml_get_timebase();
	while (rcg[command] & 1u) {
		if (ml_get_timebase() - start >= 19200) {
			printf("Sumire eMMC: SDCC1 clock update timed out\n");
			return ETIMEDOUT;
		}
	}
	printf("Sumire eMMC: SDCC1 RCG cfg 0x%x -> 0x%x M/N/D=%x/%x/%x\n",
	    old_cfg, rcg[config], rcg[m], rcg[n], rcg[d]);

	/* SDHCI divider zero passes the upstream clock directly. */
	sdhc_wr16(SDHCI_CLOCK_CONTROL, 1);
	const uint64_t stable_start = ml_get_timebase();
	while (!(sdhc_rd16(SDHCI_CLOCK_CONTROL) & 2u)) {
		if (ml_get_timebase() - stable_start >= 192000) {
			printf("Sumire eMMC: identification clock did not stabilize\n");
			return ETIMEDOUT;
		}
	}
	sdhc_wr16(SDHCI_CLOCK_CONTROL, 5);
	delay(10000);
	printf("Sumire eMMC: SDHCI identification clock register 0x%x\n",
	    sdhc_rd16(SDHCI_CLOCK_CONTROL));
	return 0;
}
#endif

static int sdhc_send_cmd(uint16_t opcode, uint32_t arg, uint16_t flags, uint32_t *resp0)
{
#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock)
		delay(100); /* 40 SDCLK cycles at 400 kHz between requests. */
#endif
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 500000ULL * 192ULL / 10ULL; /* 500ms: cover GC spikes */
	while (sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_CMD_INHIBIT) {
		if (ml_get_timebase() - start >= ticks) {
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD);
			delay(1000);
			return -1;
		}
		__asm__ volatile("isb");
	}

	if ((flags & SDHCI_CMD_DATA_PRESENT) || ((flags & 3u) == SDHCI_CMD_RESP_SHORT_BUSY)) {
		start = ml_get_timebase();
		while (sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_DATA_INHIBIT) {
			if (ml_get_timebase() - start >= ticks) {
				sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_DATA);
				delay(1000);
				/* OP2: card-side recovery (loop-10: -2 is a wedged
				 * card, not media; controller reset alone never
				 * clears it). */
				op2_emmc_card_abort();
				return -2;
			}
			__asm__ volatile("isb");
		}
	}

	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);

#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		(void)sdhc_rd32(SDHCI_INT_STATUS);
		sdhc_wr32(SDHCI_INT_ENABLE, 0x01ff003fu);
	}
#endif
	sdhc_wr32(SDHCI_ARGUMENT, arg);

	uint16_t cmd_val = ((opcode & 0x3F) << 8) | (flags & 0xFF);
#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock)
		(void)sdhc_rd32(SDHCI_ARGUMENT);
#endif
	sdhc_wr16(SDHCI_COMMAND, cmd_val);

	start = ml_get_timebase();
	ticks = 100000ULL * 192ULL / 10ULL;
	uint32_t is = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_RESPONSE | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}


#if defined(ARM64_BOARD_SUMIRE)
	if (opcode == 3 || opcode == 7 || opcode == 9 ||
        (opcode == 13 && (!op2_emmc.ready || (is & SDHCI_INT_ERROR))))
		printf("Sumire eMMC: CMD%u flags=%02x int=%08x RSP0=%08x present=%08x mask=%08x\n",
		    opcode, flags, is, sdhc_rd32(SDHCI_RESPONSE), sdhc_rd32(SDHCI_PRESENT_STATE),
		    sdhc_rd32(SDHCI_INT_ENABLE));
#endif
	if (is & SDHCI_INT_ERROR) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD);
		uint64_t t = ml_get_timebase();
		while ((sdhc_rd8(SDHCI_SOFTWARE_RESET) & SDHCI_RESET_CMD) &&
		       (ml_get_timebase() - t < 10000ULL * 192ULL / 10ULL)) {
			__asm__ volatile("isb");
		}
		return -3;
	}
	if (!(is & SDHCI_INT_RESPONSE)) {
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD);
		uint64_t t = ml_get_timebase();
		while ((sdhc_rd8(SDHCI_SOFTWARE_RESET) & SDHCI_RESET_CMD) &&
		       (ml_get_timebase() - t < 10000ULL * 192ULL / 10ULL)) {
			__asm__ volatile("isb");
		}
		return -4;
	}

	if (resp0) {
		*resp0 = sdhc_rd32(SDHCI_RESPONSE);
	}

	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);
	return 0;
}

static int sdhc_init_card(void)
{
	uint32_t status = 0;

#if defined(ARM64_BOARD_SUMIRE)
	/* Commands and PIO poll INT_STATUS. Enable status latching on
	 * bootloader handoff and leave interrupt signal delivery disabled. */
	const uint32_t old_mask = sdhc_rd32(SDHCI_INT_ENABLE);
	sdhc_wr32(SDHCI_SIGNAL_ENABLE, 0);
	sdhc_wr32(SDHCI_INT_ENABLE, 0x01ff003fu);
	printf("Sumire eMMC: SDHCI status mask 0x%x -> 0x%x\n",
	    old_mask, sdhc_rd32(SDHCI_INT_ENABLE));
#endif


	/* Verify if card is already in TRAN state (RCA = 1).
	 * NOTE (loop-14): XNU must NOT blindly re-init here: CMD0(0xF0F0F0F0)
	 * from the shim-established TRAN state wedges the card (CMD2 fails,
	 * no root, panic). Inherit shim state; mid-run wedges are handled by
	 * the CMD12 card-side recovery in sdhc_send_cmd instead. */
	int ret = sdhc_send_cmd(13, 0x00010000,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT,
	    &status);
#if defined(ARM64_BOARD_SUMIRE)
	printf("Sumire eMMC: handoff CMD13 rc=%d R1=%08x\n", ret, status);
#endif
	if (ret == 0 && (((status >> 9) & 0xF) == 4)) {
		return 0;
	}

#if defined(ARM64_BOARD_SUMIRE)
	const uint32_t old_mode = sdhc_core_rd32(CORE_HC_MODE);
	sdhc_core_wr32(CORE_HC_MODE, 0);
	__asm__ volatile("dmb sy" ::: "memory");
	sdhc_core_wr32(CORE_POWER, sdhc_core_rd32(CORE_POWER) | CORE_SW_RST);
	__asm__ volatile("dmb sy" ::: "memory");
	const uint64_t reset_start = ml_get_timebase();
	while (sdhc_core_rd32(CORE_POWER) & CORE_SW_RST) {
		if (ml_get_timebase() - reset_start >= 96000) {
			sdhc_core_wr32(CORE_HC_MODE, old_mode);
			printf("Sumire eMMC: SDCC core reset timed out\n");
			return ETIMEDOUT;
		}
	}
	sdhc_core_wr32(CORE_HC_MODE, HC_MODE_EN | FF_CLK_SW_RST_DIS);
	__asm__ volatile("dmb sy" ::: "memory");
	printf("Sumire eMMC: SDCC HC mode 0x%x -> 0x%x\n",
	    old_mode, sdhc_core_rd32(CORE_HC_MODE));
	sdhc_wr32(SDHCI_SIGNAL_ENABLE, 0);
	sdhc_wr32(SDHCI_INT_ENABLE, 0x01ff003fu);
#endif

	sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
	delay(1000);
	/* Data timeout: reset default 0x0 = 2^13 SDCLKs (328us @25MHz) is
	 * shorter than eMMC latency spikes (GC/refresh), causing spurious
	 * DATA TIMEOUT errors. Max 0xE = 2^27 clocks (~5.4s @25MHz). */
	sdhc_wr8(SDHCI_TIMEOUT_CONTROL, 0x0E);
	sdhc_wr16(SDHCI_HOST_CONTROL2, 0);
	sdhc_wr8(SDHCI_HOST_CONTROL, 0);
#if defined(ARM64_BOARD_SUMIRE)
	/* Match the legacy clock setup used by the MSM8994 shim. */
	const uint32_t vendor = sdhc_rd32(CORE_VENDOR_SPEC);
	const uint32_t dll = sdhc_rd32(CORE_DLL_CONFIG);
	sdhc_wr32(CORE_VENDOR_SPEC,
	    (vendor & ~(CORE_CLK_PWRSAVE | CORE_HC_MCLK_SEL_MASK |
	    CORE_HC_SELECT_IN_EN | CORE_HC_SELECT_IN_MASK)) | CORE_HC_MCLK_SEL_DFLT);
	sdhc_wr32(CORE_DLL_CONFIG, dll | CORE_DLL_RST | CORE_DLL_PDN);
	__asm__ volatile("dmb sy" ::: "memory");
	printf("Sumire eMMC: vendor 0x%x -> 0x%x DLL 0x%x -> 0x%x\n",
	    vendor, sdhc_rd32(CORE_VENDOR_SPEC), dll, sdhc_rd32(CORE_DLL_CONFIG));
#endif
#if defined(ARM64_BOARD_SUMIRE)
	const uint8_t old_power = sdhc_rd8(SDHCI_POWER_CONTROL);
	sdhc_wr8(SDHCI_POWER_CONTROL, 0x0b);
	delay(10000);

	const uint32_t pending = sdhc_core_rd32(CORE_PWRCTL_STATUS);
	const uint32_t bus = pending & (CORE_PWRCTL_BUS_ON | CORE_PWRCTL_BUS_OFF);
	const uint32_t io = pending & (CORE_PWRCTL_IO_HIGH | CORE_PWRCTL_IO_LOW);
	if (bus || io) {
		sdhc_core_wr32(CORE_PWRCTL_CLEAR, bus | io);
		uint32_t ack = sdhc_core_rd32(CORE_PWRCTL_CTL);
		if (bus)
			ack |= CORE_PWRCTL_BUS_SUCCESS;
		if (io)
			ack |= CORE_PWRCTL_IO_SUCCESS;
		sdhc_core_wr32(CORE_PWRCTL_CTL, ack);
		__asm__ volatile("dmb sy" ::: "memory");
	}
	printf("Sumire eMMC: power 0x%x -> 0x%x PWRCTL status 0x%x -> 0x%x\n",
	    old_power, sdhc_rd8(SDHCI_POWER_CONTROL), pending,
	    sdhc_core_rd32(CORE_PWRCTL_STATUS));
#endif
#if defined(ARM64_BOARD_SUMIRE)
	/* MSM8994 pinctrl: apply the stock active SDC1 pad settings. */
	volatile uint32_t *tlmm = (volatile uint32_t *)ml_io_map(0xfd512000, 0x1000);
	if (!tlmm)
		return ENXIO;

	volatile uint32_t *pad = tlmm + 0x44 / sizeof(uint32_t);
	const uint32_t pad_mask = (3u << 15) | (3u << 13) | (3u << 11) |
	    (3u << 9) | (7u << 6) | (7u << 3) | 7u;
	const uint32_t active_pads = (1u << 15) | (3u << 11) |
	    (3u << 9) | (7u << 6) | (3u << 3) | 3u;
	const uint32_t old_pads = *pad;
	*pad = (old_pads & ~pad_mask) | active_pads;
	__asm__ volatile("dmb sy" ::: "memory");
	printf("Sumire eMMC: SDC1 pads 0x%x -> 0x%x\n", old_pads, *pad);
	int probe = 0;
	sumire_emmc_probe_clock =
	    PE_parse_boot_argn("sumire_emmc_probe", &probe, sizeof(probe)) && probe == 1;
	if (sumire_emmc_probe_clock) {
		ret = sumire_sdhc_clock(false);
		if (ret != 0)
			return ret;
	} else {
		sdhc_set_clock(200000);
	}
#else
	sdhc_set_clock(400000);
#endif

#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		for (unsigned attempt = 0; attempt < 3; attempt++) {
			if (attempt == 1) {
				/* Select the pad mode for the fixed 1.8 V Xperia VCCQ. */
				sdhc_wr16(SDHCI_CLOCK_CONTROL, 1);
				sdhc_wr32(CORE_VENDOR_SPEC, sdhc_rd32(CORE_VENDOR_SPEC) |
				    CORE_IO_PAD_PWR_SWITCH_EN | CORE_IO_PAD_PWR_SWITCH);
				(void)sdhc_rd32(CORE_VENDOR_SPEC);
				sdhc_wr16(SDHCI_CLOCK_CONTROL, 5);
				delay(10000);
			}
			printf("Sumire eMMC: attempt=%u vendor=%x power=%x pwrctl=%x/%x HC=%x\n",
			    attempt, sdhc_rd32(CORE_VENDOR_SPEC), sdhc_rd8(SDHCI_POWER_CONTROL),
			    sdhc_core_rd32(CORE_PWRCTL_STATUS), sdhc_core_rd32(CORE_PWRCTL_CTL),
			    sdhc_core_rd32(CORE_HC_MODE));
			if (attempt < 2) {
				ret = sdhc_send_cmd(0, 0xf0f0f0f0, SDHCI_CMD_RESP_NONE, NULL);
				printf("Sumire eMMC: CMD0 pre-idle rc=%d\n", ret);
				delay(5000);
			}
			ret = sdhc_send_cmd(0, 0, SDHCI_CMD_RESP_NONE, NULL);
			printf("Sumire eMMC: CMD0 idle rc=%d\n", ret);
			if (ret != 0)
				continue;
			delay(10000);

			uint32_t ocr = 0;
			ret = sdhc_send_cmd(1, 0, SDHCI_CMD_RESP_SHORT, &ocr);
			printf("Sumire eMMC: CMD1 probe rc=%d OCR=%08x\n", ret, ocr);
			if (ret != 0 || (attempt == 2 && !(ocr & 0x80))) {
				ret = ENXIO;
				continue;
			}
			const uint32_t arg = attempt < 2 ? 0x40ff8080 : 0x40000080;
			unsigned poll;
			for (poll = 0; poll < 100; poll++) {
				ret = sdhc_send_cmd(1, arg, SDHCI_CMD_RESP_SHORT, &ocr);
				if (ret == 0 && (ocr & 0x80000000))
					break;
				delay(10000);
			}
			printf("Sumire eMMC: CMD1 arg=%08x OCR=%08x rc=%d poll=%u\n",
			    arg, ocr, ret, poll);
			if (poll == 100 || !(ocr & 0x40000000)) {
				ret = ENXIO;
				continue;
			}
			ret = sdhc_send_cmd(2, 0, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, NULL);
			if (ret == 0) {
				const uint32_t r0 = sdhc_rd32(SDHCI_RESPONSE);
				const uint32_t r1 = sdhc_rd32(SDHCI_RESPONSE + 4);
				const uint32_t r2 = sdhc_rd32(SDHCI_RESPONSE + 8);
				const uint32_t r3 = sdhc_rd32(SDHCI_RESPONSE + 12);
				printf("Sumire eMMC: CID=%08x%08x%08x%08x\n",
				    (r3 << 8) | (r2 >> 24), (r2 << 8) | (r1 >> 24),
				    (r1 << 8) | (r0 >> 24), r0 << 8);
				break;
			}
		}
		if (ret != 0)
			return ret;
	} else
#endif
	{
		/* CMD0: Pre-Idle and Idle reset */
		sdhc_send_cmd(0, 0xF0F0F0F0, SDHCI_CMD_RESP_NONE, 0);
		delay(5000);
		sdhc_send_cmd(0, 0x00000000, SDHCI_CMD_RESP_NONE, 0);
		delay(10000);

		/* CMD1: SEND_OP_COND */
		uint32_t ocr = 0;
		ret = sdhc_send_cmd(1, 0x00000000, SDHCI_CMD_RESP_SHORT, &ocr);
		if (ret != 0) {
			printf("Sumire eMMC: CMD1 rc=%d present=0x%x clock=0x%x int=0x%x\n",
			    ret, sdhc_rd32(SDHCI_PRESENT_STATE), sdhc_rd16(SDHCI_CLOCK_CONTROL),
			    sdhc_rd32(SDHCI_INT_STATUS));
			return -1;
		}

		int ocr_ready = 0;

		for (int i = 0; i < 100; i++) {
			ret = sdhc_send_cmd(1, 0x40FF8080, SDHCI_CMD_RESP_SHORT, &ocr);
			if (ret == 0 && (ocr & 0x80000000)) {
				ocr_ready = 1;
				break;
			}
			delay(10000);
		}
		if (!ocr_ready) return -2;

		/* CMD2: ALL_SEND_CID */
		ret = sdhc_send_cmd(2, 0, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, 0);
		if (ret != 0) return -3;
	}

	/* CMD3: SET_RELATIVE_ADDR */
	ret = sdhc_send_cmd(3, 0x00010000,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT,
	    &status);
	if (ret != 0) return -4;

#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		const uint16_t r1 = SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK |
		    SDHCI_CMD_RESP_SHORT;
		const uint32_t rca = 0x00010000;
		if (status & 0xfdffe008u)
			return EIO;
		/* This probe already established sector addressing from OCR.
		 * Report CSD failure and require valid card status before CMD7. */
		const int csd = sdhc_send_cmd(9, rca, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, NULL);
		printf("Sumire eMMC: CMD9 rc=%d\n", csd);
		ret = sdhc_send_cmd(13, rca, r1, &status);
		if (ret != 0)
			ret = sdhc_send_cmd(13, rca, r1, &status);
		if (ret != 0)
			return ret;
		if ((status & 0xfdffe008u) || ((status >> 9) & 15u) != 3)
			return EIO;

		const int select = sdhc_send_cmd(7, rca,
		    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT_BUSY, &status);
		if (select == 0 && (status & 0xfdffe008u))
			return EIO;
		if (op2_emmc_dat0_wait() != 0)
			return ETIMEDOUT;
		ret = sdhc_send_cmd(13, rca, r1, &status);
		if (ret != 0 || (status & 0xfdffe008u))
			return EIO;
		/* A valid TRAN status confirms selection even if the controller
		 * reported an error during CMD7. If still in STBY, handle busy
		 * in software while retaining response index and CRC checks. */
		if (select != 0 && ((status >> 9) & 15u) == 3) {
			ret = sdhc_send_cmd(7, rca, r1, &status);
			if (ret != 0 || (status & 0xfdffe008u))
				return EIO;
			if (op2_emmc_dat0_wait() != 0)
				return ETIMEDOUT;
			ret = sdhc_send_cmd(13, rca, r1, &status);
		}
		return ret == 0 && (status & 0xfdffe008u) == 0 &&
		    (status & 0x1f00u) == 0x900u ? 0 : EIO;
	}
#endif
	/* CMD7: SELECT_CARD */
	ret = sdhc_send_cmd(7, 0x00010000,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT_BUSY,
	    &status);
	if (ret != 0) return -5;

	/* CMD6: SWITCH to 8-bit bus */
	sdhc_send_cmd(6, 0x03B70200,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT_BUSY,
	    &status);
	sdhc_wr8(SDHCI_HOST_CONTROL, SDHCI_CTRL_8BITBUS);
	delay(1000);

	/* Switch to 25 MHz */
#if defined(ARM64_BOARD_SUMIRE)
	if (!sumire_emmc_probe_clock)
#endif
		sdhc_set_clock(25000000);


	/* CMD16: SET_BLOCKLEN to 512 */
	sdhc_send_cmd(16, 512,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT,
	    &status);

	return 0;
}

/* Wait for DAT0 high (card not busy after R1b); 5s. Returns 0 if ready. */
static int
op2_emmc_dat0_wait(void)
{
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 5000000ULL * 192ULL / 10ULL;
	while (!(sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_DAT0_LEVEL)) {
		if (ml_get_timebase() - start >= ticks) {
			return -1;
		}
		__asm__ volatile("isb");
	}
	return 0;
}

/* Abort any card-side open transfer (CMD12) and re-check state (CMD13).
 * Guarded: recovery commands that wedge return without recursing. */
static void
op2_emmc_card_abort(void)
{
	uint32_t st = 0;
	if (op2_emmc_in_recovery) {
		return;
	}
	op2_emmc_in_recovery = 1;
	sdhc_send_cmd(12, 0,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK |
	    SDHCI_CMD_RESP_SHORT_BUSY, &st);
	delay(2000);
	sdhc_send_cmd(13, 0x00010000,
	    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK |
	    SDHCI_CMD_RESP_SHORT, &st);
	op2_emmc_recoveries++;
	op2_emmc_in_recovery = 0;
}

static int sdhc_read_pio_block(uint16_t opcode, uint32_t argument, uint8_t *buf)
{
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 500000ULL * 192ULL / 10ULL;

	if (op2_emmc_dat0_wait() != 0) {
		op2_emmc_card_abort();
		return -1;
	}
	while (sdhc_rd32(SDHCI_PRESENT_STATE) & (SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT)) {
		if (ml_get_timebase() - start >= ticks) {
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
			op2_emmc_card_abort();
			return -1;
		}
		__asm__ volatile("isb");
	}

	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	sdhc_wr16(SDHCI_BLOCK_SIZE, 512);
	sdhc_wr16(SDHCI_BLOCK_COUNT, 1);
	sdhc_wr32(SDHCI_ARGUMENT, argument);
	sdhc_wr16(SDHCI_TRANSFER_MODE, SDHCI_TRNS_READ | SDHCI_TRNS_BLK_CNT_EN);

	uint16_t cmd_flags = SDHCI_CMD_DATA_PRESENT | SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	sdhc_wr16(SDHCI_COMMAND, (opcode << 8) | cmd_flags);

	start = ml_get_timebase();
	ticks = 100000ULL * 192ULL / 10ULL;
	uint32_t is = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_RESPONSE | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_RESPONSE)) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -2;
	}
	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);

	start = ml_get_timebase();
	ticks = 200000ULL * 192ULL / 10ULL;
	int data_ready = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & SDHCI_INT_ERROR)
			break;
		if ((is & SDHCI_INT_DATA_AVAIL) || (sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_BUFFER_READ_EN)) {
			data_ready = 1;
			break;
		}
		__asm__ volatile("isb");
	}
	if (!data_ready || (is & SDHCI_INT_ERROR)) {
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -3;
	}
	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_DATA_AVAIL);

	uint32_t *p = (uint32_t *)(void *)buf;
	for (int i = 0; i < 128; i++) {
		p[i] = sdhc_rd32(SDHCI_BUFFER);
	}

	start = ml_get_timebase();
	ticks = 100000ULL * 192ULL / 10ULL;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_DATA_END | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_DATA_END)) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -4;
	}
	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	return 0;
}

static int sdhc_read_single_block(uint32_t lba, uint8_t *buf)
{
	return sdhc_read_pio_block(17, lba, buf);
}

#if defined(ARM64_BOARD_SUMIRE)
/* Called under op2_emmc_lock, after all preceding synchronous writes. */
static int op2_emmc_flush_cache(void)
{
	enum { EXT_CSD_CACHE_CTRL = 33, EXT_CSD_FLUSH_CACHE = 32, EXT_CSD_CACHE_SIZE = 249 };
	const uint16_t r1 = SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	const uint32_t error_mask = 0xfdffa080u;
	const uint32_t ready_for_data = 1u << 8;
	static int cache_enabled = -1;
	uint32_t status;

	if (op2_emmc_dat0_wait() != 0)
		return ETIMEDOUT;
	if (cache_enabled < 0) {
		uint32_t words[128];
		const uint8_t *ext_csd = (const uint8_t *)words;
		if (sdhc_read_pio_block(8, 0, (uint8_t *)words) != 0)
			return EIO;
		uint32_t cache_size = (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE] |
		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 1] << 8 |
		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 2] << 16 |
		    (uint32_t)ext_csd[EXT_CSD_CACHE_SIZE + 3] << 24;
		cache_enabled = cache_size != 0 && (ext_csd[EXT_CSD_CACHE_CTRL] & 1);
		printf("Sumire eMMC: cache size KiB=%u enabled=%d\n", cache_size, cache_enabled);
	}
	if (cache_enabled) {
		const uint32_t argument = (3u << 24) | (EXT_CSD_FLUSH_CACHE << 16) | (1u << 8);
		if (sdhc_send_cmd(6, argument, (r1 & ~3u) | SDHCI_CMD_RESP_SHORT_BUSY, &status) != 0 ||
		    (status & error_mask) != 0)
			return EIO;
		if (op2_emmc_dat0_wait() != 0)
			return ETIMEDOUT;
	}
	if (sdhc_send_cmd(13, 0x00010000, r1, &status) != 0 ||
	    (status & error_mask) != 0 ||
	    (status & ready_for_data) == 0 || ((status >> 9) & 0xf) != 4)
		return EIO;
	return 0;
}
#endif

/*
 * Multi-block PIO read (CMD18 + Auto-CMD12). One command per run of up to
 * 128 sectors instead of one CMD17 per 512 bytes: removes 7 of every 8
 * command round-trips on a 4 KB page-in. Same error codes as the single
 * path; the caller falls back to single-block reads on any failure.
 */
#define SDHCI_TRNS_AUTO_CMD12 (1u << 2)
#define SDHCI_TRNS_MULTI      (1u << 5)
static uint64_t op2_emmc_multi_cmds = 0, op2_emmc_multi_fails = 0;
static int op2_emmc_multi_ok = -1;   /* -1 = boot-arg not parsed yet */

static int sdhc_read_multi_block(uint32_t lba, uint8_t *buf, uint32_t nblk)
{
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 500000ULL * 192ULL / 10ULL;

	if (op2_emmc_dat0_wait() != 0) {
		op2_emmc_card_abort();
		return -1;
	}
	while (sdhc_rd32(SDHCI_PRESENT_STATE) & (SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT)) {
		if (ml_get_timebase() - start >= ticks) {
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
			op2_emmc_card_abort();
			return -1;
		}
		__asm__ volatile("isb");
	}

	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	sdhc_wr16(SDHCI_BLOCK_SIZE, 512);
	sdhc_wr16(SDHCI_BLOCK_COUNT, (uint16_t)nblk);
	sdhc_wr32(SDHCI_ARGUMENT, lba);
	sdhc_wr16(SDHCI_TRANSFER_MODE, SDHCI_TRNS_READ | SDHCI_TRNS_BLK_CNT_EN |
	    SDHCI_TRNS_MULTI | SDHCI_TRNS_AUTO_CMD12);

	uint16_t cmd_flags = SDHCI_CMD_DATA_PRESENT | SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	sdhc_wr16(SDHCI_COMMAND, (18 << 8) | cmd_flags);

	start = ml_get_timebase();
	ticks = 100000ULL * 192ULL / 10ULL;
	uint32_t is = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_RESPONSE | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_RESPONSE)) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -2;
	}
	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);

	uint32_t *p = (uint32_t *)(void *)buf;
	for (uint32_t b = 0; b < nblk; b++) {
		start = ml_get_timebase();
		ticks = 200000ULL * 192ULL / 10ULL;
		int data_ready = 0;
		while (ml_get_timebase() - start < ticks) {
			is = sdhc_rd32(SDHCI_INT_STATUS);
			if (is & SDHCI_INT_ERROR)
				break;
			if ((is & SDHCI_INT_DATA_AVAIL) || (sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_BUFFER_READ_EN)) {
				data_ready = 1;
				break;
			}
			__asm__ volatile("isb");
		}
		if (!data_ready || (is & SDHCI_INT_ERROR)) {
			sdhc_wr32(SDHCI_INT_STATUS, is);
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
			op2_emmc_card_abort();
			return -3;
		}
		sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_DATA_AVAIL);
		for (int i = 0; i < 128; i++) {
			*p++ = sdhc_rd32(SDHCI_BUFFER);
		}
	}

	start = ml_get_timebase();
	ticks = 200000ULL * 192ULL / 10ULL;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_DATA_END | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_DATA_END)) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -4;
	}
	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	return 0;
}

/*
 * ADMA2 reads (2026-11-12, docs/FOUNDATION-BENCH.md): PIO pulls SDHCI_BUFFER one 32-bit device read at a time and
 * topped out at 16.7 MB/s sequential, ~640 us per 16 KB page, holding a CPU throughout -- the root of the lag on the
 * CPU and GPU builds alike. Here the controller writes into a physically contiguous bounce buffer through a 32-bit
 * ADMA2 descriptor table (two 64 KB descriptors: up to 256 sectors per CMD18), the CPU waits for DATA_END, invalidates
 * the buffer and copies it out (a cached memcpy, GB/s). Writes stay PIO. A boot self-test compares DMA with PIO reads
 * byte for byte (op2_emmc_dma_ok); boot-arg op2_emmc_dma=0 turns it off; any DMA failure falls back to PIO.
 */
#define SDHCI_DMA_ADDRESS       0x00
#define SDHCI_TRNS_DMA          (1u << 0)
#define SDHCI_CAPABILITIES      0x40
#define  SDHCI_CAN_DO_ADMA2     (1u << 19)
#define SDHCI_ADMA_ERROR        0x54
#define SDHCI_ADMA_ADDRESS      0x58
#define  SDHCI_CTRL_DMA_MASK    (3u << 3)
#define  SDHCI_CTRL_ADMA32      (2u << 3)
#define SDHCI_INT_ADMA_ERROR    (1u << 25)
#define OP2_DMA_MAX_SECTORS     256u
#define OP2_DMA_DATA_BYTES      (OP2_DMA_MAX_SECTORS * EMMC_SECTOR_SIZE)
#define OP2_DMA_DESC_BYTES      4096u

extern void *IOMallocContiguous(vm_size_t size, vm_size_t alignment, void *physicalAddress);
extern uint64_t kvtophys(vm_offset_t va);   /* pmap_paddr_t, not visible to BSD */

static uint8_t *op2_dma_desc, *op2_dma_data;
static uint32_t op2_dma_desc_pa, op2_dma_data_pa;
static int op2_emmc_dma_ok = -1;            /* -1 untested, 0 off, 1 on */
static uint64_t op2_emmc_dma_cmds = 0, op2_emmc_dma_fails = 0;

static inline void
op2_dma_civac(const void *va, size_t size)
{
	uintptr_t a = (uintptr_t)va & ~(uintptr_t)63, end = ((uintptr_t)va + size + 63) & ~(uintptr_t)63;
	__asm__ volatile("dsb sy" ::: "memory");
	for (; a < end; a += 64)
		__asm__ volatile("dc civac, %0" : : "r"(a) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

/* the bounce buffer and descriptor table, once; false (DMA stays off) if not possible */
static bool
op2_dma_setup(void)
{
	if (op2_dma_data)
		return true;
	if (!(sdhc_rd32(SDHCI_CAPABILITIES) & SDHCI_CAN_DO_ADMA2)) {
		printf("OP2 eMMC: controller has no ADMA2 (caps 0x%08x)\n", sdhc_rd32(SDHCI_CAPABILITIES));
		return false;
	}
	uint8_t *mem = (uint8_t *)IOMallocContiguous(OP2_DMA_DESC_BYTES + OP2_DMA_DATA_BYTES, 4096, NULL);
	if (!mem) {
		printf("OP2 eMMC: no contiguous memory for DMA\n");
		return false;
	}
	uint64_t pa = kvtophys((vm_offset_t)mem);
	uint64_t pa_end = kvtophys((vm_offset_t)mem + OP2_DMA_DESC_BYTES + OP2_DMA_DATA_BYTES - 1);
	if (pa == 0 || pa_end >= (1ULL << 32) || pa_end - pa != OP2_DMA_DESC_BYTES + OP2_DMA_DATA_BYTES - 1) {
		printf("OP2 eMMC: DMA buffer at 0x%llx..0x%llx is not 32-bit contiguous\n",
		    (unsigned long long)pa, (unsigned long long)pa_end);
		return false;
	}
	op2_dma_desc = mem;
	op2_dma_data = mem + OP2_DMA_DESC_BYTES;
	op2_dma_desc_pa = (uint32_t)pa;
	op2_dma_data_pa = (uint32_t)(pa + OP2_DMA_DESC_BYTES);
	/* the ADMA error must reach INT_STATUS (the bootloader enabled what PIO needs) */
	sdhc_wr32(SDHCI_INT_ENABLE, sdhc_rd32(SDHCI_INT_ENABLE) | SDHCI_INT_ADMA_ERROR | SDHCI_INT_DATA_END);
	printf("OP2 eMMC: ADMA2 bounce buffer %u KB at PA 0x%08x, descriptors at 0x%08x\n",
	    OP2_DMA_DATA_BYTES >> 10, op2_dma_data_pa, op2_dma_desc_pa);
	/* the bus as the bootloader left it: 42 MB/s with DMA (round fable-43) says high speed 52 MHz, not HS200 */
	printf("OP2 eMMC: bus: clock ctl 0x%04x host ctl 0x%02x host ctl2 0x%04x caps 0x%08x/0x%08x\n",
	    sdhc_rd16(SDHCI_CLOCK_CONTROL), sdhc_rd8(SDHCI_HOST_CONTROL), sdhc_rd16(SDHCI_HOST_CONTROL2),
	    sdhc_rd32(SDHCI_CAPABILITIES), sdhc_rd32(SDHCI_CAPABILITIES + 4));
	return true;
}

static void
op2_dma_select(bool adma)
{
	uint8_t hc = sdhc_rd8(SDHCI_HOST_CONTROL);
	hc = (uint8_t)((hc & ~SDHCI_CTRL_DMA_MASK) | (adma ? SDHCI_CTRL_ADMA32 : 0));
	sdhc_wr8(SDHCI_HOST_CONTROL, hc);
}

/* CMD18 of nblk (2..256) sectors by ADMA2 into buf; the same error codes as sdhc_read_multi_block */
static int
sdhc_read_dma(uint32_t lba, uint8_t *buf, uint32_t nblk)
{
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 500000ULL * 192ULL / 10ULL;

	if (op2_emmc_dat0_wait() != 0) {
		op2_emmc_card_abort();
		return -1;
	}
	while (sdhc_rd32(SDHCI_PRESENT_STATE) & (SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT)) {
		if (ml_get_timebase() - start >= ticks) {
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
			op2_emmc_card_abort();
			return -1;
		}
		__asm__ volatile("isb");
	}

	/* descriptors: tran, valid; 64 KB each (length 0 = 65536), the last one END */
	uint32_t bytes = nblk * EMMC_SECTOR_SIZE, ndesc = 0;
	uint32_t *d = (uint32_t *)(void *)op2_dma_desc;
	for (uint32_t off = 0; off < bytes; off += 65536) {
		uint32_t len = MIN(65536u, bytes - off);
		uint32_t attr = 0x21 | (off + len >= bytes ? 0x2 : 0);
		d[ndesc * 2] = attr | ((len & 0xffff) << 16);
		d[ndesc * 2 + 1] = op2_dma_data_pa + off;
		ndesc++;
	}
	op2_dma_civac(op2_dma_desc, ndesc * 8);
	op2_dma_civac(op2_dma_data, bytes);   /* nothing dirty may land on top of the DMA */

	op2_dma_select(true);
	sdhc_wr32(SDHCI_ADMA_ADDRESS, op2_dma_desc_pa);
	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	sdhc_wr16(SDHCI_BLOCK_SIZE, 512 | (7u << 12));
	sdhc_wr16(SDHCI_BLOCK_COUNT, (uint16_t)nblk);
	sdhc_wr32(SDHCI_ARGUMENT, lba);
	sdhc_wr16(SDHCI_TRANSFER_MODE, SDHCI_TRNS_DMA | SDHCI_TRNS_READ | SDHCI_TRNS_BLK_CNT_EN |
	    SDHCI_TRNS_MULTI | SDHCI_TRNS_AUTO_CMD12);
	uint16_t cmd_flags = SDHCI_CMD_DATA_PRESENT | SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	sdhc_wr16(SDHCI_COMMAND, (18 << 8) | cmd_flags);

	int rc = 0;
	uint32_t is = 0;
	start = ml_get_timebase();
	ticks = 500000ULL * 192ULL / 10ULL;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_DATA_END | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_DATA_END)) {
		if (op2_emmc_dma_fails < 4)
			printf("OP2 eMMC: DMA read lba %u n %u: int 0x%08x adma_err 0x%02x\n", lba, nblk, is,
			    sdhc_rd8(SDHCI_ADMA_ERROR));
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		rc = (is & SDHCI_INT_DATA_END) ? -3 : -4;
	}
	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	op2_dma_select(false);   /* PIO paths (single block, writes) expect no DMA selected */
	if (rc == 0) {
		op2_dma_civac(op2_dma_data, bytes);   /* drop anything speculatively fetched during the transfer */
		memcpy(buf, op2_dma_data, bytes);
	}
	return rc;
}

/* once: DMA must read what PIO reads, over two sizes, or it stays off this boot */
static void
op2_emmc_dma_selftest(void)
{
	int en = 1;
	PE_parse_boot_argn("op2_emmc_dma", &en, sizeof(en));
	op2_emmc_dma_ok = 0;
	if (!en) {
		printf("OP2 eMMC: DMA reads off (boot-arg)\n");
		return;
	}
	if (!op2_dma_setup())
		return;
	static uint8_t st_dma[OP2_DMA_DATA_BYTES] __attribute__((aligned(64)));
	static uint8_t st_pio[OP2_DMA_DATA_BYTES] __attribute__((aligned(64)));
	const uint32_t sizes[2] = { 32, OP2_DMA_MAX_SECTORS };
	const uint32_t at[2] = { 4096, 8192 };
	for (int t = 0; t < 2; t++) {
		uint32_t lba = (uint32_t)(op2_emmc.first_block + at[t]), n = sizes[t];
		memset(st_dma, 0xa5, n * EMMC_SECTOR_SIZE);
		int rc = sdhc_read_dma(lba, st_dma, n);
		int pio = 0;
		for (uint32_t k = 0; rc == 0 && pio == 0 && k < n; k += 128)
			pio = sdhc_read_multi_block(lba + k, st_pio + k * EMMC_SECTOR_SIZE, MIN(128u, n - k));
		bool same = rc == 0 && pio == 0 && memcmp(st_dma, st_pio, n * EMMC_SECTOR_SIZE) == 0;
		if (!same) {
			uint32_t at_byte = 0;
			while (rc == 0 && pio == 0 && at_byte < n * EMMC_SECTOR_SIZE && st_dma[at_byte] == st_pio[at_byte])
				at_byte++;
			printf("OP2 eMMC: DMA self-test FAILED (%u sectors: dma rc %d, pio rc %d, first difference at byte %u)\n",
			    n, rc, pio, at_byte);
			return;
		}
	}
	/* timing, for the record: 4 MB both ways */
	uint64_t t0 = ml_get_timebase();
	int bad = 0;
	for (uint32_t k = 0; k < 8192 && !bad; k += OP2_DMA_MAX_SECTORS)
		bad = sdhc_read_dma((uint32_t)(op2_emmc.first_block + 16384 + k), st_dma, OP2_DMA_MAX_SECTORS);
	uint64_t t1 = ml_get_timebase();
	for (uint32_t k = 0; k < 8192 && !bad; k += 128)
		bad = sdhc_read_multi_block((uint32_t)(op2_emmc.first_block + 16384 + k), st_pio, 128);
	uint64_t t2 = ml_get_timebase();
	op2_emmc_dma_ok = 1;
	printf("OP2 eMMC: DMA self-test PASSED; 4 MB: DMA %llu us, PIO %llu us\n",
	    (unsigned long long)((t1 - t0) * 10 / 192), (unsigned long long)((t2 - t1) * 10 / 192));
}

static int sdhc_write_single_block(uint32_t lba, const uint8_t *buf)
{
#if defined(ARM64_BOARD_SUMIRE)
    /* This kernel is a dedicated, non-persistent trial. No CMD24. */
    (void)lba;
    (void)buf;
    return -1;
#else
	uint64_t start = ml_get_timebase();
	uint64_t ticks = 500000ULL * 192ULL / 10ULL;

	if (op2_emmc_dat0_wait() != 0) {
		op2_emmc_card_abort();
		return -1;
	}
	while (sdhc_rd32(SDHCI_PRESENT_STATE) & (SDHCI_CMD_INHIBIT | SDHCI_DATA_INHIBIT)) {
		if (ml_get_timebase() - start >= ticks) {
			sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
			op2_emmc_card_abort();
			return -1;
		}
		__asm__ volatile("isb");
	}

	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	sdhc_wr16(SDHCI_BLOCK_SIZE, 512);
	sdhc_wr16(SDHCI_BLOCK_COUNT, 1);
	sdhc_wr32(SDHCI_ARGUMENT, lba);
	sdhc_wr16(SDHCI_TRANSFER_MODE, SDHCI_TRNS_BLK_CNT_EN);

	uint16_t cmd_flags = SDHCI_CMD_DATA_PRESENT | SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	sdhc_wr16(SDHCI_COMMAND, (24 << 8) | cmd_flags); /* CMD24: WRITE_BLOCK */

	start = ml_get_timebase();
	ticks = 100000ULL * 192ULL / 10ULL;
	uint32_t is = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_RESPONSE | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
	if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_RESPONSE)) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -2;
	}
	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_RESPONSE);

	start = ml_get_timebase();
	ticks = 200000ULL * 192ULL / 10ULL;
	int data_ready = 0;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & SDHCI_INT_ERROR)
			break;
		if ((is & SDHCI_INT_SPACE_AVAIL) || (sdhc_rd32(SDHCI_PRESENT_STATE) & SDHCI_BUFFER_WRITE_EN)) {
			data_ready = 1;
			break;
		}
		__asm__ volatile("isb");
	}
	if (!data_ready || (is & SDHCI_INT_ERROR)) {
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
		op2_emmc_card_abort();
		return -3;
	}
	sdhc_wr32(SDHCI_INT_STATUS, SDHCI_INT_SPACE_AVAIL);

	const uint32_t *p = (const uint32_t *)(const void *)buf;
	for (int i = 0; i < 128; i++) {
		sdhc_wr32(SDHCI_BUFFER, p[i]);
	}

	start = ml_get_timebase();
	ticks = 500000ULL * 192ULL / 10ULL;
	while (ml_get_timebase() - start < ticks) {
		is = sdhc_rd32(SDHCI_INT_STATUS);
		if (is & (SDHCI_INT_DATA_END | SDHCI_INT_ERROR))
			break;
		__asm__ volatile("isb");
	}
    if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_DATA_END)) {
        sdhc_wr32(SDHCI_INT_STATUS, is);
        sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD | SDHCI_RESET_DATA);
        op2_emmc_card_abort();
        return -4;
	}
	sdhc_wr32(SDHCI_INT_STATUS, 0xFFFFFFFF);
	return 0;
#endif
}

static int op2_emmc_find_partition(const char *want)
{
	int ret = sdhc_read_single_block(1, op2_sector_buf);
	if (ret != 0) {
		printf("OP2 eMMC: failed to read primary GPT header (LBA 1)\n");
		return ENXIO;
	}

	struct gpt_header *hdr = (struct gpt_header *)(void *)op2_sector_buf;
	if (hdr->signature != 0x5452415020494645ULL) {
		printf("OP2 eMMC: invalid GPT signature 0x%llx\n", hdr->signature);
		return ENXIO;
	}

	uint64_t part_lba = hdr->partition_entry_lba;
	uint32_t num_parts = hdr->num_partition_entries;
	uint32_t part_sz = hdr->sizeof_partition_entry;
	if (part_sz != 128 || num_parts == 0) {
		printf("OP2 eMMC: unsupported partition entries count %u size %u\n", num_parts, part_sz);
		return ENXIO;
	}
	if (num_parts > 64) num_parts = 64;

	uint64_t cur_sec = 0xFFFFFFFFFFFFFFFFULL;
	for (uint32_t i = 0; i < num_parts; i++) {
		uint64_t lba = part_lba + (i * part_sz / 512);
		uint32_t off = (i * part_sz) % 512;
		if (lba != cur_sec) {
			if (sdhc_read_single_block((uint32_t)lba, op2_sector_buf) != 0) {
				return ENXIO;
			}
			cur_sec = lba;
		}

		struct gpt_entry *entry = (struct gpt_entry *)(void *)(op2_sector_buf + off);
		int non_zero = 0;
		for (int g = 0; g < 16; g++) {
			if (entry->type_guid[g]) { non_zero = 1; break; }
		}
		if (!non_zero) continue;

		char name[37];
		unsigned c;
		for (c = 0; c < 36; c++) {
			uint16_t ch = entry->partition_name[c];
			if (ch == 0 || ch > 0x7f) break;
			name[c] = (char)ch;
		}
		name[c] = '\0';

		if (strcmp(name, want) == 0) {
			uint64_t first = entry->starting_lba;
			uint64_t last = entry->ending_lba;
			if (last < first) return ENXIO;
			op2_emmc.first_block = first;
			op2_emmc.nblocks = last - first + 1;
			printf("OP2 eMMC: partition \"%s\" found: start LBA %llu, count %llu blocks (%llu MB)\n",
			       want, op2_emmc.first_block, op2_emmc.nblocks, (op2_emmc.nblocks * 512) / (1024 * 1024));
			return 0;
		}
	}

	printf("OP2 eMMC: no GPT partition named \"%s\"\n", want);
	return ENOENT;
}

static int op2_emmc_writable = 0;

/* Keep the data volume outside the 6 GiB system image in userdata. */
#define SUMIRE_VAR_START_BLOCK (8ULL * 1024 * 1024 * 1024 / EMMC_SECTOR_SIZE)
#define SUMIRE_VAR_MIN_BYTES (512ULL * 1024 * 1024)
#define SUMIRE_VAR_MAX_BYTES (2ULL * 1024 * 1024 * 1024)
static uint64_t sumire_var_blocks;
static bool sumire_var_ready;

static bool
op2_emmc_device_writable(dev_t dev)
{
	return minor(dev) == 1 ? sumire_var_ready : op2_emmc_writable != 0;
}

static uint64_t
op2_emmc_device_blocks(dev_t dev)
{
	return minor(dev) == 1 ? sumire_var_blocks : op2_emmc.nblocks;
}


static int op2_emmc_open(dev_t dev, int flags, __unused int devtype, __unused struct proc *p)
{
	if (!op2_emmc.ready || (minor(dev) == 1 && !sumire_var_ready)) {
		return ENXIO;
	}
	if ((flags & FWRITE) && !op2_emmc_device_writable(dev)) {
		return EROFS;
	}
	return 0;
}

static int op2_emmc_close(__unused dev_t dev, __unused int flags, __unused int devtype, __unused struct proc *p)
{
	return 0;
}

/* Failure accounting: counters + ring of recent failures, dumped from the
 * deadline panic (inline prints wrap out of ramoops). Single CPU: no locking. */
static uint64_t op2_emmc_read_blocks = 0;
static uint64_t op2_emmc_fail_map = 0, op2_emmc_fail_oob = 0;
static uint64_t op2_emmc_fail_rd = 0, op2_emmc_fail_wr = 0;
static uint64_t op2_emmc_read_retries_ok = 0;
static uint64_t op2_emmc_write_retries_ok = 0;
#define OP2_EMMC_FAIL_RING_N 32
struct op2_emmc_fail_ent {
	uint64_t lba;
	uint64_t blkno;
	uint32_t count;
	int rc;
	char op;
};
static struct op2_emmc_fail_ent op2_emmc_fail_ring[OP2_EMMC_FAIL_RING_N];
static unsigned op2_emmc_fail_count = 0;

/*
 * Flush every mounted filesystem (same as the sync(2) syscall). Called
 * shortly before the op2_deadline reset so the non-clean reboot does not
 * leave half-written HFS metadata behind (allocation bitmap / catalog
 * damage accumulated over dozens of hard resets before this existed).
 */
struct sync_args;
extern int sync(proc_t p, struct sync_args *uap, int32_t *retval);
void op2_fs_sync(void);
void
op2_fs_sync(void)
{
	int32_t rv = 0;
	sync(kernproc, NULL, &rv);
	printf("OP2: filesystems synced (pre-reset)\n");
}

uint64_t op2_emmc_blocks_read(void);
uint64_t
op2_emmc_blocks_read(void)
{
	return op2_emmc_read_blocks;
}

uint64_t op2_emmc_multi_count(void);
uint64_t
op2_emmc_multi_count(void)
{
	return op2_emmc_multi_cmds;
}

void op2_emmc_dump_stats(void);
void
op2_emmc_dump_stats(void)
{
	unsigned nrec = op2_emmc_fail_count;
	unsigned first = nrec > OP2_EMMC_FAIL_RING_N ? nrec - OP2_EMMC_FAIL_RING_N : 0;
	printf("OP2 eMMC MULTI: cmds=%llu fails=%llu enabled=%d\n",
	    (unsigned long long)op2_emmc_multi_cmds, (unsigned long long)op2_emmc_multi_fails,
	    op2_emmc_multi_ok);
	printf("OP2 eMMC DMA: cmds=%llu fails=%llu enabled=%d\n", (unsigned long long)op2_emmc_dma_cmds,
	    (unsigned long long)op2_emmc_dma_fails, op2_emmc_dma_ok);
	if (op2_emmc.regs) {
		printf("OP2 eMMC bus: clock ctl 0x%04x host ctl 0x%02x host ctl2 0x%04x caps 0x%08x/0x%08x\n",
		    sdhc_rd16(SDHCI_CLOCK_CONTROL), sdhc_rd8(SDHCI_HOST_CONTROL), sdhc_rd16(SDHCI_HOST_CONTROL2),
		    sdhc_rd32(SDHCI_CAPABILITIES), sdhc_rd32(SDHCI_CAPABILITIES + 4));
	}
	printf("OP2 eMMC STATS: reads=%llu rd_fail=%llu wr_fail=%llu map_fail=%llu oob=%llu retry_ok=%llu wr_retry_ok=%llu recoveries=%llu fails_recorded=%u%s\n",
	    (unsigned long long)op2_emmc_read_blocks,
	    (unsigned long long)op2_emmc_fail_rd,
	    (unsigned long long)op2_emmc_fail_wr,
	    (unsigned long long)op2_emmc_fail_map,
	    (unsigned long long)op2_emmc_fail_oob,
	    (unsigned long long)op2_emmc_read_retries_ok,
	    (unsigned long long)op2_emmc_write_retries_ok,
	    (unsigned long long)op2_emmc_recoveries,
	    nrec, nrec > OP2_EMMC_FAIL_RING_N ? " (showing last 32)" : "");
	for (unsigned i = first; i < nrec; i++) {
		struct op2_emmc_fail_ent *e = &op2_emmc_fail_ring[i % OP2_EMMC_FAIL_RING_N];
		printf("OP2 eMMC FAILRING #%u: op=%c lba=%llu rc=%d blkno=%lld count=%u\n",
		    i, e->op, (unsigned long long)e->lba, e->rc,
		    (long long)e->blkno, e->count);
	}
}

static void
op2_emmc_fail_record(char op, uint64_t lba, int rc, uint64_t blkno, uint32_t count)
{
	/* SMP: unique slot per writer (strategy already serialized by
	 * op2_emmc_lock, but the dump can race; belt and braces). */
	unsigned slot = __atomic_fetch_add(&op2_emmc_fail_count, 1, __ATOMIC_RELAXED);
	struct op2_emmc_fail_ent *e = &op2_emmc_fail_ring[slot % OP2_EMMC_FAIL_RING_N];
	e->op = op;
	e->lba = lba;
	e->rc = rc;
	e->blkno = blkno;
	e->count = count;
}

/* Single-block read with two extra attempts for DATA-phase errors (-3/-4:
 * data/integrity timeouts are plausibly transient eMMC stalls). RESPONSE
 * errors (-1/-2: no response, sticky controller state) never recover by
 * retry (run131: 1 recovery in 2117 fails) and each attempt burns ~100ms,
 * so fail them immediately. Only repeated data failures fail the buf. */
static int
op2_emmc_read_retry(uint32_t lba, uint8_t *buf)
{
	int rc = sdhc_read_single_block(lba, buf);
	int tries = 1;
	/* -2 (response timeout) also retries: the abort+reset inside the
	 * failed attempt unwedges the card, so re-issuing usually lands.
	 * (loop-24: all 6 fails were -2, each instant-EIO without this.)
	 * -1 (DAT0 wedged 5s) still fails fast: retrying it would burn
	 * 15s/sector and wedge-amplify multi-sector bufs. */
	while ((rc == -2 || rc == -3 || rc == -4) && tries < 3) {
		rc = sdhc_read_single_block(lba, buf);
		tries++;
	}
	op2_emmc_read_blocks += (uint64_t)tries;
	if (tries > 1 && rc == 0) {
		op2_emmc_read_retries_ok++;
	}
	return rc;
}

static int
op2_emmc_write_retry(uint32_t lba, const uint8_t *buf)
{
	int rc = sdhc_write_single_block(lba, buf);
	int tries = 1;
	while ((rc == -2 || rc == -3 || rc == -4) && tries < 3) {
		rc = sdhc_write_single_block(lba, buf);
		tries++;
	}
	if (tries > 1 && rc == 0) {
		op2_emmc_write_retries_ok++;
	}
	return rc;
}

#if defined(ARM64_BOARD_SUMIRE)
/* Lab v40: retain /var ordering even while the card is lent to a root
 * read.  Every /var operation and *every* barrier takes the outer lock
 * before the card lock.  On this build minor 0 is a disjoint RO volume.
 * There is no command in progress at a yield point.  CMD24 completion,
 * errors, retries, RMW, and cache flush handling are unchanged. */
static lck_mtx_t *sumire_var_order;
static unsigned sumire_root_waiters, sumire_root_priority = 1;
static uint64_t sumire_root_busy, sumire_root_queue, sumire_root_peak;
static uint64_t sumire_write_busy, sumire_write_peak, sumire_lent_ticks;
static unsigned sumire_lent_count, sumire_root_count;
unsigned sumire_io_priority(unsigned mode);
unsigned
sumire_io_priority(unsigned mode)
{
    if (mode == 'R' || mode == 'N')
        __atomic_store_n(&sumire_root_priority, mode == 'R', __ATOMIC_RELAXED);
    return sumire_var_order && __atomic_load_n(&sumire_root_priority, __ATOMIC_RELAXED);
}

static inline void
sumire_io_lend(uint32_t done, uint32_t request_bytes, uint64_t *lent)
{
    if (!sumire_var_order || !done || done >= request_bytes || (done & 4095u) ||
        !__atomic_load_n(&sumire_root_priority, __ATOMIC_RELAXED) ||
        !__atomic_load_n(&sumire_root_waiters, __ATOMIC_RELAXED))
        return;
    uint64_t before = ml_get_timebase();
    /* XNU returns immediately if the other thread has not blocked yet. */
    lck_mtx_yield(op2_emmc_lock);
    uint64_t delta = ml_get_timebase() - before;
    *lent += delta;
    __atomic_fetch_add(&sumire_lent_count, 1, __ATOMIC_RELAXED);
    __atomic_fetch_add(&sumire_lent_ticks, delta, __ATOMIC_RELAXED);
}

static void
sumire_io_detail(bool root, bool read, uint64_t busy, uint64_t wait)
{
    uint64_t *peak;
    if (root) {
        __atomic_fetch_add(&sumire_root_busy, busy, __ATOMIC_RELAXED);
        __atomic_fetch_add(&sumire_root_count, 1, __ATOMIC_RELAXED);
        __atomic_fetch_add(&sumire_root_queue, wait, __ATOMIC_RELAXED);
        peak = &sumire_root_peak;
    } else if (!read) {
        __atomic_fetch_add(&sumire_write_busy, busy, __ATOMIC_RELAXED);
        peak = &sumire_write_peak;
    } else {
        return;
    }
    /* Peak is queueing time only, unlike max_us (total time). */
    if (wait > __atomic_load_n(peak, __ATOMIC_RELAXED))
        __atomic_store_n(peak, wait, __ATOMIC_RELAXED);
}

/* One writer under op2_emmc_lock. Never make the framebuffer wait for storage.
 * Totals sampled across a boundary can differ by a single in-flight request. */
static uint64_t sumire_read_bytes, sumire_write_bytes, sumire_busy_ticks;
static uint64_t sumire_queue_ticks, sumire_longest_ticks;
static unsigned sumire_io_count, sumire_io_errors;
extern uint32_t op2_cpu_mhz_now;
extern int op2_temp_max, op2_temp_throttled;
void sumire_io_window(uint64_t tick, bool report);
void
sumire_io_window(uint64_t tick, bool report)
{
#define TAKE(x) __atomic_exchange_n(&(x), 0, __ATOMIC_RELAXED)
	uint64_t rd = TAKE(sumire_read_bytes), wr = TAKE(sumire_write_bytes);
	uint64_t busy = TAKE(sumire_busy_ticks), queue = TAKE(sumire_queue_ticks);
	uint64_t peak = TAKE(sumire_longest_ticks);
	unsigned n = TAKE(sumire_io_count), errors = TAKE(sumire_io_errors);
    uint64_t rb = TAKE(sumire_root_busy), rq = TAKE(sumire_root_queue), rp = TAKE(sumire_root_peak);
    uint64_t wb = TAKE(sumire_write_busy), wp = TAKE(sumire_write_peak), lt = TAKE(sumire_lent_ticks);
    unsigned nl = TAKE(sumire_lent_count), nr = TAKE(sumire_root_count);
#undef TAKE
    if (report)
        printf("Sumire IO2 tick=%llu prio=%u root_n=%u root_us=%llu wait_us=%llu peak_us=%llu write_us=%llu wqmax_us=%llu yield=%u lent_us=%llu\n",
            tick, sumire_io_priority(0), nr, rb * 10 / 192, rq * 10 / 192, rp * 10 / 192,
            wb * 10 / 192, wp * 10 / 192, nl, lt * 10 / 192);
	if (report)
		printf("Sumire IO tick=%llu n=%u rd=%llu wr=%llu busy_us=%llu queue_us=%llu max_us=%llu err=%u mhz=%u temp=%d limit=%d\n",
		    tick, n, rd, wr, busy * 10 / 192, queue * 10 / 192, peak * 10 / 192, errors,
		    op2_cpu_mhz_now, op2_temp_max, op2_temp_throttled);
}

static void
sumire_record_io(uint64_t queued, uint64_t locked, bool read, uint32_t bytes, int error, bool root, uint64_t lent)
{
    uint64_t now = ml_get_timebase();
    sumire_io_detail(root, read, now - locked - lent, locked - queued);
	__atomic_fetch_add(&sumire_io_count, 1, __ATOMIC_RELAXED);
	if (error)
		__atomic_fetch_add(&sumire_io_errors, 1, __ATOMIC_RELAXED);
	else
		__atomic_fetch_add(read ? &sumire_read_bytes : &sumire_write_bytes, bytes, __ATOMIC_RELAXED);
	__atomic_fetch_add(&sumire_busy_ticks, now - locked - lent, __ATOMIC_RELAXED);
	__atomic_fetch_add(&sumire_queue_ticks, locked - queued, __ATOMIC_RELAXED);
	if (now - queued > __atomic_load_n(&sumire_longest_ticks, __ATOMIC_RELAXED))
		__atomic_store_n(&sumire_longest_ticks, now - queued, __ATOMIC_RELAXED);
}
#endif

#if defined(ARM64_BOARD_SUMIRE)
/* Optional RAM-only OP2Metal experiment. Fixed to one known v27 file extent
 * (Darwin F_LOG2PHYS_EXT, checked against the raw, read-only base DMG).
 * No file system metadata, configuration files, or writes are redirected. */
#include <pexpert/device_tree.h>
#define SUMIRE_METAL_OFF 6125182976ULL
#define SUMIRE_METAL_SIZE 143760u
static uint8_t sumire_metal_ram[SUMIRE_METAL_SIZE] __attribute__((aligned(64)));
static bool sumire_metal_active;
static unsigned sumire_metal_hits;

static void
sumire_metal_read(uint64_t off, uint32_t count, void *buf)
{
	if (!sumire_metal_active || !count || off >= SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE)
		return;
	uint64_t end = off + count;
	if (end <= SUMIRE_METAL_OFF)
		return;
	uint64_t first = off > SUMIRE_METAL_OFF ? off : SUMIRE_METAL_OFF;
	if (end > SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE)
		end = SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE;
	memcpy((uint8_t *)buf + (first - off), sumire_metal_ram + (first - SUMIRE_METAL_OFF), end - first);
	if (!sumire_metal_hits++)
		printf("Sumire metal: first RAM read bytes=%u\n", (unsigned)(end - first));
}

static void
sumire_metal_check(const char *partition)
{
	DTEntry node = NULL;
	void *original = NULL, *trial = NULL;
	unsigned int old_len = 0, new_len = 0;
	int lab = 0;
	PE_parse_boot_argn("sumire_stack", &lab, sizeof(lab));
	if (lab != 4 || op2_emmc_writable || strcmp(partition, "userdata") ||
	    op2_emmc.nblocks <= (SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE) / EMMC_SECTOR_SIZE ||
	    op2_emmc.first_block > UINT32_MAX - (SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE) / EMMC_SECTOR_SIZE ||
	    DTLookupEntry(NULL, "/chosen", &node) != kSuccess ||
	    DTGetProperty(node, "sumire-metal-trial", &trial, &new_len) != kSuccess) {
		printf("Sumire metal: stock volume\n");
		return;
	}
	if (DTGetProperty(node, "sumire-metal-v27", &original, &old_len) != kSuccess ||
	    !original || !trial || old_len != SUMIRE_METAL_SIZE || new_len != SUMIRE_METAL_SIZE ||
	    memcmp(original, trial, 16) != 0) {
		printf("Sumire metal: invalid input, keeping stock volume\n");
		return;
	}
	/* No MMIO changes, no write commands. Check every byte before enabling
	 * the alternative view and copy it before the DT may be reclaimed. */
	uint32_t lba = (uint32_t)(op2_emmc.first_block + SUMIRE_METAL_OFF / EMMC_SECTOR_SIZE);
	for (uint32_t pos = 0; pos < old_len; pos += EMMC_SECTOR_SIZE) {
		if (sdhc_read_single_block(lba++, op2_sector_buf) ||
		    memcmp((uint8_t *)original + pos, op2_sector_buf, MIN(EMMC_SECTOR_SIZE, old_len - pos))) {
			printf("Sumire metal: v27 extent mismatch at %u, keeping stock volume\n", pos);
			return;
		}
	}
	memcpy(sumire_metal_ram, trial, SUMIRE_METAL_SIZE);
	sumire_metal_active = true;
	printf("Sumire metal: v27 bytes verified, RAM trial enabled size=%u\n", new_len);
}
#endif

#if defined(ARM64_BOARD_SUMIRE)
/* Dedicated, disposable benchmark. Only minor 1 uses a volatile sector
 * store. The card stays read-only even on ENOSPC or an invalid payload.
 * Requests arrive with op2_emmc_lock held. Slots are allocated per 4 KiB,
 * each bit records exactly one complete 512-byte sector. */
#define SUMIRE_RC_PAGE 4096u
#define SUMIRE_RC_PAGES (SUMIRE_VAR_MAX_BYTES / SUMIRE_RC_PAGE)
/* Wallpaper snapshots exceeded the previous 96 MiB scratch volume.
 * A slot number is one-based, zero denotes an untouched page. */
#define SUMIRE_RC_CONTROL_SLOTS (96u * 256u)
#define SUMIRE_RC_SLOTS (192u * 256u)
_Static_assert(SUMIRE_RC_SLOTS < 65536u, "volatile slot overflow");
static unsigned sumire_rc_limit = SUMIRE_RC_SLOTS;
/* Keep the same hard cap. Start with 16 MiB and reserve 2 MiB at a time
 * before touching any exposed sector. A failed growth leaves all earlier
 * mappings valid and is never retried as an eMMC write. */
#define SUMIRE_RC_CHUNK_SLOTS 512u
#define SUMIRE_RC_INITIAL (16u * 256u)
#define SUMIRE_RC_CHUNK_BYTES (SUMIRE_RC_CHUNK_SLOTS * SUMIRE_RC_PAGE)
_Static_assert(SUMIRE_RC_SLOTS % SUMIRE_RC_CHUNK_SLOTS == 0, "partial chunk");
_Static_assert(SUMIRE_RC_INITIAL % SUMIRE_RC_CHUNK_SLOTS == 0, "partial base");
_Static_assert(SUMIRE_RC_INITIAL <= SUMIRE_RC_CONTROL_SLOTS, "base exceeds cap");
static uint8_t *sumire_rc_chunks[SUMIRE_RC_SLOTS / SUMIRE_RC_CHUNK_SLOTS];
static unsigned sumire_rc_reserved;
static uint16_t *sumire_rc_index;
static uint8_t *sumire_rc_valid;
static uint8_t *sumire_rc_pages;
static unsigned sumire_rc_used, sumire_rc_hwm;
static uint64_t sumire_rc_bytes, sumire_rc_reads;
static int sumire_rc_mode;

static void
sumire_rc_seed(void)
{
    for (unsigned i=0; i<SUMIRE_RC_INITIAL / SUMIRE_RC_CHUNK_SLOTS; ++i)
        sumire_rc_chunks[i] = sumire_rc_pages + i * SUMIRE_RC_CHUNK_BYTES;
    sumire_rc_reserved = SUMIRE_RC_INITIAL;
}

/* All calls after initialisation are serialized by op2_emmc_lock. */
static bool
sumire_rc_reserve(unsigned end)
{
    if (end > sumire_rc_limit) return false;
    while (sumire_rc_reserved < end) {
        vm_offset_t block=0;
        if (kmem_alloc_flags(kernel_map, &block, SUMIRE_RC_CHUNK_BYTES,
                VM_KERN_MEMORY_BSD, KMA_NOPAGEWAIT | KMA_ZERO) != KERN_SUCCESS)
            return false;
        sumire_rc_chunks[sumire_rc_reserved / SUMIRE_RC_CHUNK_SLOTS] = (uint8_t *)block;
        sumire_rc_reserved += SUMIRE_RC_CHUNK_SLOTS;
    }
    return true;
}

static inline uint8_t *
sumire_rc_address(unsigned page, uint64_t offset)
{
    unsigned slot=(unsigned)sumire_rc_index[page]-1u;
    return sumire_rc_chunks[slot / SUMIRE_RC_CHUNK_SLOTS] +
        (slot % SUMIRE_RC_CHUNK_SLOTS) * SUMIRE_RC_PAGE + offset % SUMIRE_RC_PAGE;
}

static uint8_t *
sumire_rc_lookup(uint64_t offset)
{
    unsigned page = (unsigned)(offset / SUMIRE_RC_PAGE);
    unsigned bit = (unsigned)(offset % SUMIRE_RC_PAGE) / EMMC_SECTOR_SIZE;
    if (!(sumire_rc_valid[page] & (1u << bit))) return NULL;
    return sumire_rc_address(page,offset);
}

/* Check capacity and obtain the tail sector before modifying any slot.
 * The public block API starts at a sector boundary, but the length need
 * not be a multiple of 512. No request is passed to a disk write path. */
static int
sumire_rc_store(uint64_t offset, uint32_t bytes, const uint8_t *input, uint64_t startblock)
{
    if (!sumire_rc_pages || !input || !bytes || (offset & (EMMC_SECTOR_SIZE - 1u)) ||
        offset >= SUMIRE_VAR_MAX_BYTES || bytes > SUMIRE_VAR_MAX_BYTES - offset)
        return EINVAL;
    unsigned needed = 0;
    unsigned last = (unsigned)((offset + bytes - 1) / SUMIRE_RC_PAGE);
    for (unsigned p = (unsigned)(offset / SUMIRE_RC_PAGE); p <= last; p++)
        if (!sumire_rc_index[p]) ++needed;
    if (needed > sumire_rc_limit - sumire_rc_used) {
        printf("Sumire volatile: full, refusing write\n");
        return ENOSPC;
    }
    if (!sumire_rc_reserve(sumire_rc_used + needed)) {
        printf("Sumire volatile: grow refused reserved_mib=%u\n",sumire_rc_reserved / 256);
        return ENOSPC;
    }
    uint64_t tail = offset + (bytes & ~(uint64_t)(EMMC_SECTOR_SIZE - 1u));
    if (bytes % EMMC_SECTOR_SIZE && !sumire_rc_lookup(tail)) {
        uint64_t lba = startblock + tail / EMMC_SECTOR_SIZE;
        if (lba > UINT32_MAX || op2_emmc_read_retry((uint32_t)lba, op2_sector_buf))
            return EIO;
    }
    uint32_t pos = 0;
    while (pos < bytes) {
        uint64_t at = offset + pos;
        unsigned page = (unsigned)(at / SUMIRE_RC_PAGE);
        unsigned bit = (unsigned)(at % SUMIRE_RC_PAGE) / EMMC_SECTOR_SIZE;
        if (!sumire_rc_index[page])
            sumire_rc_index[page] = (uint16_t)++sumire_rc_used;
        uint8_t *to = sumire_rc_address(page,at);
        uint32_t step = MIN(EMMC_SECTOR_SIZE, bytes - pos);
        if (step < EMMC_SECTOR_SIZE && !(sumire_rc_valid[page] & (1u << bit)))
            memcpy(to, op2_sector_buf, EMMC_SECTOR_SIZE);
        memcpy(to, input + pos, step);
        sumire_rc_valid[page] |= (uint8_t)(1u << bit);
        pos += step;
    }
    sumire_rc_bytes += bytes;
    if (!sumire_rc_hwm || sumire_rc_used >= sumire_rc_hwm) {
        sumire_rc_hwm = ((sumire_rc_used >> 10) + 1) << 10;
        printf("Sumire scratch reserved_mib=%u cap_mib=%u\n",sumire_rc_reserved / 256, sumire_rc_limit / 256);
        printf("Sumire volatile: used_kib=%u written_kib=%llu read_kib=%llu physical_writes=0\n",
            sumire_rc_used*4, sumire_rc_bytes >> 10, sumire_rc_reads >> 10);
    }
    return 0;
}

static bool
sumire_rc_fetch(uint64_t offset, uint32_t bytes, uint8_t *output, bool only_if_full)
{
    if (!sumire_rc_pages || !output || !bytes || (offset & (EMMC_SECTOR_SIZE - 1u)) ||
        offset >= SUMIRE_VAR_MAX_BYTES || bytes > SUMIRE_VAR_MAX_BYTES - offset)
        return false;
    if (only_if_full)
        for (uint64_t p = 0; p < bytes; p += EMMC_SECTOR_SIZE)
            if (!sumire_rc_lookup(offset + p)) return false;
    uint32_t pos = 0;
    while (pos < bytes) {
        const uint8_t *p = sumire_rc_lookup(offset + pos);
        uint32_t step = MIN(EMMC_SECTOR_SIZE, bytes - pos);
        if (p) {
            memcpy(output + pos, p, step);
            sumire_rc_reads += step;
        }
        pos += step;
    }
    return true;
}

/* Fixed audio fixture for the read-only v27 root and a disposable /var.
 * All clone blocks and the launchd profiles are bound to one host-side
 * digest. No HFS block or file supplied at run time can be persisted. */
#include <libkern/crypto/sha2.h>
#include <libkern/zlib.h>
extern vm_offset_t ml_static_ptovirt(vm_offset_t);
#define SUMIRE_AUDIO_COUNT 9410u
#define SUMIRE_AUDIO_BYTES 38883365u
#define SUMIRE_WIRE_BYTES 8318512u
#define SUMIRE_ENCODED_BYTES 38921005u
static const uint8_t sumire_encoded_sha[32] = { 0x65, 0x47, 0x58, 0x0c, 0x2d, 0x57, 0x19, 0xbb, 0xac, 0x97, 0xa4, 0x12, 0xad, 0xff, 0x80, 0xd2, 0x88, 0x39, 0x3d, 0x6a, 0x73, 0x45, 0x7c, 0xe9, 0x94, 0x63, 0x6a, 0x9e, 0x3e, 0x07, 0xe6, 0xe1 };
static const uint8_t sumire_wire_sha[32] = { 0x35, 0xe0, 0x9b, 0xc5, 0xda, 0x58, 0x96, 0x6d, 0x0a, 0xc1, 0x8f, 0x21, 0x9e, 0xc8, 0x4c, 0x2b, 0xed, 0xaf, 0xbd, 0x3f, 0xc3, 0xe1, 0xfc, 0x48, 0x39, 0x70, 0x51, 0x50, 0x01, 0x61, 0x5e, 0x72 };
#define SUMIRE_AUDIO_OLD 611u
#define SUMIRE_AUDIO_NEW 614u
#define SUMIRE_AUDIO_ENTRY 4132u
#define SUMIRE_AUDIO_START (20u + SUMIRE_AUDIO_OLD + SUMIRE_AUDIO_NEW)
static const uint8_t sumire_audio_sha[32] = { 0x80, 0x41, 0x40, 0x4e, 0x77, 0xd6, 0x22, 0x36, 0x95, 0xf3, 0x6f, 0x52, 0xf0, 0x83, 0xd8, 0x6b, 0x93, 0xca, 0x39, 0xaf, 0x7d, 0x9c, 0xde, 0x43, 0x0f, 0xe2, 0x43, 0xaf, 0x2b, 0x8a, 0x45, 0xe3 };
static uint8_t *sumire_audio_data;
static unsigned sumire_audio_seen;
static unsigned sumire_audio_lab, sumire_audio_file_read;
bool sumire_audio_lab_enabled(void);
bool
sumire_audio_lab_enabled(void)
{
    return __atomic_load_n(&sumire_audio_lab, __ATOMIC_ACQUIRE) != 0;
}
static uint8_t sumire_audio_test[4096] __attribute__((aligned(64)));

static bool
sumire_audio_matches(const void *src, size_t n, const uint8_t *wanted)
{
    uint8_t digest[32];
    SHA256_CTX hash;
    SHA256_Init(&hash);
    SHA256_Update(&hash, src, n);
    SHA256_Final(digest, &hash);
    return memcmp(wanted, digest, sizeof(digest)) == 0;
}

static uint32_t
sumire_audio_u32(const uint8_t *src)
{
    uint32_t n;
    memcpy(&n, src, sizeof(n));
    return n;
}

static int
sumire_audio_prepare(const uint8_t *data, unsigned int bytes)
{
    if (!data || bytes != SUMIRE_AUDIO_BYTES ||
        bytes != SUMIRE_AUDIO_START + SUMIRE_AUDIO_COUNT * SUMIRE_AUDIO_ENTRY ||
        !sumire_audio_matches(data, bytes, sumire_audio_sha) ||
        memcmp(data, "SMAUD041", 8) || sumire_audio_u32(data + 8) != SUMIRE_AUDIO_COUNT ||
        sumire_audio_u32(data + 12) != SUMIRE_AUDIO_OLD || sumire_audio_u32(data + 16) != SUMIRE_AUDIO_NEW)
        return EINVAL;
    uint32_t previous = 0;
    for (unsigned i = 0; i < SUMIRE_AUDIO_COUNT; i++) {
        const uint8_t *entry = data + SUMIRE_AUDIO_START + i * SUMIRE_AUDIO_ENTRY;
        uint32_t block = sumire_audio_u32(entry);
        uint64_t from = (uint64_t)block * 4096;
        if ((i && block <= previous) || block >= 1572864u ||
            (from < SUMIRE_METAL_OFF + SUMIRE_METAL_SIZE && from + 4096 > SUMIRE_METAL_OFF))
            return EINVAL;
        previous = block;
        uint64_t lba = op2_emmc.first_block + (uint64_t)block * 8u;
        if (lba > UINT32_MAX - 7u ||
            sdhc_read_multi_block((uint32_t)lba, sumire_audio_test, 8) ||
            !sumire_audio_matches(sumire_audio_test, 4096, entry + 4)) {
            printf("Sumire audio: root base mismatch index=%u, no audio trial\n", i);
            return EIO;
        }
    }
    return 0;
}

static void
sumire_audio_read(uint64_t offset, uint32_t bytes, uint8_t *out)
{
    if (!sumire_audio_data || !bytes || offset >= 6442450944ULL) return;
    uint64_t end = offset + bytes;
    unsigned lo = 0, hi = SUMIRE_AUDIO_COUNT;
    /* Exact extents verified on the unmounted development clone. A
     * read is not proof of a successful HAL factory or Initialize call. */
    if (offset < 6125342720ULL + 70240u && end > 6125342720ULL && !sumire_audio_file_read++)
        printf("Sumire audio: OP2NullAudio extent read\n");
    /* Page reads can include readahead. Only the process reports prove execution. */
    static const uint32_t lab_block[]={1495511u,1495493u,676047u,575171u};
    static unsigned lab_seen;
    for (unsigned i=0; i<sizeof(lab_block)/sizeof(lab_block[0]); ++i) {
        uint64_t addr=(uint64_t)lab_block[i]*4096ULL;
        if (offset<addr+4096 && end>addr &&
            !(__atomic_fetch_or(&lab_seen,1u<<i,__ATOMIC_RELAXED)&(1u<<i)))
            printf("Sumire servicepage id=%u\n",i);
    }
    /* First page of the port Info, module and stock layout on this clone.
     * Read-ahead may cover multiple blocks. Only UI events prove execution. */
    static const uint64_t pages[3]={6125527040ULL,6125432832ULL,3573317632ULL};
    static unsigned reported;
    for (unsigned i=0;i<3;i++) {
        unsigned bit=1u<<i;
        if (offset<pages[i]+4096 && end>pages[i] &&
            !(__atomic_fetch_or(&reported,bit,__ATOMIC_RELAXED)&bit))
            printf("Sumire wallpaper read=%u\n",i+1);
    }
    const uint8_t *records = sumire_audio_data + SUMIRE_AUDIO_START;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (sumire_audio_u32(records + mid * SUMIRE_AUDIO_ENTRY) < offset / 4096)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (; lo < SUMIRE_AUDIO_COUNT; lo++) {
        const uint8_t *entry = records + lo * SUMIRE_AUDIO_ENTRY;
        uint64_t start = (uint64_t)sumire_audio_u32(entry) * 4096;
        if (start >= end) break;
        uint64_t first = start > offset ? start : offset;
        uint64_t last = end < start + 4096 ? end : start + 4096;
        memcpy(out + (first - offset), entry + 36 + (first - start), last - first);
        if (!sumire_audio_seen++) printf("Sumire audio: first RAM root read\n");
    }
}

/* Expose only the two known launchd profiles to the mount callback. */
bool sumire_volatile_profiles(dev_t device, const uint8_t **base, const uint8_t **trial);
bool
sumire_volatile_profiles(dev_t device, const uint8_t **base, const uint8_t **trial)
{
    if (sumire_rc_mode != 3 || !sumire_rc_pages || !sumire_audio_data ||
        !sumire_var_ready || device != makedev(op2_emmc.bmajor, 1)) return false;
    *base = sumire_audio_data + 20;
    *trial = *base + SUMIRE_AUDIO_OLD;
    return true;
}

/* Выделяем служебные данные inflate из первых 64 КиБ ещё пустого
 * буфера временного тома и очищаем их до публикации. Размеры обоих
 * представлений зафиксированы при сборке. В потоке ровно один блок zlib. */
#define SUMIRE_Z_ARENA 65536u
_Static_assert(SUMIRE_Z_ARENA<=SUMIRE_RC_PAGE*SUMIRE_RC_INITIAL, "zlib arena");
_Static_assert(SUMIRE_WIRE_BYTES<=8u*1024u*1024u && SUMIRE_AUDIO_COUNT<=12288u,
    "stock payload capacity");
struct s68_zip { uint8_t *bytes; unsigned used; };

static voidpf
s68_zalloc(voidpf ctx, uInt items, uInt size)
{
    struct s68_zip *z=ctx;
    if (!items || !size || size>(SUMIRE_Z_ARENA-z->used)/items) return Z_NULL;
    unsigned n=items*size;
    voidpf p=z->bytes+z->used;
    z->used+=(n+15u)&~15u;
    return p;
}
static void
s68_zfree(voidpf ctx, voidpf p)
{
    (void)ctx; (void)p;
}
/* v69. Таблица в конце потока, без невыравненных чтений. Допускаются
 * только обратные ссылки на 2 КиБ буквальных данных в этом же профиле.
 * Полные хеши проверяются до и после восстановления. */
_Static_assert(SUMIRE_ENCODED_BYTES==SUMIRE_AUDIO_BYTES+SUMIRE_AUDIO_COUNT*4u,
    "invalid reference table");
_Static_assert(SUMIRE_AUDIO_BYTES==SUMIRE_AUDIO_START+SUMIRE_AUDIO_COUNT*SUMIRE_AUDIO_ENTRY &&
    SUMIRE_AUDIO_ENTRY==36u+4096u && SUMIRE_AUDIO_COUNT*2u<65536u, "invalid record");
static unsigned
s69_ref(const uint8_t *table, unsigned index)
{
    return (unsigned)table[2*index] | ((unsigned)table[2*index+1]<<8);
}
static uint8_t *
s69_fragment(uint8_t *data, unsigned index)
{
    return data+SUMIRE_AUDIO_START+SUMIRE_AUDIO_ENTRY*(index/2)+36+2048*(index&1);
}
static int
s69_restore(uint8_t *data)
{
    static const uint8_t zero[2048];
    uint8_t *table=data+SUMIRE_AUDIO_BYTES;
    for (unsigned i=0;i<2*SUMIRE_AUDIO_COUNT;++i) {
        unsigned ref=s69_ref(table,i);
        if (!ref) continue;
        uint8_t *dst=s69_fragment(data,i);
        if (ref>i || s69_ref(table,ref-1) || memcmp(dst,zero,sizeof zero)) return EINVAL;
        memcpy(dst,s69_fragment(data,ref-1),sizeof zero);
    }
    memset(table,0,SUMIRE_ENCODED_BYTES-SUMIRE_AUDIO_BYTES);
    return 0;
}
static int
s68_unpack(uint8_t *arena, uint8_t *out, uint8_t *in, unsigned bytes)
{
    if (!in || !arena || !out || bytes!=SUMIRE_WIRE_BYTES ||
        !sumire_audio_matches(in,bytes,sumire_wire_sha)) return EINVAL;
    struct s68_zip temp={arena,0};
    z_stream stream={0};
    stream.zalloc=s68_zalloc;
    stream.zfree=s68_zfree;
    stream.opaque=&temp;
    stream.next_in=in;
    stream.avail_in=bytes;
    stream.next_out=out;
    stream.avail_out=SUMIRE_ENCODED_BYTES;
    int err=EINVAL;
    if (inflateInit(&stream)==Z_OK) {
        int rc=inflate(&stream,Z_FINISH);
        if (rc==Z_STREAM_END && !stream.avail_in && !stream.avail_out &&
            stream.total_in==bytes && stream.total_out==SUMIRE_ENCODED_BYTES) err=0;
        if (inflateEnd(&stream)!=Z_OK) err=EINVAL;
    }
    memset(arena,0,SUMIRE_Z_ARENA);
    if (err) return err;
    if (!sumire_audio_matches(out,SUMIRE_ENCODED_BYTES,sumire_encoded_sha) ||
        s69_restore(out)) return EINVAL;
    return sumire_audio_prepare(out,SUMIRE_AUDIO_BYTES);
}

/* Полная копия v70. Весь вход проверяется до первой распаковки.
 * Таблица блоков лежит по возрастанию, ссылки ведут только на 2-КиБ
 * фрагменты. Дежурный комплект из ramdisk сохраняется в случае отказа. */
#define S70_BYTES 123781120u
#define S70_N 75938u
#define S70_PIECES 119054u
#define S70_GROUPS 3721u
#define S70_INDEX 1260u
#define S70_DIR (S70_INDEX + S70_N*44u)
#define S70_PAYLOAD (S70_DIR + S70_GROUPS*40u)
#define S70_BLOCK 65536u
#define S70_SLOTS 16u
#define S70_EXTRA (S70_BYTES+SUMIRE_Z_ARENA+S70_SLOTS*S70_BLOCK)
static const uint8_t s70_expected[32] = { 0x97, 0x69, 0x5a, 0xad, 0xff, 0x96, 0x3a, 0xdd, 0x92, 0x13, 0x4b, 0xca, 0x30, 0x66, 0xca, 0xfb, 0x24, 0x0b, 0x3f, 0xe8, 0x29, 0x47, 0x99, 0xa8, 0xeb, 0x5c, 0x99, 0x96, 0x09, 0x26, 0x29, 0x2b };
static uint8_t s70_profile[SUMIRE_AUDIO_START];
static uint8_t *s70_full;
static unsigned s70_tags[S70_SLOTS];
static unsigned s70_hits, s70_misses;
extern int sumire_usb_profile(uint8_t *, unsigned, unsigned);
_Static_assert(S70_BYTES<=160u*1024u*1024u && !(S70_BYTES % 8192u) &&
    S70_N<=98304u && S70_PIECES<=S70_N*2u && S70_GROUPS==(S70_PIECES+31u)/32u &&
    S70_INDEX==32u+SUMIRE_AUDIO_OLD+SUMIRE_AUDIO_NEW+3u &&
    S70_PAYLOAD<S70_BYTES && S70_SLOTS>0 && !(S70_SLOTS&(S70_SLOTS-1u)), "stock dimensions");

static unsigned
s70_u32(const uint8_t *src)
{
    return sumire_audio_u32(src);
}
static const uint8_t *
s70_record(const uint8_t *file, unsigned n)
{
    return file+S70_INDEX+44u*n;
}
static uint8_t *
s70_slot(uint8_t *file, unsigned slot)
{
    return file+S70_BYTES+SUMIRE_Z_ARENA+slot*S70_BLOCK;
}
static int
s70_inflate(uint8_t *file, unsigned group, unsigned slot)
{
    if (group>=S70_GROUPS || slot>=S70_SLOTS) return EINVAL;
    const uint8_t *d=file+S70_DIR+group*40u;
    unsigned start=s70_u32(d),n=s70_u32(d+4);
    if (start<S70_PAYLOAD || start>=S70_BYTES || !n || n>S70_BLOCK+64u ||
        n>S70_BYTES-start) return EINVAL;
    struct s68_zip temp={file+S70_BYTES,0};
    uint8_t *dst=s70_slot(file,slot);
    z_stream stream={0};
    stream.zalloc=s68_zalloc;
    stream.zfree=s68_zfree;
    stream.opaque=&temp;
    stream.next_in=file+start;
    stream.avail_in=n;
    stream.next_out=dst;
    stream.avail_out=S70_BLOCK;
    if (inflateInit(&stream)!=Z_OK) return EIO;
    int rc=inflate(&stream,Z_FINISH);
    bool ok=rc==Z_STREAM_END && stream.total_in==n && !stream.avail_in &&
        stream.total_out==S70_BLOCK && !stream.avail_out;
    if (inflateEnd(&stream)!=Z_OK || !ok || !sumire_audio_matches(dst,S70_BLOCK,d+8))
        return EIO;
    return 0;
}
static bool
s70_zero(const uint8_t *p,unsigned n)
{
    for (unsigned i=0;i<n;i++) if (p[i]) return false;
    return true;
}
static int
s70_check(uint8_t *file, unsigned bytes)
{
    if (!file || bytes!=S70_BYTES || !sumire_audio_matches(file,bytes,s70_expected))
        return EINVAL;
    if (memcmp(file,"SMPGD070",8) || s70_u32(file+8)!=S70_N ||
        s70_u32(file+12)!=S70_PIECES || s70_u32(file+16)!=S70_GROUPS ||
        s70_u32(file+20)!=S70_DIR || s70_u32(file+28) || !s70_zero(file+1257,3))
        return EINVAL;
    unsigned end=s70_u32(file+24);
    if (end<=S70_PAYLOAD || end>bytes || bytes-end>=8192 ||
        !s70_zero(file+end,bytes-end)) return EINVAL;
    unsigned off=S70_PAYLOAD;
    for (unsigned i=0;i<S70_GROUPS;i++) {
        const uint8_t *d=file+S70_DIR+i*40u;
        unsigned z=s70_u32(d+4);
        if (s70_u32(d)!=off || !z || z>end-off || z>S70_BLOCK+64u) return EINVAL;
        off+=z;
    }
    if (off!=end) return EINVAL;
    unsigned seen=0,last=0;
    for (unsigned i=0;i<S70_N;i++) {
        const uint8_t *rec=s70_record(file,i);
        unsigned block=s70_u32(rec);
        uint64_t at=(uint64_t)block*4096;
        if ((i && block<=last) || block>=1572864u ||
            (at<SUMIRE_METAL_OFF+SUMIRE_METAL_SIZE && at+4096>SUMIRE_METAL_OFF))
            return EINVAL;
        last=block;
        for (unsigned k=0;k<2;k++) {
            unsigned frag=s70_u32(rec+36+4*k);
            if (frag>=S70_PIECES || frag>seen) return EINVAL;
            if (frag==seen) seen++;
        }
    }
    if (seen!=S70_PIECES) return EINVAL;
    for (unsigned i=0;i<S70_GROUPS;i++) if (s70_inflate(file,i,0)) return EIO;
    unsigned used=((S70_PIECES-1u)%32u+1u)*2048u;
    uint8_t *tmp=s70_slot(file,0);
    if (!s70_zero(tmp+used,S70_BLOCK-used)) return EINVAL;
    printf("Sumire v70 groups=%u pieces=%u verified\n",S70_GROUPS,S70_PIECES);
    /* Только CMD18, не больше 128 секторов за обращение. Не обращаемся
     * к страницам вне списка. Валидация оригинала на устройстве обязательна. */
    for (unsigned i=0;i<S70_N;) {
        const uint8_t *rec=s70_record(file,i);
        unsigned block=s70_u32(rec),run=1;
        while (run<16 && i+run<S70_N && s70_u32(rec+44*run)==block+run) run++;
        uint64_t offset=(uint64_t)block*8;
        if (op2_emmc.first_block>UINT32_MAX-offset-(run*8u-1u) ||
            sdhc_read_multi_block((uint32_t)(op2_emmc.first_block+offset),tmp,run*8u)) return EIO;
        for (unsigned k=0;k<run;k++) {
            if (!sumire_audio_matches(tmp+4096*k,4096,rec+44*k+4)) {
                printf("Sumire v70 base mismatch index=%u\n",i+k);
                return EIO;
            }
        }
        if ((i>>14)!=((i+run)>>14)) printf("Sumire v70 base checked=%u\n",i+run);
        i+=run;
    }
    memset(file+S70_BYTES,0,S70_EXTRA-S70_BYTES);
    return 0;
}

/* Один потребитель под мьютексом eMMC. Не выделяем память при чтении.
 * Строка кэша действительна лишь после сверки хеша распакованной группы. */
static int
s70_fetch(uint64_t offset, uint32_t bytes, uint8_t *out)
{
    if (!s70_full || !out || offset>=6442450944ULL || bytes>6442450944ULL-offset)
        return EINVAL;
    uint64_t end=offset+bytes;
    unsigned lo=0,hi=S70_N;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if (s70_u32(s70_record(s70_full,mid))<offset/4096) lo=mid+1;
        else hi=mid;
    }
    for (;lo<S70_N;lo++) {
        const uint8_t *rec=s70_record(s70_full,lo);
        uint64_t block=(uint64_t)s70_u32(rec)*4096;
        if (block>=end) break;
        for (unsigned k=0;k<2;k++) {
            uint64_t start=block+k*2048;
            if (start>=end || start+2048<=offset) continue;
            unsigned frag=s70_u32(rec+36+k*4);
            if (frag>=S70_PIECES) return EIO;
            unsigned group=frag/32u,slot=group&(S70_SLOTS-1u);
            if (s70_tags[slot]!=group+1u) {
                s70_tags[slot]=0;
                if (s70_inflate(s70_full,group,slot)) return EIO;
                s70_tags[slot]=group+1u;
                __atomic_fetch_add(&s70_misses,1u,__ATOMIC_RELAXED);
            } else __atomic_fetch_add(&s70_hits,1u,__ATOMIC_RELAXED);
            uint64_t first=offset>start ? offset : start;
            uint64_t last=end<start+2048 ? end : start+2048;
            memcpy(out+(first-offset),s70_slot(s70_full,slot)+(frag%32)*2048+(first-start),last-first);
        }
    }
    return 0;
}

static bool
s70_boot(vm_offset_t *base,vm_size_t prefix)
{
    vm_size_t length=round_page(prefix+S70_EXTRA);
    if (kmem_alloc_flags(kernel_map,base,length,VM_KERN_MEMORY_BSD,
                         KMA_NOPAGEWAIT | KMA_ZERO)!=KERN_SUCCESS) {
        printf("Sumire v70 USB insufficient RAM\n");
        return false;
    }
    uint8_t *file=(uint8_t *)(*base+prefix);
    int err=sumire_usb_profile(file,S70_BYTES,0x97695aadu);
    if (!err) err=s70_check(file,S70_BYTES);
    if (err) {
        kmem_free(kernel_map,*base,length);
        *base=0;
        printf("Sumire v70 full rejected rc=%d fallback=13\n",err);
        return false;
    }
    memset(s70_tags,0,sizeof s70_tags);
    memcpy(s70_profile+20,file+32,SUMIRE_AUDIO_OLD+SUMIRE_AUDIO_NEW);
    s70_full=file;
    printf("Sumire v70 full ready pages=%u groups=%u bytes=%u\n",S70_N,S70_GROUPS,S70_BYTES);
    return true;
}

/* The shim places the extra segment immediately after md0 and before
 * the device tree. It is not part of the writable RAM disk. Match both
 * boundaries and the pinned contents before using any application blocks. */
static int
sumire_apps_segment(DTEntry chosen, void **bundle, unsigned int *length)
{
    DTEntry map = NULL;
    void *extent = NULL;
    unsigned int size = 0;
    uint64_t disk[2], apps[2];
    if (DTLookupEntry(NULL, "/chosen/memory-map", &map) != kSuccess ||
        DTGetProperty(map, "RAMDisk", &extent, &size) != kSuccess ||
        !extent || size != sizeof(disk)) return EINVAL;
    memcpy(disk, extent, sizeof(disk));
    if (DTGetProperty(chosen, "sumire-apps-lab", &extent, &size) != kSuccess ||
        !extent || size != sizeof(apps)) return EINVAL;
    memcpy(apps, extent, sizeof(apps));
    if (disk[0] < 0x80800000ULL || disk[0] > 0x81800000ULL || (disk[0] & 4095) ||
        disk[1] != 1048576 || apps[0] != disk[0] + disk[1] ||
        apps[1] != SUMIRE_WIRE_BYTES || !PE_state.deviceTreeHead) return EINVAL;
    vm_offset_t start = ml_static_ptovirt(apps[0]);
    vm_offset_t tail = ml_static_ptovirt(apps[0] + round_page(SUMIRE_WIRE_BYTES));
    if (!start || tail <= start || tail - start != round_page(SUMIRE_WIRE_BYTES) ||
        tail != (vm_offset_t)PE_state.deviceTreeHead) return EINVAL;
    *bundle = (void *)start;
    *length = SUMIRE_WIRE_BYTES;
    return 0;
}

static int
sumire_rc_init(void)
{
    int lab = 0;
    PE_parse_boot_argn("sumire_stack", &lab, sizeof(lab));
    if (sumire_rc_mode < 2) return 0;
    if (lab != 4 || sumire_rc_mode > 3 || !sumire_var_ready || op2_emmc_writable ||
        !op2_emmc_lock || sumire_var_blocks != SUMIRE_VAR_MAX_BYTES / EMMC_SECTOR_SIZE ||
        op2_emmc.nblocks != SUMIRE_VAR_START_BLOCK) return EINVAL;
    DTEntry node = NULL;
    unsigned int length = 0;
    void *bundle = NULL;
    bool trial=sumire_rc_mode==3;
    if (trial && (!sumire_metal_active ||
        DTLookupEntry(NULL, "/chosen", &node) != kSuccess ||
        sumire_apps_segment(node,&bundle,&length))) trial=false;
    vm_size_t maps=SUMIRE_RC_PAGES*(sizeof(uint16_t)+sizeof(uint8_t));
    vm_size_t pool=SUMIRE_RC_INITIAL*SUMIRE_RC_PAGE;
    vm_offset_t base=0;
    vm_size_t allocationSize=round_page(maps+pool+(trial ? SUMIRE_ENCODED_BYTES : 0));
    bool full=trial && length==SUMIRE_WIRE_BYTES &&
        sumire_audio_matches(bundle,length,sumire_wire_sha) && s70_boot(&base,maps+pool);
    if (!full && kmem_alloc_flags(kernel_map,&base,allocationSize,
        VM_KERN_MEMORY_BSD,KMA_NOPAGEWAIT | KMA_ZERO)!=KERN_SUCCESS) {
        printf("Sumire volatile: allocation failed, refusing mount\n");
        return ENOMEM;
    }
    if (trial && !full && s68_unpack((uint8_t *)(base+maps),(uint8_t *)(base+maps+pool),bundle,length)) {
        kmem_free(kernel_map,base,allocationSize);
        base=0;
        trial=false;
        if (kmem_alloc_flags(kernel_map,&base,round_page(maps+pool),
            VM_KERN_MEMORY_BSD,KMA_NOPAGEWAIT | KMA_ZERO)!=KERN_SUCCESS) return ENOMEM;
    }
    if (!trial && sumire_rc_mode==3) {
        printf("Sumire audio: probe failed, volatile storage only\n");
        sumire_rc_mode=2;
    }
    sumire_rc_limit=trial ? SUMIRE_RC_SLOTS : SUMIRE_RC_CONTROL_SLOTS;
    if (trial) {
        if (!full) printf("Sumire zlib packed=%u expanded=%u\n",length,SUMIRE_AUDIO_BYTES);
        printf("Sumire v70: scratch 16 MiB, limit 192 MiB in RAM\n");
    }
    sumire_rc_index = (uint16_t *)base;
    sumire_rc_valid = (uint8_t *)(sumire_rc_index + SUMIRE_RC_PAGES);
    sumire_rc_pages = (uint8_t *)base + maps;
    sumire_rc_seed();
    if (sumire_rc_mode == 3) {
        sumire_audio_data = full ? s70_profile : sumire_rc_pages + pool;
        __atomic_store_n(&sumire_audio_lab, 1u, __ATOMIC_RELEASE);
        printf("Sumire audio: validated %u root blocks in RAM\n", full ? S70_N : SUMIRE_AUDIO_COUNT);
    }
    printf("Sumire volatile: mode=%d var_ram_mib=%u persistent=0\n", sumire_rc_mode, sumire_rc_limit / 256);
    return 0;
}
#endif

static void op2_emmc_strategy(buf_t bp)
{
	int error = 0;
	caddr_t vaddr = NULL;
	dev_t dev = buf_device(bp);
	uint64_t off = (uint64_t)buf_blkno(bp) * op2_emmc.secsize;
	uint32_t count = buf_count(bp);
	uint64_t part_bytes = op2_emmc_device_blocks(dev) * op2_emmc.secsize;
	uint64_t first_block = op2_emmc.first_block;

	buf_setresid(bp, count);
	if (minor(dev) == 1) {
		if (!sumire_var_ready) {
			error = ENXIO;
			goto done;
		}
		first_block += SUMIRE_VAR_START_BLOCK;
	}
	if (!(buf_flags(bp) & B_READ)) {
		if (!op2_emmc_device_writable(dev)) {
			error = EROFS;
			goto done;
		}
	}
	if (off > part_bytes || count > part_bytes - off) {
		op2_emmc_fail_oob++;
		op2_emmc_fail_record('O', 0, EINVAL, (uint64_t)buf_blkno(bp), count);
		printf("OP2 eMMC FAIL oob: blkno=%lld count=%u off=%llu part=%llu\n",
		    (long long)buf_blkno(bp), count,
		    (unsigned long long)off, (unsigned long long)part_bytes);
		error = EINVAL;
		goto done;
	}
	if (count == 0) {
		goto done;
	}
	if (buf_map(bp, &vaddr)) {
		op2_emmc_fail_map++;
		op2_emmc_fail_record('M', 0, ENOMEM, (uint64_t)buf_blkno(bp), count);
		printf("OP2 eMMC FAIL buf_map: blkno=%lld count=%u flags=0x%x reads=%llu rd_fail=%llu map_fail=%llu\n",
		    (long long)buf_blkno(bp), count, buf_flags(bp),
		    (unsigned long long)op2_emmc_read_blocks,
		    (unsigned long long)op2_emmc_fail_rd,
		    (unsigned long long)op2_emmc_fail_map);
		error = EIO;
		goto done;
	}

#if defined(ARM64_BOARD_SUMIRE)
    uint64_t queued = ml_get_timebase(), lent = 0;
    bool read = (buf_flags(bp) & B_READ) != 0;
    bool root = !op2_emmc_writable && minor(dev) == 0 && read;
    if (sumire_var_order) {
        if (root)
            __atomic_fetch_add(&sumire_root_waiters, 1, __ATOMIC_RELAXED);
        else
            lck_mtx_lock(sumire_var_order);
    }
#endif
    if (op2_emmc_lock) lck_mtx_lock(op2_emmc_lock);
#if defined(ARM64_BOARD_SUMIRE)
    uint64_t locked = ml_get_timebase();
    if (sumire_var_order && root)
        __atomic_fetch_sub(&sumire_root_waiters, 1, __ATOMIC_RELAXED);
#endif
#if defined(ARM64_BOARD_SUMIRE)
    if (sumire_rc_mode >= 2) {
        if (!sumire_rc_pages) {
            error = EIO;
            goto sumire_rc_finish;
        }
        if (!read) {
            error = minor(dev) == 1 ? sumire_rc_store(off, count, (const uint8_t *)vaddr, first_block) : EROFS;
            if (!error) buf_setresid(bp, 0);
            goto sumire_rc_finish;
        }
        if (minor(dev) == 1 && sumire_rc_fetch(off, count, (uint8_t *)vaddr, true)) {
            buf_setresid(bp, 0);
            goto sumire_rc_finish;
        }
    }
#endif
    for (uint32_t done_bytes = 0; done_bytes < count; done_bytes += EMMC_SECTOR_SIZE) {
		uint64_t lba = first_block + ((off + done_bytes) / EMMC_SECTOR_SIZE);
		uint32_t chunk = MIN(EMMC_SECTOR_SIZE, count - done_bytes);
		if (op2_emmc_multi_ok < 0) {
			int en = 1;
			PE_parse_boot_argn("op2_emmc_multi", &en, sizeof(en));
			op2_emmc_multi_ok = en ? 1 : 0;
			if (op2_emmc_multi_ok) {
				/* Self-test: 32 sectors via CMD18 must match 32 CMD17 reads
				 * byte for byte, or multi-block stays off this boot. */
				static uint8_t st_multi[32 * EMMC_SECTOR_SIZE] __attribute__((aligned(64)));
				static uint8_t st_single[32 * EMMC_SECTOR_SIZE] __attribute__((aligned(64)));
				uint32_t st_lba = (uint32_t)(op2_emmc.first_block + 2048);
				int st_rc = sdhc_read_multi_block(st_lba, st_multi, 32);
				int st_ok = (st_rc == 0);
				for (uint32_t k = 0; st_ok && k < 32; k++) {
					if (op2_emmc_read_retry(st_lba + k, st_single + k * EMMC_SECTOR_SIZE) != 0) {
						st_ok = 0;
					}
				}
				if (st_ok && memcmp(st_multi, st_single, sizeof(st_multi)) != 0) {
					st_ok = 0;
				}
				op2_emmc_multi_ok = st_ok;
				printf("OP2 eMMC: multi-block self-test %s (rc=%d)\n", st_ok ? "PASSED" : "FAILED", st_rc);
			}
			printf("OP2 eMMC: multi-block reads %s\n", op2_emmc_multi_ok ? "enabled" : "disabled");
		}
		if ((buf_flags(bp) & B_READ) && op2_emmc_dma_ok < 0 && op2_emmc_multi_ok > 0) {
			op2_emmc_dma_selftest();
		}
		if ((buf_flags(bp) & B_READ) && op2_emmc_dma_ok > 0 && chunk == EMMC_SECTOR_SIZE &&
		    (count - done_bytes) >= 2 * EMMC_SECTOR_SIZE) {
			uint32_t nblk = MIN((count - done_bytes) / EMMC_SECTOR_SIZE, OP2_DMA_MAX_SECTORS);
			int drc = sdhc_read_dma((uint32_t)lba, (uint8_t *)vaddr + done_bytes, nblk);
			if (drc == 0) {
				op2_emmc_read_blocks += nblk;
				op2_emmc_dma_cmds++;
				done_bytes += (nblk - 1) * EMMC_SECTOR_SIZE; /* loop adds the last one */
				buf_setresid(bp, count - (done_bytes + EMMC_SECTOR_SIZE));
				continue;
			}
			op2_emmc_dma_fails++;
			if (op2_emmc_dma_fails >= 8 && op2_emmc_dma_fails * 100 > op2_emmc_dma_cmds) {
				op2_emmc_dma_ok = 0;
				printf("OP2 eMMC: DMA reads DISABLED (%llu failures in %llu)\n",
				    (unsigned long long)op2_emmc_dma_fails, (unsigned long long)op2_emmc_dma_cmds);
			}
			/* fall through: the PIO paths below */
		}
		if ((buf_flags(bp) & B_READ) && op2_emmc_multi_ok > 0 &&
		    chunk == EMMC_SECTOR_SIZE &&
		    ((((uintptr_t)vaddr + done_bytes) & 3) == 0) &&
		    (count - done_bytes) >= 2 * EMMC_SECTOR_SIZE) {
			uint32_t nblk = (count - done_bytes) / EMMC_SECTOR_SIZE;
			if (nblk > 128) {
				nblk = 128;
			}
			int mrc = sdhc_read_multi_block((uint32_t)lba, (uint8_t *)vaddr + done_bytes, nblk);
			if (mrc == 0) {
				op2_emmc_read_blocks += nblk;
				if (++op2_emmc_multi_cmds == 1) printf("eMMC: CMD18 used for user read, blocks=%u\n", nblk);
				done_bytes += (nblk - 1) * EMMC_SECTOR_SIZE; /* loop adds the last one */
				buf_setresid(bp, count - (done_bytes + EMMC_SECTOR_SIZE));
				continue;
			}
			op2_emmc_multi_fails++;
			if (op2_emmc_multi_fails <= 4) {
				printf("OP2 eMMC: multi-block read failed rc=%d lba=%llu n=%u (fails=%llu), single-block fallback\n",
				    mrc, (unsigned long long)lba, nblk, (unsigned long long)op2_emmc_multi_fails);
			}
			if (op2_emmc_multi_fails >= 8 && op2_emmc_multi_fails * 100 > op2_emmc_multi_cmds) {
				op2_emmc_multi_ok = 0;
				printf("OP2 eMMC: multi-block reads DISABLED (too many failures)\n");
			}
			/* fall through: this sector via the proven single-block path */
		}
		if (buf_flags(bp) & B_READ) {
			uint8_t *dst = (chunk == EMMC_SECTOR_SIZE && (((uintptr_t)vaddr + done_bytes) & 3) == 0) ?
			    (uint8_t *)vaddr + done_bytes : op2_sector_buf;
			int rc = op2_emmc_read_retry((uint32_t)lba, dst);
			if (rc) {
				op2_emmc_fail_rd++;
				op2_emmc_fail_record('R', lba, rc, (uint64_t)buf_blkno(bp), count);
				if (op2_emmc_fail_rd <= 8) {
					printf("OP2 eMMC FAIL read: lba=%llu rc=%d blkno=%lld count=%u reads=%llu rd_fail=%llu\n",
					    (unsigned long long)lba, rc, (long long)buf_blkno(bp), count,
					    (unsigned long long)op2_emmc_read_blocks,
					    (unsigned long long)op2_emmc_fail_rd);
				}
				error = EIO;
				break;
			}
			if ((op2_emmc_read_blocks % 200000) == 0) {
				printf("OP2 eMMC: blocks read=%llu rd_fail=%llu wr_fail=%llu map_fail=%llu oob=%llu\n",
				    (unsigned long long)op2_emmc_read_blocks,
				    (unsigned long long)op2_emmc_fail_rd,
				    (unsigned long long)op2_emmc_fail_wr,
				    (unsigned long long)op2_emmc_fail_map,
				    (unsigned long long)op2_emmc_fail_oob);
			}
			if (dst == op2_sector_buf) {
				memcpy(vaddr + done_bytes, op2_sector_buf, chunk);
			}
		} else {
			if (chunk < EMMC_SECTOR_SIZE) {
				int rc = op2_emmc_read_retry((uint32_t)lba, op2_sector_buf);
				if (rc) {
					op2_emmc_fail_rd++;
					op2_emmc_fail_record('m', lba, rc, (uint64_t)buf_blkno(bp), count);
					if (op2_emmc_fail_rd <= 8) {
						printf("OP2 eMMC FAIL rmw-read: lba=%llu rc=%d rd_fail=%llu\n",
						    (unsigned long long)lba, rc,
						    (unsigned long long)op2_emmc_fail_rd);
					}
					error = EIO;
					break;
				}
				memcpy(op2_sector_buf, vaddr + done_bytes, chunk);
				error = op2_emmc_write_retry((uint32_t)lba, op2_sector_buf);
			} else {
				error = op2_emmc_write_retry((uint32_t)lba, (const uint8_t *)(vaddr + done_bytes));
			}
			if (error) {
				op2_emmc_fail_wr++;
				op2_emmc_fail_record('W', lba, error, (uint64_t)buf_blkno(bp), count);
				if (op2_emmc_fail_wr <= 8) {
					printf("OP2 eMMC FAIL write: lba=%llu rc=%d wr_fail=%llu\n",
					    (unsigned long long)lba, error,
					    (unsigned long long)op2_emmc_fail_wr);
				}
				error = EIO;
				break;
			}
			static uint64_t op2_emmc_write_blocks = 0;
			op2_emmc_write_blocks++;
			if (op2_emmc_write_blocks == 1 || (op2_emmc_write_blocks % 50000) == 0) {
				printf("OP2 eMMC: blocks written=%llu (last LBA=%llu)\n",
				    (unsigned long long)op2_emmc_write_blocks, (unsigned long long)lba);
			}
		}
        buf_setresid(bp, count - (done_bytes + chunk));
#if defined(ARM64_BOARD_SUMIRE)
        if (!read && minor(dev) == 1)
            sumire_io_lend(done_bytes + chunk, count, &lent);
#endif
    }
#if defined(ARM64_BOARD_SUMIRE)
    if (!error && root) {
        sumire_metal_read(off, count, vaddr);
        if (s70_full) {
            error=s70_fetch(off,count,(uint8_t *)vaddr);
            if (error) {
                buf_setresid(bp,count);
                printf("Sumire v70 group read failed rc=%d\n",error);
            } else if (!sumire_audio_seen++) printf("Sumire audio: first RAM root read\n");
        } else sumire_audio_read(off, count, (uint8_t *)vaddr);
    }
    if (!error && read && minor(dev) == 1 && sumire_rc_mode >= 2 &&
        !sumire_rc_fetch(off, count, (uint8_t *)vaddr, false)) {
        error = EIO;
        buf_setresid(bp, count);
    }
sumire_rc_finish:
    sumire_record_io(queued, locked, read, count, error, root, lent);
#endif
    if (op2_emmc_lock) lck_mtx_unlock(op2_emmc_lock);
#if defined(ARM64_BOARD_SUMIRE)
    if (sumire_var_order && !root)
        lck_mtx_unlock(sumire_var_order);
#endif
    buf_unmap(bp);

done:
	if (error) {
		buf_seterror(bp, error);
	}
	buf_biodone(bp);
}

#if defined(ARM64_BOARD_SUMIRE)
bool op2_emmc_is_sumire_var(dev_t dev);

bool
op2_emmc_is_sumire_var(dev_t dev)
{
	return sumire_var_ready && dev == makedev(op2_emmc.bmajor, 1);
}
#endif

static int op2_emmc_ioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flag,
    __unused struct proc *p, int is_char)
{
	uint32_t *f = (uint32_t *)(void *)data;
	uint64_t *o = (uint64_t *)(void *)data;

	switch (cmd) {
#if defined(ARM64_BOARD_SUMIRE)
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE: {
		if (!op2_emmc_lock)
			return ENXIO;
        if (sumire_var_order) lck_mtx_lock(sumire_var_order);
        lck_mtx_lock(op2_emmc_lock);
        /* A volatile sync orders memory only. Never issue a cache command. */
        int error = sumire_rc_mode >= 2 ? 0 : op2_emmc_flush_cache();
        lck_mtx_unlock(op2_emmc_lock);
        if (sumire_var_order) lck_mtx_unlock(sumire_var_order);
		return error;
	}
#endif
	case DKIOCGETBLOCKSIZE:
		*f = op2_emmc.secsize;
		return 0;
	case DKIOCSETBLOCKSIZE:
		if (is_char) return ENODEV;
		if (*f != EMMC_SECTOR_SIZE) return EINVAL;
		return 0;
	case DKIOCGETPHYSICALBLOCKSIZE:
		*f = EMMC_SECTOR_SIZE;
		return 0;
	case DKIOCGETBLOCKCOUNT:
		*o = op2_emmc_device_blocks(dev);
		return 0;
	case DKIOCISWRITABLE:
		*f = op2_emmc_device_writable(dev) ? 1 : 0;
		return 0;
	case DKIOCGETMAXBLOCKCOUNTREAD:
		*o = 2048; /* 1 MB */
		return 0;
	case DKIOCGETMAXBLOCKCOUNTWRITE:
		*o = op2_emmc_device_writable(dev) ? 2048 : 0;
		return 0;
	case DKIOCGETMAXSEGMENTCOUNTREAD:
	case DKIOCGETMAXSEGMENTCOUNTWRITE:
		*o = 1;
		return 0;
	default:
		return ENOTTY;
	}
}

static int op2_emmc_bioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *p)
{
	return op2_emmc_ioctl(dev, cmd, data, flag, p, 0);
}

static int op2_emmc_cioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *p)
{
	return op2_emmc_ioctl(dev, cmd, data, flag, p, 1);
}

static int op2_emmc_psize(dev_t dev)
{
	return op2_emmc.ready ? (int)MIN(op2_emmc_device_blocks(dev), INT_MAX) : -1;
}

static int op2_emmc_read(dev_t dev, struct uio *uio, __unused int ioflag)
{
	return physio(op2_emmc_strategy, NULL, dev, B_READ, minphys, uio, (int)op2_emmc.secsize);
}

static int op2_emmc_write(dev_t dev, struct uio *uio, __unused int ioflag)
{
	if (!op2_emmc_device_writable(dev)) {
		return EROFS;
	}
	return physio(op2_emmc_strategy, NULL, dev, B_WRITE, minphys, uio, (int)op2_emmc.secsize);
}

static struct bdevsw op2_emmc_bdevsw = {
	.d_open     = op2_emmc_open,
	.d_close    = op2_emmc_close,
	.d_strategy = op2_emmc_strategy,
	.d_ioctl    = op2_emmc_bioctl,
	.d_dump     = eno_dump,
	.d_psize    = op2_emmc_psize,
	.d_type     = D_DISK,
};

static struct cdevsw op2_emmc_cdevsw = {
	.d_open       = op2_emmc_open,
	.d_close      = op2_emmc_close,
	.d_read       = op2_emmc_read,
	.d_write      = op2_emmc_write,
	.d_ioctl      = op2_emmc_cioctl,
	.d_stop       = eno_stop,
	.d_reset      = eno_reset,
	.d_ttys       = NULL,
	.d_select     = eno_select,
	.d_mmap       = eno_mmap,
	.d_strategy   = eno_strat,
	.d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc,
	.d_type       = D_DISK,
};

#if defined(ARM64_BOARD_SUMIRE)
static void
sumire_emmc_probe_var(const char *partition)
{
	int enabled = 0;
	PE_parse_boot_argn("sumire_var", &enabled, sizeof(enabled));
	if (!enabled || strcmp(partition, "userdata") != 0 || op2_emmc_writable) {
		return;
	}
	if (op2_emmc.nblocks < SUMIRE_VAR_START_BLOCK + SUMIRE_VAR_MIN_BYTES / EMMC_SECTOR_SIZE ||
	    op2_emmc.first_block > UINT32_MAX - SUMIRE_VAR_START_BLOCK - SUMIRE_VAR_MIN_BYTES / EMMC_SECTOR_SIZE) {
		printf("Sumire var: userdata is too small or outside controller address space\n");
		return;
	}
	uint32_t header_lba = (uint32_t)(op2_emmc.first_block + SUMIRE_VAR_START_BLOCK + 2);
	if (op2_emmc_read_retry(header_lba, op2_sector_buf) != 0) {
		printf("Sumire var: cannot read volume header\n");
		return;
	}
	const uint8_t *header = op2_sector_buf;
	uint32_t block_size = ((uint32_t)header[40] << 24) | ((uint32_t)header[41] << 16) |
	    ((uint32_t)header[42] << 8) | header[43];
	uint32_t block_count = ((uint32_t)header[44] << 24) | ((uint32_t)header[45] << 16) |
	    ((uint32_t)header[46] << 8) | header[47];
	const uint64_t volume_bytes = (uint64_t)block_size * block_count;
	if (header[0] != 'H' || (header[1] != '+' && header[1] != 'X') ||
	    block_size < EMMC_SECTOR_SIZE || (block_size & (block_size - 1)) != 0 ||
(volume_bytes != SUMIRE_VAR_MIN_BYTES && volume_bytes != SUMIRE_VAR_MAX_BYTES) ||
volume_bytes / EMMC_SECTOR_SIZE > op2_emmc.nblocks - SUMIRE_VAR_START_BLOCK ||
op2_emmc.first_block + SUMIRE_VAR_START_BLOCK + volume_bytes / EMMC_SECTOR_SIZE - 1 > UINT32_MAX) {
	printf("Sumire var: unsupported HFS geometry at userdata + 8 GiB\n");
		return;
	}
	sumire_var_blocks = volume_bytes / EMMC_SECTOR_SIZE;
	sumire_var_ready = true;
	op2_emmc.nblocks = SUMIRE_VAR_START_BLOCK;
	printf("Sumire var: /dev/disk0s2 volatile view at userdata + 8 GiB (%llu MiB)\n", (unsigned long long)(volume_bytes >> 20));
}
#endif

#if defined(ARM64_BOARD_SUMIRE)
/* The Xperia probe selects the card in single-bit SDR, unlike the LK handoff.
 * CMD6 changes only volatile EXT_CSD[183] (BUS_WIDTH), with clock, voltage,
 * partition and timing left alone. Run once before publishing either volume. */
static int
sumire_set_width(unsigned width)
{
	const uint16_t r1 = SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT;
	const uint32_t bad = 0xfdffe088u; /* R1 errors including SWITCH_ERROR */
	const uint8_t mask = SDHCI_CTRL_4BITBUS | SDHCI_CTRL_8BITBUS;
	const uint8_t bits = width == 8 ? SDHCI_CTRL_8BITBUS : 0;
	const uint32_t value = width == 8 ? 2u : 0u;
	uint32_t status = 0;
	if ((width != 1 && width != 8) || op2_emmc_dat0_wait() != 0)
		return EIO;
	sdhc_wr16(SDHCI_TRANSFER_MODE, 0);
	int rc = sdhc_send_cmd(6, (3u << 24) | (183u << 16) | (value << 8),
	    (r1 & ~3u) | SDHCI_CMD_RESP_SHORT_BUSY, &status);
	if (rc || (status & bad) || op2_emmc_dat0_wait() != 0)
		return EIO;
	/* The status response uses CMD, independently of the data bus width. */
	for (unsigned i = 0; i < 40; ++i) {
		if (sdhc_send_cmd(13, 1u << 16, r1, &status) || (status & bad))
			return EIO;
		if ((status & 0x1f00u) == 0x0900u) {
			uint8_t control = sdhc_rd8(SDHCI_HOST_CONTROL);
			sdhc_wr8(SDHCI_HOST_CONTROL, (uint8_t)((control & ~mask) | bits));
			__asm__ volatile("dsb sy" ::: "memory");
			delay(100);
			return (sdhc_rd8(SDHCI_HOST_CONTROL) & mask) == bits ? 0 : EIO;
		}
		delay(1000);
	}
	return ETIMEDOUT;
}

enum { SUMIRE_PROBE_BLOCKS = 128, SUMIRE_PROBE_LEN = 128 * EMMC_SECTOR_SIZE };
static const uint32_t sumire_read_offsets[] = { 0, 2048, 16384, 131072 };
#define SUMIRE_PROBE_RUNS (sizeof(sumire_read_offsets) / sizeof(sumire_read_offsets[0]))
static uint8_t sumire_reference[SUMIRE_PROBE_RUNS][SUMIRE_PROBE_LEN] __attribute__((aligned(64)));
static uint8_t sumire_testbuf[SUMIRE_PROBE_LEN] __attribute__((aligned(64)));

static int
sumire_compare_reads(unsigned width, bool reference)
{
	uint64_t t0 = ml_get_timebase();
	for (unsigned i = 0; i < SUMIRE_PROBE_RUNS; ++i) {
		uint32_t lba = (uint32_t)op2_emmc.first_block + sumire_read_offsets[i];
		uint8_t *buf = reference ? sumire_reference[i] : sumire_testbuf;
		if (!reference)
			memset(buf, 0xa5, SUMIRE_PROBE_LEN);
		if (sdhc_read_multi_block(lba, buf, SUMIRE_PROBE_BLOCKS) != 0)
			return EIO;
		if (!reference && memcmp(buf, sumire_reference[i], SUMIRE_PROBE_LEN) != 0)
			return EIO;
	}
	uint64_t dt = ml_get_timebase() - t0;
	printf("Sumire bus: width=%u bytes=%u us=%llu hc=%02x reference=%d\n", width,
	    (unsigned)(SUMIRE_PROBE_RUNS * SUMIRE_PROBE_LEN), dt * 10 / 192,
	    sdhc_rd8(SDHCI_HOST_CONTROL), reference);
	/* Check CMD17 independently of CMD18, including the HFS+ header. */
	for (unsigned i = 0; i < SUMIRE_PROBE_RUNS; ++i) {
		uint32_t lba = (uint32_t)op2_emmc.first_block + sumire_read_offsets[i] + 2;
		if (sdhc_read_single_block(lba, sumire_testbuf) ||
		    memcmp(sumire_testbuf, sumire_reference[i] + 2 * EMMC_SECTOR_SIZE, EMMC_SECTOR_SIZE))
			return EIO;
	}
	return 0;
}

static int
sumire_probe_width(const char *partition)
{
	int width = 1;
	PE_parse_boot_argn("sumire_bus", &width, sizeof(width));
	if (width != 8 || !sumire_emmc_probe_clock || strcmp(partition, "userdata") ||
	    op2_emmc_writable || op2_emmc.nblocks < 131072 + SUMIRE_PROBE_BLOCKS ||
	    op2_emmc.first_block > UINT32_MAX - 131072 - SUMIRE_PROBE_BLOCKS ||
	    (sdhc_rd8(SDHCI_HOST_CONTROL) & (SDHCI_CTRL_4BITBUS | SDHCI_CTRL_8BITBUS)))
		return 0;
	/* Read a non-constant data set on the stock path before changing anything. */
	if (sumire_compare_reads(1, true) ||
	    sumire_reference[0][1024] != 'H' ||
	    (sumire_reference[0][1025] != '+' && sumire_reference[0][1025] != 'X')) {
		printf("Sumire bus: no verified HFS baseline, keeping original width\n");
		return 0;
	}
	int rc = sumire_set_width(8);
	if (!rc && !sumire_compare_reads(8, false) && !sumire_compare_reads(8, false)) {
		printf("Sumire bus: verified 8-bit SDR, CMD17+CMD18, 20 MHz PIO\n");
		return 0;
	}
	printf("Sumire bus: wide test failed switch=%d, restoring 1-bit\n", rc);
	if (sumire_set_width(1) || sumire_compare_reads(1, false)) {
		printf("Sumire bus: restore unverified, refusing to mount\n");
		return EIO;
	}
	printf("Sumire bus: verified fallback to 1-bit\n");
	return 0;
}
#endif

static int op2_emmc_init(void)
{
	char want[64] = "userdata";
	PE_parse_boot_argn("emmcroot", want, sizeof(want));

#if defined(ARM64_BOARD_SUMIRE)
	int rw = 0;
#else
	int rw = 1;
#endif
    PE_parse_boot_argn("emmcrw", &rw, sizeof(rw));
#if defined(ARM64_BOARD_SUMIRE)
    int rootrw = 0;
    PE_parse_boot_argn("rootrw", &rootrw, sizeof(rootrw));
    PE_parse_boot_argn("sumire_var", &sumire_rc_mode, sizeof(sumire_rc_mode));
    if ((sumire_rc_mode != 2 && sumire_rc_mode != 3) || rw || rootrw || strcmp(want, "userdata")) {
        printf("Sumire volatile: incompatible arguments, refusing mount\n");
        return EROFS;
    }
#endif
	if (rw != 0) {
		op2_emmc_writable = 1;
		printf("OP2 eMMC: write support ENABLED for partition \"%s\"\n", want);
	}

	op2_emmc.regs = ml_io_map(SDHC_REG_BASE, 0x200);
	op2_emmc.core_regs = ml_io_map(SDHC_CORE_BASE, 0x800);
	op2_emmc.secsize = EMMC_SECTOR_SIZE;

	if (!op2_emmc.regs || !op2_emmc.core_regs) {
		printf("OP2 eMMC: failed to map MMIO registers\n");
		return ENXIO;
	}

	if (!op2_emmc_grp) {
		op2_emmc_grp = lck_grp_alloc_init("op2_emmc", LCK_GRP_ATTR_NULL);
		if (op2_emmc_grp) {
			op2_emmc_lock = lck_mtx_alloc_init(op2_emmc_grp, LCK_ATTR_NULL);
		}
	}

	if (op2_emmc_lock) lck_mtx_lock(op2_emmc_lock);
	int error = sdhc_init_card();
#if defined(ARM64_BOARD_SUMIRE)
	if (!error && sumire_emmc_probe_clock) {
		error = sumire_sdhc_clock(true);
		printf("Sumire eMMC: 20 MHz legacy clock rc=%d\n", error);
	}
#endif
	if (error == 0) {
		error = op2_emmc_find_partition(want);
#if defined(ARM64_BOARD_SUMIRE)
		if (error == 0) {
            error = sumire_probe_width(want);
            if (!error)
            {
                sumire_metal_check(want);
                sumire_emmc_probe_var(want);
                error = sumire_rc_init();
            }
		}
#endif
	}
	if (op2_emmc_lock) lck_mtx_unlock(op2_emmc_lock);
	if (error) {
		return error;
	}

#if defined(ARM64_BOARD_SUMIRE)
    int lab = 0;
    PE_parse_boot_argn("sumire_stack", &lab, sizeof(lab));
    if (lab == 4 && sumire_var_ready && !op2_emmc_writable && op2_emmc_lock &&
        op2_emmc.nblocks == SUMIRE_VAR_START_BLOCK) {
        sumire_var_order = lck_mtx_alloc_init(op2_emmc_grp, LCK_ATTR_NULL);
        printf("Sumire IO2: root-priority=%u quantum=4096\n", sumire_io_priority(0));
    }
#endif
	op2_emmc.bmajor = bdevsw_add(-1, &op2_emmc_bdevsw);
	if (op2_emmc.bmajor < 0) {
		printf("OP2 eMMC: bdevsw_add failed\n");
		return ENXIO;
	}
	op2_emmc.cmajor = cdevsw_add_with_bdev(-1, &op2_emmc_cdevsw, op2_emmc.bmajor);
	if (op2_emmc.cmajor < 0) {
		printf("OP2 eMMC: cdevsw_add failed\n");
		bdevsw_remove(op2_emmc.bmajor, &op2_emmc_bdevsw);
		return ENXIO;
	}

	op2_emmc.bdev = makedev(op2_emmc.bmajor, 0);
	devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "emmcroot0");
	devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "remmcroot0");

	/* Standard Darwin/iOS disk aliases for fsck and launchd root checks */
	devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0");
	devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0");
	devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s1");
	devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s1");
#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_var_ready) {
		devfs_make_node(makedev(op2_emmc.bmajor, 1), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s2");
		devfs_make_node(makedev(op2_emmc.cmajor, 1), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s2");
	}
#else
	devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s2");
	devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s2");
#endif
	devfs_make_node(op2_emmc.bdev, DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, 0640, "disk0s1s1");
	devfs_make_node(makedev(op2_emmc.cmajor, 0), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, 0640, "rdisk0s1s1");

#if defined(ARM64_BOARD_SUMIRE)
	extern void sumire_stack_start(void);
	sumire_stack_start();
#endif
	op2_emmc.ready = true;
	printf("OP2 eMMC: registered /dev/emmcroot0 (bmajor=%d, cmajor=%d) for \"%s\" (%llu blocks)\n",
	       op2_emmc.bmajor, op2_emmc.cmajor, want, op2_emmc.nblocks);
	return 0;
}

#if defined(ARM64_BOARD_SUMIRE)
bool sumire_emmc_readonly_device(dev_t dev);
bool
sumire_emmc_readonly_device(dev_t dev)
{
  return op2_emmc.ready && dev == op2_emmc.bdev && !op2_emmc_writable;
}
#endif

int op2_emmc_rootdev(dev_t *dev)
{
	int error = 0;
	if (!op2_emmc.ready) {
		error = op2_emmc_init();
	}
	if (!error) {
		*dev = op2_emmc.bdev;
	}
	return error;
}

#endif /* ARM64_BOARD_CONFIG_MSM8994 */

#if defined(ARM64_BOARD_SUMIRE)
#include <sys/proc_internal.h>
#include <kern/thread_call.h>
#include <kern/thread.h>

extern int hz;
extern void sumire_stack_task(task_t task, const char *name, int pid);
void sumire_stack_start(void);
int sumire_service_trace;
static thread_call_t sumire_stall_call;
static unsigned sumire_stall_sequence, sumire_ui_services;
static bool sumire_short_samples;
static thread_call_t sumire_audio_key_call;
static uint64_t sumire_audio_key_at;
static unsigned sumire_audio_keys, sumire_audio_key_index;
extern void sumire_ui_first_thread(task_t task, const char *name, int pid);
static thread_call_t sumire_volume_call;
static uint64_t sumire_volume_start;
static unsigned sumire_volume_step;
static unsigned sumire_volume_services;
void sumire_volume_finish(uint64_t start);
uint64_t sumire_volume_trigger(void);
void sumire_ui_stall_request(void);

static int
sumire_stack_sample(proc_t process, __unused void *context)
{
	char name[32];
	int pid = proc_pid(process);
	proc_name(pid, name, sizeof(name));
    if (context == &sumire_stall_sequence && sumire_short_samples) {
        if (!strcmp(name, "mediaserverd")) sumire_ui_services |= 1;
        if (!strcmp(name, "mediaremoted")) sumire_ui_services |= 2;
        if (!strcmp(name, "audiomxd")) sumire_ui_services |= 4;
        if (!strcmp(name, "searchd")) sumire_ui_services |= 8;
        if (!strcmp(name, "kbd")) sumire_ui_services |= 16;
        if (!strcmp(name, "assetsd")) sumire_ui_services |= 32;
        if (!strcmp(name, "photolibraryd")) sumire_ui_services |= 64;
        if (!strcmp(name, "Preferences")) sumire_ui_services |= 128;
        if (!strcmp(name, "MobileSlideShow")) sumire_ui_services |= 256;
        if (!strcmp(name, "tccd")) sumire_ui_services |= 512;
        if (!strcmp(name, "contactsd")) sumire_ui_services |= 1024;
        if (!strcmp(name, "dataaccessd")) sumire_ui_services |= 2048;
        if (!strcmp(name, "accountsd")) sumire_ui_services |= 4096;
        if (!strcmp(name, "Contacts")) sumire_ui_services |= 8192;
        if (!strcmp(name, "Reminders")) sumire_ui_services |= 16384;
        if (!strcmp(name, "medialibraryd")) sumire_ui_services |= 32768;
        if (!strcmp(name, "SpringBoard") || !strcmp(name, "backboardd") ||
            !strcmp(name, "searchd") || !strcmp(name, "kbd") || !strcmp(name, "Preferences") ||
            !strcmp(name, "MobileSlideShow") ||
            (sumire_audio_lab_enabled() && (!strcmp(name, "Contacts") ||
             !strcmp(name, "Reminders") || !strcmp(name, "AppleTV"))) ||
            (!strcmp(name, "mediaserverd") &&
             __atomic_load_n(&sumire_audio_key_at, __ATOMIC_ACQUIRE) != 0)) {
            task_t target = proc_task(process);
            if (target != TASK_NULL)
                sumire_ui_first_thread(target, name, pid);
        }
        return PROC_RETURNED;
    }
    if (context == &sumire_stall_sequence && strcmp(name, "backboardd") && strcmp(name, "SpringBoard")) return PROC_RETURNED;
	if (context && strcmp(name, "SpringBoard") && strcmp(name, "backboardd") &&
        strcmp(name, "Preferences") &&
        (context != &sumire_volume_step || (strcmp(name, "mediaserverd") &&
        strcmp(name, "mediaremoted") && strcmp(name, "audiomxd")))) return PROC_RETURNED;
    if (context == &sumire_volume_step) {
        if (!strcmp(name, "mediaserverd")) sumire_volume_services |= 1;
        if (!strcmp(name, "mediaremoted")) sumire_volume_services |= 2;
        if (!strcmp(name, "audiomxd")) sumire_volume_services |= 4;
    }
    if (context || !strcmp(name, "SpringBoard") || !strcmp(name, "backboardd") ||
	    !strcmp(name, "profiled") || !strcmp(name, "securityd") ||
	    !strcmp(name, "logd") || !strcmp(name, "accountsd") ||
	    !strcmp(name, "lsd")) {
		task_t task = proc_task(process);
		if (task != TASK_NULL)
			sumire_stack_task(task, name, pid);
	}
	return PROC_RETURNED;
}

static void
sumire_ui_stall_sample(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
    unsigned id = ++sumire_stall_sequence;
    uint64_t start = mach_absolute_time();
    printf("Sumire UI stacks begin %u tick=%llu\n", id, start);
    sumire_ui_services = 0;
    proc_iterate(PROC_ALLPROCLIST, sumire_stack_sample, &sumire_stall_sequence, NULL, NULL);
    if (sumire_short_samples)
        printf("Sumire services id=%u mediaserverd=%u mediaremoted=%u audiomxd=%u searchd=%u kbd=%u\n",
            id, !!(sumire_ui_services & 1), !!(sumire_ui_services & 2), !!(sumire_ui_services & 4),
            !!(sumire_ui_services & 8), !!(sumire_ui_services & 16));
    if (sumire_short_samples && (sumire_ui_services & 128))
        printf("Sumire albums id=%u assetsd=%u photolibraryd=%u\n",
            id, !!(sumire_ui_services & 32), !!(sumire_ui_services & 64));
    if (sumire_short_samples && sumire_audio_lab_enabled())
        printf("Sumire photostate id=%u photos=%u settings=%u assetsd=%u tccd=%u\n",id,
            !!(sumire_ui_services & 256), !!(sumire_ui_services & 128),
            !!(sumire_ui_services & 32), !!(sumire_ui_services & 512));
    if (sumire_short_samples && sumire_audio_lab_enabled())
        printf("Sumire apps id=%u contacts=%u reminders=%u contactsd=%u dataaccessd=%u accountsd=%u medialibraryd=%u\n",id,
            !!(sumire_ui_services & 8192), !!(sumire_ui_services & 16384),
            !!(sumire_ui_services & 1024), !!(sumire_ui_services & 2048),
            !!(sumire_ui_services & 4096), !!(sumire_ui_services & 32768));
    if (s70_full && (id==1 || !(id%16)))
        printf("Sumire v70 cache hit=%u miss=%u\n",
            __atomic_load_n(&s70_hits,__ATOMIC_RELAXED),__atomic_load_n(&s70_misses,__ATOMIC_RELAXED));
    printf("Sumire UI stacks end %u tick=%llu\n", id, mach_absolute_time());
}

void
sumire_ui_stall_request(void)
{
    thread_call_t call = __atomic_load_n(&sumire_stall_call, __ATOMIC_ACQUIRE);
    if (call) thread_call_enter(call);
}

// Run independently of display vsync; a stalled framebuffer must not stop sampling.
static void
sumire_volume_sample(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
    static const unsigned seconds[] = {0, 2, 8, 20, 40, 65};
    static uint64_t previous;
    uint64_t start = __atomic_load_n(&sumire_volume_start, __ATOMIC_ACQUIRE);
    if (start != previous) {
        previous = start;
        sumire_volume_step = 0;
    }
    uint64_t now = mach_absolute_time();
    uint64_t age = start && now >= start ? (now - start) / 19200000 : 0;
    if (start && age >= 90) {
        sumire_volume_finish(start);
    } else if (start && sumire_volume_step < sizeof(seconds) / sizeof(seconds[0]) &&
               age >= seconds[sumire_volume_step]) {
        sumire_volume_services = 0;
        printf("Sumire volume sample start=%llu age_s=%llu\n", start, age);
        proc_iterate(PROC_ALLPROCLIST, sumire_stack_sample, &sumire_volume_step, NULL, NULL);
        printf("Sumire volume services start=%llu mediaserverd=%u mediaremoted=%u audiomxd=%u\n",
            start, sumire_volume_services & 1, (sumire_volume_services >> 1) & 1,
            (sumire_volume_services >> 2) & 1);
        ++sumire_volume_step;
    }
    thread_call_enter_delayed(sumire_volume_call, mach_absolute_time() + 19200000);
}

void
sumire_volume_finish(uint64_t start)
{
    __atomic_compare_exchange_n(&sumire_volume_start, &start, 0, false,
        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

/* Bounded first-thread samples on the existing UI sampler. The button
 * producer only queues work. One set at a time, at most four per boot. */
static void
sumire_audio_key_sample(__unused thread_call_param_t a, __unused thread_call_param_t b)
{
    static const unsigned delays[] = { 16, 56, 180, 430 };
    uint64_t anchor = __atomic_load_n(&sumire_audio_key_at, __ATOMIC_ACQUIRE);
    if (!anchor) return;
    uint64_t now = mach_absolute_time();
    if (sumire_audio_key_index < 4 && now >= anchor && now - anchor < 600 * 19200ULL) {
        printf("Sumire keyprobe tick=%llu base=%llu step=%u\n", now, anchor, sumire_audio_key_index);
        sumire_ui_stall_request();
        ++sumire_audio_key_index;
        uint64_t due = anchor + (sumire_audio_key_index < 4 ? delays[sumire_audio_key_index] : 1200u) * 19200ULL;
        thread_call_enter_delayed(sumire_audio_key_call, due > now ? due : now + 19200ULL);
        return;
    }
    sumire_audio_key_index = 0;
    __atomic_store_n(&sumire_audio_key_at, 0ULL, __ATOMIC_RELEASE);
}

uint64_t
sumire_volume_trigger(void)
{
    thread_call_t probe = __atomic_load_n(&sumire_audio_key_call, __ATOMIC_ACQUIRE);
    if (probe && __atomic_load_n(&sumire_audio_keys, __ATOMIC_RELAXED) < 4) {
        uint64_t zero = 0, now = mach_absolute_time();
        if (__atomic_compare_exchange_n(&sumire_audio_key_at, &zero, now, false,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            __atomic_fetch_add(&sumire_audio_keys, 1u, __ATOMIC_RELAXED);
            thread_call_enter_delayed(probe, now + 16 * 19200ULL);
        }
    }
    if (!__atomic_load_n(&sumire_volume_call, __ATOMIC_ACQUIRE)) return 0;
    uint64_t start = mach_absolute_time();
    __atomic_store_n(&sumire_volume_start, start, __ATOMIC_RELEASE);
    return start;
}

static void __attribute__((noreturn))
sumire_stack_thread(__unused void *context, __unused wait_result_t result)
{
	static int channel;
	for (unsigned i = 0;; i++) {
		const int interval = i == 0 ? 80 : i < 4 ? 55 : 90;
		(void)tsleep(&channel, PZERO, "sumire-stack", interval * hz);
		printf("Sumire stack sample %u\n", i + 1);
		proc_iterate(PROC_ALLPROCLIST, sumire_stack_sample, NULL, NULL, NULL);
	}
}

void
sumire_stack_start(void)
{
	int enabled = 0;
	thread_t thread;
	PE_parse_boot_argn("sumire_ipc", &sumire_service_trace, sizeof(sumire_service_trace));
	PE_parse_boot_argn("sumire_stack", &enabled, sizeof(enabled));
    if (enabled == 3) {
        thread_call_t call = thread_call_allocate_with_options(sumire_volume_sample,
            NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
        __atomic_store_n(&sumire_volume_call, call, __ATOMIC_RELEASE);
        if (call) thread_call_enter(call);
        printf("Sumire volume sampler ready=%d\n", call != NULL);
    }
    if (enabled == 2 || enabled == 4) {
        sumire_short_samples = (enabled == 4);
        thread_call_t call = thread_call_allocate_with_options(sumire_ui_stall_sample,
            NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
        __atomic_store_n(&sumire_stall_call, call, __ATOMIC_RELEASE);
        if (call && enabled == 4 && sumire_audio_lab_enabled()) {
            thread_call_t probe = thread_call_allocate_with_options(sumire_audio_key_sample,
                NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
            __atomic_store_n(&sumire_audio_key_call, probe, __ATOMIC_RELEASE);
            printf("Sumire keyprobe ready=%u\n", probe != NULL);
        }
        printf("Sumire UI stack sampler ready=%d\n", call != NULL);
    }
    if (enabled == 1 &&
	    kernel_thread_start(sumire_stack_thread, NULL, &thread) == KERN_SUCCESS)
		thread_deallocate(thread);
}
#endif
