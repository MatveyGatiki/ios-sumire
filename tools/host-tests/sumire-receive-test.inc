/* Подмена часов и чтения USB. Проверяется реализация из op2_usb.c.
 * Тест не открывает порты и не обращается к подключённым устройствам. */
static unsigned rx_kind,rx_tick,rx_length,rx_offset,rx_piece;
static uint8_t *rx_stream;
static uint64_t rx_clock;
static void IOSleep(unsigned ms);
#include "receive-host.inc"
uint64_t ml_get_timebase(void) { return rx_clock; }
static void IOSleep(unsigned ms)
{
    assert(ms==5 && ++rx_tick<30000);
    rx_clock+=ms*19200ULL;
    if (rx_kind==1 || (rx_kind==2 && rx_offset)) return;
    if (rx_kind==3) { s70_drop(); return; }
    if (rx_kind==4) { s70_receive(NULL,0,0); return; }
    if (rx_kind==5) { s70_receive(rx_stream,S70_TRANSFER+1,0); return; }
    if (rx_kind==6) { s70_receive(rx_stream,0,1); return; }
    if (rx_kind==7 && rx_tick==1) { s70_receive(rx_stream,8192,0); return; }
    if (rx_kind==8) { rx_clock+=800000000ULL; return; }
    if (rx_kind==9) {
        s70_receive(rx_stream,1,2);
        s70_receive(rx_stream,0,0);
        return;
    }
    if (rx_kind==10) rx_clock+=19200ULL*4000;
    if (rx_length>32768 && rx_kind==0) {
        for (unsigned i=0;i<4 && rx_offset<rx_length;i++) {
            assert(rx_length-rx_offset>=S70_TRANSFER);
            s70_receive(rx_stream+rx_offset,0,0);
            rx_offset+=S70_TRANSFER;
        }
        return;
    }
    unsigned n=rx_piece;
    if (n>rx_length-rx_offset) n=rx_length-rx_offset;
    assert(n>0 && n<=S70_TRANSFER);
    s70_receive(rx_stream+rx_offset,S70_TRANSFER-n,n<S70_TRANSFER ? 2u : 0u);
    rx_offset+=n;
}

static void rx_begin(uint8_t *src,unsigned bytes,unsigned kind,unsigned piece)
{
    s70_status=S70_IDLE;
    s70_count=0;
    s70_dedicated=1;
    rx_stream=src; rx_length=bytes; rx_kind=kind;
    rx_tick=0; rx_clock=0; rx_offset=0; rx_piece=piece;
}
static void rx_test(void)
{
    uint8_t src[32768],dst[32770];
    for (unsigned i=0;i<sizeof src;++i) src[i]=(uint8_t)(i*13+i/253);
    rx_begin(src,8192,0,8192);
    s70_dedicated=0;
    assert(sumire_usb_profile(dst,8192,0)==EINVAL && !rx_tick);
    s70_dedicated=1;
    assert(sumire_usb_profile(NULL,8192,0)==EINVAL &&
           sumire_usb_profile(dst,8191,0)==EINVAL &&
           sumire_usb_profile(dst,0,0)==EINVAL &&
           sumire_usb_profile(dst,161u*1024u*1024u,0)==EINVAL);
    s70_receive(src,0,0); s70_drop();
    assert(s70_state()==S70_IDLE && !s70_count && !rx_tick);
    for (unsigned mode=0;mode<=10;mode++) {
        unsigned n=mode==9?8192:32768;
        rx_begin(src,n,mode,mode==10?512:8192);
        memset(dst,0x45,sizeof dst);
        int rc=sumire_usb_profile(dst+1,n,0);
        assert(rc==((mode==0 || mode==7) ? 0 : EIO));
        assert(s70_state()==(rc ? S70_FAILED : S70_DONE));
        assert(!s70_destination && s70_count<=n);
        assert(dst[0]==0x45 && dst[n+1]==0x45 && !memcmp(dst+1,src,s70_count));
        unsigned last=s70_count;
        s70_receive(src,0,0); s70_drop();
        assert(s70_count==last && sumire_usb_profile(dst+1,n,0)==EINVAL);
    }
    const unsigned sizes[]={7,63,511,512,513,1024,4096,8191,8192};
    for (unsigned i=0;i<sizeof sizes/sizeof *sizes;++i) {
        rx_begin(src,sizeof src,0,sizes[i]);
        memset(dst,0,sizeof dst);
        assert(!sumire_usb_profile(dst+1,sizeof src,0));
        assert(!memcmp(dst+1,src,sizeof src) && !dst[0] && !dst[sizeof dst-1]);
    }
    s70_dedicated=0;
    puts("USB: 20 transfers, short packets, reset, status, timeout, late data, canaries OK");
}
