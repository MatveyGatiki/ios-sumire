const fs = require('node:fs');
const path = require('node:path');
let source = fs.readFileSync(path.join(__dirname, 'op2_emmc.retune.c'), 'utf8');

function replace(before, after) {
    if (source.split(before).length !== 2) throw new Error('Unexpected source: ' + before);
    source = source.replace(before, () => after);
}

replace('	if (is & SDHCI_INT_ERROR) {\n\t\tsdhc_wr32(SDHCI_INT_STATUS, is);\n\t\tsdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD);', `#if defined(ARM64_BOARD_SUMIRE)
	if (opcode == 3 || opcode == 7 || opcode == 9 || opcode == 13)
		printf("Sumire eMMC: CMD%u flags=%02x int=%08x RSP0=%08x present=%08x\\n",
		    opcode, flags, is, sdhc_rd32(SDHCI_RESPONSE), sdhc_rd32(SDHCI_PRESENT_STATE));
#endif
	if (is & SDHCI_INT_ERROR) {
		sdhc_wr32(SDHCI_INT_STATUS, is);
		sdhc_wr8(SDHCI_SOFTWARE_RESET, SDHCI_RESET_CMD);`);
replace('	/* CMD7: SELECT_CARD */', `#if defined(ARM64_BOARD_SUMIRE)
	if (sumire_emmc_probe_clock) {
		const uint16_t r1 = SDHCI_CMD_INDEX_CHECK | SDHCI_CMD_CRC_CHECK |
		    SDHCI_CMD_RESP_SHORT;
		const uint32_t rca = 0x00010000;
		if (status & 0xfdffe008u)
			return EIO;
		ret = sdhc_send_cmd(9, rca, SDHCI_CMD_RESP_LONG | SDHCI_CMD_CRC_CHECK, NULL);
		if (ret != 0)
			return ret;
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
	/* CMD7: SELECT_CARD */`);
const start = source.indexOf('#if defined(ARM64_BOARD_SUMIRE)\n\tif (sumire_emmc_probe_clock) {\n\t\tif (op2_emmc_dat0_wait()');
const end = source.indexOf('\t/* CMD6: SWITCH to 8-bit bus */', start);
if (start < 0 || end < 0) throw new Error('Cannot find old CMD7 probe');
source = source.slice(0, start) + source.slice(end);
fs.writeFileSync(path.join(__dirname, 'op2_emmc.select.c'), source);
