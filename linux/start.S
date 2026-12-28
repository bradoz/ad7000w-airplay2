@ First code of our image. The stock preloader copies the image to 0x60008000, checks it, and enters here with the
@ caches and MMU off. The watchdog starts before anything else, so any later hang ends in the bootloader's updater.
	.section .start, "ax"
	.globl _start
_start:
	b	1f
	.word	0x4C50484C			@ "LHPL"
	.globl	header
header:	.space	24				@ kernel offset, stored length, real length, Adler-32; initramfs offset, length
1:	msr	cpsr_c, #0xd3
	ldr	r0, =0xB1005000			@ "start the updater", read by the first bootloader after the reset
	ldr	r1, =0xDEADBEEF
	mov	r2, #0
	mvn	r3, r1
	stmia	r0, {r1, r2, r3}
	ldr	r4, =0xFFFF0200			@ timer 0: 3.3 s, clock / 16, resets the chip
	ldr	r5, =0x80000001
	str	r5, [r4, #4]
	str	r2, [r4, #0x10]
	mov	r6, #0x100
	str	r6, [r4]
	ldr	r6, =16500000
	str	r6, [r4, #0x20]
	str	r5, [r4]
	mov	r0, #0
	mcr	p15, 0, r0, c7, c5, 0		@ instruction cache on
	mrc	p15, 0, r0, c1, c0, 0
	orr	r0, r0, #0x1000
	mcr	p15, 0, r0, c1, c0, 0
	ldr	r0, =0x60008000			@ move the boot code out of the kernel's way
	ldr	r1, =_start
	ldr	r2, =__end
2:	ldr	r3, [r0], #4
	str	r3, [r1], #4
	cmp	r1, r2
	blo	2b
	ldr	sp, =0x60F80000
	ldr	pc, =boot
	.ltorg
