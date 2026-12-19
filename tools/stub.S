/* Entry stub between openiBoot and the Linux zImage.
 * openiBoot's `go` arrives with MMU and caches off; the kernel wants
 * r0 = 0, r1 = machine type (ignored when r2 holds a DTB), r2 = DTB. */

	.syntax unified
	.arm
	.text
	.global _start
_start:
	mov	r0, #0
	mov	r1, #0
	ldr	r2, =0x0F000000		@ patched device tree
	ldr	r3, =0x04000000		@ zImage, below 128 MiB so PHYS_OFFSET is 0
	bx	r3
	.ltorg
