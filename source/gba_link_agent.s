@;--------------------------------------------------------------------
@; Link agent: answers memory reads over the link port while a game runs.
@;
@; Appended to the game ROM and chained in front of the IRQ handler. The
@; GBA is the SPI slave (normal mode, 32 bit, external clock); a dongle on
@; the link port is the master.
@;
@; Protocol v1. Each exchange carries one command in and the answer to the
@; previous command out.
@;   command  = op << 28 | address
@;   op 1     = read the 4 bytes at address (little endian)
@;   other op = answer LINK_MAGIC
@; Ready line: SO is low while the agent waits for a word and high from
@; the end of a transfer until the answer is loaded (GBATEK slave recipe).
@;
@; The agent keeps no RAM. Its state is the SIO registers themselves, so a
@; game that programs the port for its own use takes it back instantly and
@; the agent only returns once the registers are idle again.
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

REG_SIODATA32	= 0x20		@; offsets from 0x04000100
REG_SIOCNT	= 0x28
REG_RCNT	= 0x34
REG_IE		= 0x00		@; offsets from 0x04000200
REG_IF		= 0x02

SIO_READY	= 0x5000	@; 32 bit, IRQ on completion, SO low
SIO_ARM		= 0x0088	@; start, SO high once the transfer ends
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
	bic	r3, r3, #4		@; bit 2 mirrors the SI pin
	movs	r1, r1, lsr #4		@; low 4 bits mirror the pins
	bne	check_gpio
	mov	r12, #SIO_READY
	orr	r12, r12, #0x08
	cmp	r3, r12			@; ours, transfer finished
	beq	serve
	orr	r12, r12, #0x80
	cmp	r3, r12			@; ours, still waiting for the master
	beq	keep_irq
	cmp	r3, #0			@; port never programmed: take it
	beq	hello
	b	chain			@; the game owns the port
check_gpio:
	cmp	r1, #0x800		@; BIOS default: general purpose, all inputs
	bne	chain
hello:
	ldr	r1, link_magic
	b	arm

serve:
	ldr	r1, [r2, #REG_SIODATA32]
	mov	r3, r1, lsr #28
	cmp	r3, #1
	ldrne	r1, link_magic
	bne	arm
	bic	r1, r1, #0xF0000000
	ldrb	r12, [r1, #3]		@; bytewise: any alignment, and SRAM is 8 bit
	ldrb	r3, [r1, #2]
	orr	r12, r3, r12, lsl #8
	ldrb	r3, [r1, #1]
	orr	r12, r3, r12, lsl #8
	ldrb	r3, [r1]
	orr	r1, r3, r12, lsl #8

arm:
	str	r1, [r2, #REG_SIODATA32]
	mov	r1, #0
	strh	r1, [r2, #REG_RCNT]
	mov	r1, #SIO_READY
	strh	r1, [r2, #REG_SIOCNT]
	orr	r1, r1, #SIO_ARM
	strh	r1, [r2, #REG_SIOCNT]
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
	.word	0x4C4E4B01		@; "LNK", protocol 1
Link_agent_return:
	.word	0x12345678		@; patched: original entry point
Link_agent_next:
	.word	0			@; patched: next ARM handler, 0 = the game's
Link_agent_end:
