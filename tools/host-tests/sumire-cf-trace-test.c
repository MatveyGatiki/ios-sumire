/* Подключить разборщик из exception.c. Хостовый прогон не открывает тома. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cf-host.inc"
int main(void)
{
    uint64_t out[32];
    const uint32_t slide=0x185c8000;
    const char ok[]="(0x19948f174 0x198667a00 0x1010fcae8 0x19941b020)";
    assert(s50_parse_cf(ok,sizeof ok,slide,out)==3);
    assert(out[0]==0x19948f174ULL && out[1]==0x198667a00ULL && out[2]==0x19941b020ULL);
    for(unsigned k=0;k<sizeof(ok)-1;k++) assert(!s50_parse_cf(ok,k,slide,out));
    const char *bad[]={"","(0x)","(0x180000001)","(0x100000004)","(0x1aeffc000)",
        "(0x00000000180000000)","(0x180000000 private)","(0x180000000 0x)"};
    for(unsigned i=0;i<sizeof bad/sizeof bad[0];i++)
        assert(!s50_parse_cf(bad[i],(unsigned)strlen(bad[i])+1,0,out));
    const char boundary[]="(0x17FFFFFFC 0x180000000 0x1AEFFBFFC 0x1AEFFC000)";
    assert(s50_parse_cf(boundary,sizeof boundary,0,out)==2);
    assert(out[0]==0x180000000ULL && out[1]==0x1aeffbffcULL);
    char many[704]="(";
    for(int i=0;i<45;i++)strcat(many,"0x180000000 ");
    assert(s50_parse_cf(many,sizeof many,0,out)==32);
    uint32_t seed=548;
    for(unsigned run=0;run<12500;run++){
        char buf[704];
        memcpy(buf,many,sizeof buf);
        seed=seed*1664525u+1013904223u;
        buf[seed%sizeof buf]=(char)(seed>>24);
        unsigned n=s50_parse_cf(buf,(seed>>8)%(sizeof buf+1),0,out);
        assert(n<=32);
        for(unsigned j=0;j<n;j++)assert(out[j]>=0x180000000ULL && out[j]<0x1aeffc000ULL && !(out[j]&3));
    }
    puts("16H81 CF trace bounds, slide, filtering, truncation and 12500 mutations OK");
    return 0;
}
