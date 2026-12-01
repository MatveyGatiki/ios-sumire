/*
 * sum-stub — минимальный стенд: доказать, что загрузчик Sony передаёт
 * управление нашему коду в образе fastboot boot.
 *
 * Ничего не разбирает: ждёт ~3 секунды по CNTVCT и пишет 0 в PS_HOLD
 * (0xfc4ab000), после чего телефон должен выключиться.
 *
 * Собирается aarch64-none-elf-gcc, линкуется по shim.ld (адрес 0x80000),
 * упаковывается как ANDROID!-образ с gzip + настоящим DTB — ровно та
 * комбинация, которую LK принимает ("Booting OKAY").
 */
	.section .text.head, "ax"
	.globl _head
_head:
	b	_start
	.long	0
	.quad	0x80000			/* text_offset */
	.quad	0
	.quad	0
	.quad	0
	.long	0
	.long	0
	.quad	0
	.ascii	"ARM\x64"
	.long	0

_start:
	/* ждём примерно 3 секунды: CNTVCT тикает на 19.2 МГц */
	mrs	x0, cntvct_el0
	movz	x1, #0x7A12, lsl #16	/* 0x07A12000 = 128 000 000 тиков ~ 6.7 c */
	movk	x1, #0x0000
	add	x1, x0, x1
1:	mrs	x0, cntvct_el0
	cmp	x0, x1
	b.lo	1b

	/* PS_HOLD = 0 -> PMIC выключает питание */
	movz	x2, #0xab00
	movk	x2, #0xfc4a, lsl #16	/* 0xfc4ab000 */
	str	wzr, [x2]
	dsb	sy
2:	wfi
	b	2b
