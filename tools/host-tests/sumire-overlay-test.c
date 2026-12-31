#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <assert.h>
#include <stdbool.h>
#include <stdlib.h>
#define ARM64_BOARD_SUMIRE 1
#define EMMC_SECTOR_SIZE 512
#define MIN(a,b) ((a)<(b)?(a):(b))
#define kSuccess 1
typedef void *DTEntry;
static int op2_emmc_writable, labmode=4, damaged;
static uint8_t disk[144384], plug[143760], stock[143760], op2_sector_buf[512];
static struct {uint64_t first_block,nblocks;} op2_emmc={1933312,48365568};
static void PE_parse_boot_argn(const char *arg,int *mode,unsigned size){
    assert(!strcmp(arg,"sumire_stack") && size==sizeof(int));*mode=labmode;
}
static int DTLookupEntry(void *p,const char *s,DTEntry *n){
    assert(p==NULL && !strcmp(s,"/chosen"));*n=disk;return 1;
}
static int DTGetProperty(DTEntry node,const char *s,void **value,unsigned *size){
    assert(node==disk);
    *value=!strcmp(s,"sumire-metal-v27") ? stock: plug; *size=sizeof(plug);
    return 1;
}
static int sdhc_read_single_block(uint32_t lba,uint8_t *v){
    int64_t n=(lba-op2_emmc.first_block)*512-6125182976ULL;
    assert(n>=0 && n+512<=(int64_t)sizeof(disk));
    memcpy(v,disk+n,512);
    if(damaged && n==280*512)v[0]^=1;
    return 0;
}
#include "slot-host.c"
int main(int argc, char **argv){
    assert(argc==1 || argc==3);
    if(argc==3) {
        FILE *f=fopen(argv[1],"rb");
        assert(f && fread(stock,1,sizeof(stock),f)==sizeof(stock) && fgetc(f)==EOF);fclose(f);
        f=fopen(argv[2],"rb");
        assert(f && fread(plug,1,sizeof(plug),f)==sizeof(plug) && fgetc(f)==EOF);fclose(f);
    } else {
        for(unsigned j=0; j<sizeof(plug); ++j) {
            stock[j]=(uint8_t)(j*19+37);
            plug[j]=j<16 ? stock[j] : (uint8_t)(j*23+53);
        }
    }
    assert(!memcmp(stock,plug,16) && memcmp(stock,plug,sizeof(plug)));
    memcpy(disk,stock,sizeof(stock));
    sumire_metal_check("var");assert(!sumire_metal_active);
    op2_emmc_writable=1;sumire_metal_check("userdata");assert(!sumire_metal_active);op2_emmc_writable=0;
    labmode=2;sumire_metal_check("userdata");assert(!sumire_metal_active);labmode=4;
    damaged=1;sumire_metal_check("userdata");assert(!sumire_metal_active);damaged=0;
    sumire_metal_check("userdata");assert(sumire_metal_active);
    static uint8_t buf[262144];
    for (int i=-65536;i<160000;i+=512) {
        unsigned sizes[]={1,31,511,512,513,4096,16384,32768,65536,131072,262144};
        for(unsigned k=0;k<sizeof(sizes)/sizeof(*sizes);k++){
            uint32_t n=sizes[k];memset(buf,0x5a,n);
            sumire_metal_read(SUMIRE_METAL_OFF+i,n,buf);
            for(unsigned j=0;j<n;j++){
                int x=i+(int)j;
                assert(buf[j]==(x>=0 && x<(int)sizeof(plug)?plug[x]:0x5a));
            }
        }
    }
    assert(!memcmp(disk,stock,sizeof(stock)));
    printf("PASS: %s plugin, mismatched base, permissions and 4851 range intersections\n",
           argc==3 ? "actual" : "synthetic");
}
