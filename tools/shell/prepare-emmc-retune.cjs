const fs = require('node:fs');
const path = require('node:path');
let source = fs.readFileSync(path.join(__dirname, 'op2_emmc.baseline.c'), 'utf8');

function replace(before, after) {
    if (source.split(before).length !== 2) throw new Error('Unexpected source: ' + before);
    source = source.replace(before, () => after);
}

replace('#define CORE_IO_PAD_PWR_SWITCH_EN (1 << 15)', '#define CORE_IO_PAD_PWR_SWITCH_EN (1 << 15)\n#define CORE_IO_PAD_PWR_SWITCH (1 << 16)');
replace('(flags & SDHCI_CMD_RESP_SHORT_BUSY))', '((flags & 3u) == SDHCI_CMD_RESP_SHORT_BUSY))');
replace('	sdhc_wr32(SDHCI_ARGUMENT, arg);', `
#if defined(ARM64_BOARD_SUMIRE)
	uint32_t before[4];
	if (opcode == 2) {
		for (unsigned i = 0; i < 4; i++)
			before[i] = sdhc_rd32(SDHCI_RESPONSE + 4 * i);
	}
#endif
	sdhc_wr32(SDHCI_ARGUMENT, arg);`.trimStart());
replace('		printf("Sumire eMMC: CMD2 RESP0..3=', `		printf("Sumire eMMC: CMD2 before=%08x %08x %08x %08x cmd=%04x\\n",
		    before[0], before[1], before[2], before[3], cmd_val);
		printf("Sumire eMMC: CMD2 RESP0..3=`);

const first = source.indexOf('	/* CMD0: Pre-Idle and Idle reset */');
const last = source.indexOf('	/* CMD3: SET_RELATIVE_ADDR */', first);
if (first < 0 || last <= first) throw new Error('Cannot find identification sequence');
const original = source.slice(first, last);
const diagnostic = `#if defined(ARM64_BOARD_SUMIRE)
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
			printf("Sumire eMMC: attempt=%u vendor=%x power=%x pwrctl=%x/%x HC=%x\\n",
			    attempt, sdhc_rd32(CORE_VENDOR_SPEC), sdhc_rd8(SDHCI_POWER_CONTROL),
			    sdhc_core_rd32(CORE_PWRCTL_STATUS), sdhc_core_rd32(CORE_PWRCTL_CTL),
			    sdhc_core_rd32(CORE_HC_MODE));
			if (attempt < 2) {
				ret = sdhc_send_cmd(0, 0xf0f0f0f0, SDHCI_CMD_RESP_NONE, NULL);
				printf("Sumire eMMC: CMD0 pre-idle rc=%d\\n", ret);
				delay(5000);
			}
			ret = sdhc_send_cmd(0, 0, SDHCI_CMD_RESP_NONE, NULL);
			printf("Sumire eMMC: CMD0 idle rc=%d\\n", ret);
			if (ret != 0)
				continue;
			delay(10000);

			uint32_t ocr = 0;
			ret = sdhc_send_cmd(1, 0, SDHCI_CMD_RESP_SHORT, &ocr);
			printf("Sumire eMMC: CMD1 probe rc=%d OCR=%08x\\n", ret, ocr);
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
			printf("Sumire eMMC: CMD1 arg=%08x OCR=%08x rc=%d poll=%u\\n",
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
				printf("Sumire eMMC: CID=%08x%08x%08x%08x\\n",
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
`;
source = source.slice(0, first) + diagnostic + original.trimEnd().split('\n')
    .map(line => line ? '\t' + line : '').join('\n') + '\n\t}\n\n' + source.slice(last);
replace('	if (ret == 0 && (((status >> 9)', `#if defined(ARM64_BOARD_SUMIRE)
	printf("Sumire eMMC: handoff CMD13 rc=%d R1=%08x\\n", ret, status);
#endif
	if (ret == 0 && (((status >> 9)`);
replace('	/* CMD6: SWITCH to 8-bit bus */', `#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		if (op2_emmc_dat0_wait() != 0)
			return ETIMEDOUT;
		ret = sdhc_send_cmd(13, 0x00010000,
		    SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK | SDHCI_CMD_RESP_SHORT, &status);
		printf("Sumire eMMC: selected CMD13 rc=%d R1=%08x\\n", ret, status);
		return ret == 0 && (status & 0xfdffe008u) == 0 &&
		    (status & 0x1f00u) == 0x900u ? 0 : EIO;
	}
#endif
	/* CMD6: SWITCH to 8-bit bus */`);
const startRead = source.indexOf('static int sdhc_read_single_block(');
const endRead = source.indexOf('/*\n * Multi-block PIO read', startRead);
const read = source.slice(startRead, endRead);
const change = read.lastIndexOf('if (is & SDHCI_INT_ERROR) {');
if (startRead < 0 || endRead <= startRead || change < 0) throw new Error('Cannot find PIO completion check');
source = source.slice(0, startRead + change) +
    source.slice(startRead + change).replace('if (is & SDHCI_INT_ERROR) {',
        'if ((is & SDHCI_INT_ERROR) || !(is & SDHCI_INT_DATA_END)) {');
replace('	int rw = 1;', '#if defined(ARM64_BOARD_SUMIRE)\n\tint rw = 0;\n#else\n\tint rw = 1;\n#endif');
fs.writeFileSync(path.join(__dirname, 'op2_emmc.retune.c'), source);
