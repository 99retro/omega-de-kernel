@;--------------------------------------------------------------------
@; Link agent: answers memory reads over the link port while a game runs.
@;
@; Appended to the game ROM and chained in front of the IRQ handler. The
@; GBA is a multiplayer-mode child at 115200 baud; a dongle on the link
@; port is the parent. Multiplayer mode needs only SC, SD, SI and GND,
@; which is all the child end of a 2-player cable carries (no SO).
@;
@; Protocol v2. Words are 16 bit. Each exchange carries one command in and
@; the answer to the previous command out.
@;   command = op << 14 | payload
@;   op 0  READ    answer the 2 bytes at the address (little endian),
@;                 address += 2
@;   op 1  SETL    address bits 0-13  = payload, answer the command itself
@;   op 2  SETH    address bits 14-27 = payload, answer the command itself
@;   op 3  STATUS  payload 0: answer LINK_MAGIC
@;                 payload 1: answer address bits 0-15
@;                 payload 2: answer address bits 16-27
@; There is no ready line: a word sent before the previous one was served
@; replaces it. The parent catches that with the SETx echoes and by
@; checking the address after a run of READs, and repeats the run.
@;
@; The agent keeps no RAM. Its state is the SIO registers themselves:
@; SIOCNT bit 8 (unused, read/write) marks the port as ours, and the read
@; address lives in JOY_RECV, a plain latch outside JOY BUS mode. A game
@; that programs the port for its own use takes it back instantly and the
@; agent only returns once the registers are idle again.
@;
@; Position independent. Entered from the BIOS with r0 = 0x04000000;
@; r1-r3 and r12 are free, r0 and lr must reach the next handler intact.
@;--------------------------------------------------------------------
	.section	.iwram,"ax",%progbits
	.arm
	.align	2

	.global	Link_agent_start
	.global	Link_agent_irq
	.global	Link_agent_return
	.global	Link_agent_next
	.global	Link_agent_end

REG_SIOMULTI0	= 0x20		@; offsets from 0x04000100
REG_SIOCNT	= 0x28
REG_SIOMLT_SEND	= 0x2A
REG_RCNT	= 0x34
REG_JOY_RECV	= 0x50
REG_IE		= 0x00		@; offsets from 0x04000200
REG_IF		= 0x02

SIO_OURS	= 0x6103	@; multiplayer, IRQ, 115200, bit 8 = agent marker
SIO_PINS	= 0xFC		@; SI, SD, ID, error, busy: not ours to compare
IRQ_SERIAL	= 0x80

Link_agent_start:
	mov	r0, #0x4000000
	adr	r1, Link_agent_irq
	str	r1, [r0, #-4]		@; 0x03FFFFFC mirrors 0x03007FFC
	ldr	pc, Link_agent_return

Link_agent_irq:
	add	r2, r0, #0x100
	ldrh	r1, [r2, #REG_RCNT]
	ldrh	r3, [r2, #REG_SIOCNT]
	movs	r1, r1, lsr #4		@; low 4 bits mirror the pins
	bne	check_gpio
	bic	r3, r3, #SIO_PINS
	mov	r12, #SIO_OURS & 0xFF00
	orr	r12, r12, #SIO_OURS & 0xFF
	cmp	r3, r12
	beq	ours
	cmp	r3, #0			@; port never programmed: take it
	beq	hello
	b	chain			@; the game owns the port
check_gpio:
	cmp	r1, #0x800		@; BIOS default: general purpose, all inputs
	bne	chain
hello:
	mov	r1, #0
	strh	r1, [r2, #REG_RCNT]
	mov	r1, #SIO_OURS & 0xFF00
	orr	r1, r1, #SIO_OURS & 0xFF
	strh	r1, [r2, #REG_SIOCNT]
	ldr	r1, link_magic
	b	reply

ours:
	add	r12, r0, #0x200
	ldrh	r1, [r12, #REG_IF]
	tst	r1, #IRQ_SERIAL
	beq	keep_irq		@; some other interrupt: no word for us
	ldrh	r1, [r2, #REG_SIOMULTI0]
	ldr	r3, [r2, #REG_JOY_RECV]
	movs	r12, r1, lsr #14
	beq	read
	cmp	r12, #3
	beq	status
	mov	r1, r1, lsl #18		@; payload in the top 14 bits
	cmp	r12, #1
	moveq	r3, r3, lsr #14		@; SETL
	moveq	r3, r3, lsl #14
	orreq	r3, r3, r1, lsr #18
	movne	r3, r3, lsl #18		@; SETH
	movne	r3, r3, lsr #18
	orrne	r3, r3, r1, lsr #4
	str	r3, [r2, #REG_JOY_RECV]
	ldrh	r1, [r2, #REG_SIOMULTI0]
	b	reply
read:
	ldrb	r1, [r3], #1		@; bytewise: any alignment, and SRAM is 8 bit
	ldrb	r12, [r3], #1
	orr	r1, r1, r12, lsl #8
	str	r3, [r2, #REG_JOY_RECV]
	b	reply
status:
	tst	r1, #2
	movne	r3, r3, lsr #16
	tst	r1, #3
	ldreq	r1, link_magic
	movne	r1, r3

reply:
	strh	r1, [r2, #REG_SIOMLT_SEND]
	add	r2, r0, #0x200
	mov	r1, #IRQ_SERIAL
	strh	r1, [r2, #REG_IF]	@; acknowledge our interrupt
	ldrh	r1, [r2, #REG_IE]
	orr	r1, r1, #IRQ_SERIAL
	strh	r1, [r2, #REG_IE]
	ldrh	r3, [r2, #REG_IF]
	tst	r1, r3
	bxeq	lr			@; nothing left for the game's handler
	b	chain

keep_irq:
	add	r2, r0, #0x200		@; games rewrite IE; keep our bit set
	ldrh	r1, [r2, #REG_IE]
	orr	r1, r1, #IRQ_SERIAL
	strh	r1, [r2, #REG_IE]

chain:
	ldr	r1, Link_agent_next
	cmp	r1, #0
	movne	pc, r1
	ldr	pc, [r0, #-0xC]		@; game's handler, relocated to 0x03007FF4

link_magic:
	.word	0x4C02			@; "L", protocol 2
Link_agent_return:
	.word	0x12345678		@; patched: original entry point
Link_agent_next:
	.word	0			@; patched: next ARM handler, 0 = the game's
Link_agent_end:
