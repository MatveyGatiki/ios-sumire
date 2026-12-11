typedef unsigned long word;
typedef long number;

struct result { number value; word second; };
static inline struct result call(word n, word a, word b, word c, word d, word e)
{
    register word x0 asm("x0") = a;
    register word x1 asm("x1") = b;
    register word x2 asm("x2") = c;
    register word x3 asm("x3") = d;
    register word x4 asm("x4") = e;
    register word x16 asm("x16") = n;
    register word x5 asm("x5") = 0;
    word error;
    asm volatile("svc #0x80\n\tcset %w[error], cs"
        : "+r"(x0), "+r"(x1), [error] "=r"(error)
        : "r"(x2), "r"(x3), "r"(x4), "r"(x5), "r"(x16) : "cc", "memory");
    return (struct result){error ? -(number)x0 : (number)x0, x1};
}
static number sys(word n, word a, word b, word c)
{
    return call(n, a, b, c, 0, 0).value;
}
static void finish(word status)
{
    sys(1, status, 0, 0);
    for (;;) {}
}
static int send_bytes(number fd, const char *s, word len)
{
    while (len) {
        number n = sys(4, fd, (word)s, len);
        if (n == -4) continue;
        if (n <= 0) return 0;
        s += n;
        len -= n;
    }
    return 1;
}
static void text(number fd, const char *s)
{
    word len = 0;
    while (s[len]) ++len;
    send_bytes(fd, s, len);
}
static int same(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static void close_fd(number fd)
{
    sys(6, fd, 0, 0);
}
static void report_errno(number fd, const char *label, number error)
{
    char digits[24];
    word value = (word)-error;
    int i = sizeof(digits);
    digits[--i] = '\n';
    do {
        digits[--i] = '0' + value % 10;
        value /= 10;
    } while (value);
    text(fd, label);
    send_bytes(fd, digits+i, sizeof(digits)-i);
}

