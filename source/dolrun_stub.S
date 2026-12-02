/*
 * Runs from 0x80001800 after the system is shut down: copies every block from ARAM to main
 * memory with the ARAM DMA, then jumps to the program. Only relative branches: it is moved.
 * Table at 0x80002800: entry, number of blocks, then per block: RAM address, ARAM address, length.
 */
	.text
	.globl	dolrun_stub_start, dolrun_stub_end
	.balign	32
dolrun_stub_start:
	mfmsr	0
	rlwinm	0, 0, 0, 17, 15		/* interrupts off */
	mtmsr	0
	isync
	lis	31, 0x8000
	ori	31, 31, 0x2800		/* the table */
	lis	30, 0xCC00
	ori	30, 30, 0x5000		/* DSP interface registers */
	lwz	29, 4(31)
	addi	28, 31, 8
1:	cmpwi	29, 0
	beq	5f
	lwz	3, 0(28)		/* RAM address */
	lwz	4, 4(28)		/* ARAM address */
	lwz	5, 8(28)		/* length, a multiple of 32 */
	mr	6, 3
	add	7, 3, 5
2:	dcbi	0, 6			/* drop stale cache lines over the target */
	addi	6, 6, 32
	cmplw	6, 7
	blt	2b
	sync
	clrlwi	6, 3, 6			/* physical address */
	lhz	8, 0x20(30)
	rlwinm	8, 8, 0, 16, 21
	srwi	7, 6, 16
	or	8, 8, 7
	sth	8, 0x20(30)
	lhz	8, 0x22(30)
	andi.	8, 8, 0x1F
	rlwinm	7, 6, 0, 16, 26
	or	8, 8, 7
	sth	8, 0x22(30)
	lhz	8, 0x24(30)
	rlwinm	8, 8, 0, 16, 21
	srwi	7, 4, 16
	or	8, 8, 7
	sth	8, 0x24(30)
	lhz	8, 0x26(30)
	andi.	8, 8, 0x1F
	rlwinm	7, 4, 0, 16, 26
	or	8, 8, 7
	sth	8, 0x26(30)
	lhz	8, 0x28(30)
	rlwinm	8, 8, 0, 17, 21		/* keep the other bits, clear direction and length */
	ori	8, 8, 0x8000		/* ARAM to main memory */
	srwi	7, 5, 16
	or	8, 8, 7
	sth	8, 0x28(30)
	lhz	8, 0x2A(30)
	andi.	8, 8, 0x1F
	rlwinm	7, 5, 0, 16, 26
	or	8, 8, 7
	sth	8, 0x2A(30)		/* writing the length starts the copy */
3:	lhz	8, 0x0A(30)
	andi.	8, 8, 0x200
	bne	3b
	mr	6, 3
4:	icbi	0, 6
	addi	6, 6, 32
	cmplw	6, 7
	blt	4b
	sync
	isync
	addi	28, 28, 12
	addi	29, 29, -1
	b	1b
5:	lwz	3, 0(31)
	mtctr	3
	li	3, 0
	li	4, 0
	bctr
dolrun_stub_end:
