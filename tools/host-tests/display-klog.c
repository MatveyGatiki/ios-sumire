#include "abi.h"

void probe(void)
{
    number fd = sys(5, (word)"/dev/klog", 4, 0);
    if (fd < 0) { report_errno(2, "KLOG_OPEN_ERRNO=", fd); finish(1); }
    char chunk[1024];
    char line[512];
    unsigned len = 0, count = 0;
    for (unsigned i = 0; i < 512; ++i) {
        number n = sys(3, fd, (word)chunk, sizeof(chunk));
        if (n == -4) continue;
        if (n == -35 || n == 0) break;
        if (n < 0) { report_errno(2, "KLOG_READ_ERRNO=", n); break; }
        for (number j = 0; j < n; ++j) {
            char c = chunk[j];
            if (c == '\r' || c == '\n') {
                for (unsigned k = 0; k+7 <= len; ++k) {
                    if (line[k]=='O' && line[k+1]=='P' && line[k+2]=='2' &&
                        line[k+3]==' ' && line[k+4]=='F' && line[k+5]=='B' && line[k+6]==':') {
                        line[len++] = '\n';
                        send_bytes(1, line, len);
                        ++count;
                        break;
                    }
                }
                len = 0;
            } else if (c && len < sizeof(line)-1) {
                line[len++] = c;
            }
        }
    }
    close_fd(fd);
    report_errno(1, "KLOG_DISPLAY_LINES=", -(number)count);
    finish(0);
}
asm(".text\n.globl _start\n_start:\nmov x9, sp\nand x9, x9, #0xfffffffffffffff0\nmov sp, x9\nb _probe\n");
