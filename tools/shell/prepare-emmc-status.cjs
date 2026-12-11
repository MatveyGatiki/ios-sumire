const fs = require('node:fs');
const path = require('node:path');
let source = fs.readFileSync(path.join(__dirname, 'op2_emmc.select.c'), 'utf8');
function replace(before, after) {
    if (source.split(before).length !== 2) throw new Error('Unexpected source: ' + before);
    source = source.replace(before, () => after);
}
replace('static int sdhc_send_cmd(uint16_t opcode, uint32_t arg, uint16_t flags, uint32_t *resp0)\n{', `static int sdhc_send_cmd(uint16_t opcode, uint32_t arg, uint16_t flags, uint32_t *resp0)
{
#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock)
		delay(100); /* 40 SDCLK cycles at 400 kHz between requests. */
#endif`);
replace('	sdhc_wr32(SDHCI_ARGUMENT, arg);', `#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		(void)sdhc_rd32(SDHCI_INT_STATUS);
		sdhc_wr32(SDHCI_INT_ENABLE, 0x01ff003fu);
	}
#endif
	sdhc_wr32(SDHCI_ARGUMENT, arg);`);
replace('	sdhc_wr16(SDHCI_COMMAND, cmd_val);', `#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock)
		(void)sdhc_rd32(SDHCI_ARGUMENT);
#endif
	sdhc_wr16(SDHCI_COMMAND, cmd_val);`);
replace('		printf("Sumire eMMC: CMD%u flags=%02x int=%08x RSP0=%08x present=%08x\\n",\n\t\t    opcode, flags, is, sdhc_rd32(SDHCI_RESPONSE), sdhc_rd32(SDHCI_PRESENT_STATE));', `		printf("Sumire eMMC: CMD%u flags=%02x int=%08x RSP0=%08x present=%08x mask=%08x\\n",
		    opcode, flags, is, sdhc_rd32(SDHCI_RESPONSE), sdhc_rd32(SDHCI_PRESENT_STATE),
		    sdhc_rd32(SDHCI_INT_ENABLE));`);
replace('		ret = sdhc_send_cmd(9, rca, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, NULL);\n\t\tif (ret != 0)\n\t\t\treturn ret;\n\t\tret = sdhc_send_cmd(13, rca, r1, &status);', `		/* This probe already established sector addressing from OCR.
		 * Report CSD failure and require valid card status before CMD7. */
		const int csd = sdhc_send_cmd(9, rca, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, NULL);
		printf("Sumire eMMC: CMD9 rc=%d\\n", csd);
		ret = sdhc_send_cmd(13, rca, r1, &status);
		if (ret != 0)
			ret = sdhc_send_cmd(13, rca, r1, &status);`);
fs.writeFileSync(path.join(__dirname, 'op2_emmc.status.c'), source);
