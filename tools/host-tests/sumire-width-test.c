/* Test the actual Xperia boot probe with a simulated eMMC data path. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#define ARM64_BOARD_SUMIRE 1
#define SDHCI_HOST_CONTROL 0x28
#define SDHCI_TRANSFER_MODE 0x0c
#define SDHCI_CTRL_4BITBUS 2
#define SDHCI_CTRL_8BITBUS 32
#define SDHCI_CMD_INDEX_CHECK 16
#define SDHCI_CMD_CRC_CHECK 8
#define SDHCI_CMD_RESP_SHORT 2
#define SDHCI_CMD_RESP_SHORT_BUSY 3
#define EMMC_SECTOR_SIZE 512
struct { uint64_t first_block, nblocks; } op2_emmc;
static int op2_emmc_writable, sumire_emmc_probe_clock = 1;
static unsigned host, card, switches, reads, response, fail, width;
static uint64_t tick;
static void PE_parse_boot_argn(const char *s, int *p, int n){assert(!strcmp(s, "sumire_bus") && n==sizeof(int));*p=width;}
static uint64_t ml_get_timebase(void){return tick+=19200;}
static int op2_emmc_dat0_wait(void){return 0;}
static void delay(unsigned n){(void)n;}
static void sdhc_wr16(int reg, int v){assert(reg==SDHCI_TRANSFER_MODE && !v);}
static void sdhc_wr8(int reg,uint8_t v){assert(reg==0x28); if(fail!=6 || !v)host=v;}
static uint8_t sdhc_rd8(int reg){assert(reg==0x28);return host;}
static int sdhc_send_cmd(int cmd,uint32_t arg,int flags,uint32_t *status){
    assert(cmd==6 || cmd==13);
    *status=0x900;
    if(cmd==6){
        assert((arg==0x03b70200 || arg==0x03b70000) && flags==27);
        ++switches; card=arg==0x03b70200 ? 8 : 1;
        if(card==8 && fail==1) return -1;
        if(card==8 && fail==2) *status |= 0x80;
        if(card==1 && fail==5) return -1;
    }else{
        assert(arg==0x10000 && flags==26); ++response;
        if(card==8 && fail==7)*status=0xe00;
        if(card==8 && fail==8)*status |= 0x80;
    }
    return 0;
}
static int sdhc_read_multi_block(uint32_t lba,uint8_t *out,uint32_t n){
    assert(lba>=op2_emmc.first_block && lba+n<=op2_emmc.first_block+op2_emmc.nblocks);
    assert((host&32 ? 8u:1u)==card);
    ++reads;
    for(unsigned i=0;i<n*512;i++)out[i]=(uint8_t)(lba + i/512 + i%512);
    if(lba==op2_emmc.first_block && fail!=11){out[1024]='H'; out[1025]='X';}
    if(lba==op2_emmc.first_block+2 && fail!=11){out[0]='H';out[1]='X';}
    if(card==8 && (fail==3 || fail==5))out[0]^=1;
    if(card==8 && fail==4 && n==1)return -1;
    if(card==8 && fail==9 && reads>16)return -1;
    if(card==1 && fail==10)return -1;
    return 0;
}
static int sdhc_read_single_block(uint32_t lba,uint8_t *out){return sdhc_read_multi_block(lba,out,1);}
#include "width-host.c"
int main(void){
    for(int i=0;i<16;i++) {
        fail=i;switches=reads=response=host=0;card=1;width=i==12 ? 1:8;
        op2_emmc_writable=i==13;
        op2_emmc.first_block=1933312;op2_emmc.nblocks=i==14?16:48365568;
        int rc=sumire_probe_width(i==15?"other":"userdata");
        if(i==0)assert(rc==0 && card==8 && host==32 && switches==1 && reads==24);
        else if(i==5)assert(rc==EIO);
        else if(i>=10)assert(!rc && !switches && card==1);
        else assert(rc==0 && card==1 && host==0 && switches==2);
    }
    puts("PASS: 16 cases (normal, mismatches, timeouts, fallback and opt-out)");
}
