/*
 * sum-stub2 — доказать, что наш код исполняется, и проверить PS_HOLD.
 *
 * 1. Закрашивает splash-буфер (0x03401000, cont_splash_mem) в красный.
 * 2. Ждёт примерно несколько секунд счётным циклом.
 * 3. Пишет 0 в PS_HOLD (0xfc4ab000): телефон должен выключиться.
 *
 * Экран красный = код работает. Выключился = PS_HOLD верный.
 * Осталась заставка Sony = управление нам не передали.
 */
	.section .text.head, "ax"
	.globl _head
_head:
	b	_start
	.long	0
	.quad	0x80000
	.quad	0
	.quad	0
	.quad	0
	.long	0
	.long	0
	.quad	0
	.ascii	"ARM\x64"
	.long	0

_start:
	/* закрасить 2 МБ splash-буфера красным (0x00FF0000) */
	movz	x3, #0x1000
	movk	x3, #0x0340, lsl #16		/* 0x03401000 */
	mov	w4, #0xff0000
	movz	x5, #0x20, lsl #16		/* 0x200000 = 2 МБ */
	add	x5, x3, x5
1:	str	w4, [x3], #4
	cmp	x3, x5
	b.lo	1b
	dsb	sy

	/* задержка: 20 * 0x400000 итераций */
	mov	x6, #20
2:	movz	x7, #0x40, lsl #16
3:	subs	x7, x7, #1
	b.ne	3b
	subs	x6, x6, #1
	b.ne	2b

	/* PS_HOLD = 0 */
	movz	x2, #0xab00
	movk	x2, #0xfc4a, lsl #16
	str	wzr, [x2]
	dsb	sy
4:	wfi
	b	4b
