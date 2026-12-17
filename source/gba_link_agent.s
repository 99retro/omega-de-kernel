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
@;   0nnnnnnn nnnnnnnn  READ     answer the 2 bytes at page base + n * 2
@;   10...... .....ppp  SETPAGE  select page p, zero the read counter,
@;                               answer the command itself
@;   11...... .......0  STATUS   answer LINK_MAGIC
@;   11...... .......1  STATUS   answer page << 8 | read counter
@; Pages are 64 KiB: 0-3 EWRAM, 4 IWRAM, 5 save RAM, 6 ROM start, 7 I/O.
@; There is no ready line: a word sent before the previous one was served
@; replaces it. The read counter (mod 32) lets the parent catch that: it
@; asks for it after a run of fewer than 32 READs and repeats the run.
@;
@; The agent keeps no RAM. Its state is the SIO registers themselves, in
@; bits that hold a value on hardware and mean nothing in multiplayer mode:
@; SIOCNT bit 8 marks the port as ours, SIOCNT bits 9-11 hold the page and
@; RCNT bits 4-8 the read counter. (JOY_RECV/JOY_TRANS would be roomier but
@; read back zero outside JOY BUS mode.) A game that programs the port for
@; its own use takes it back instantly and the agent only returns once the
@; registers are idle again.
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
REG_IE		= 0x00		@; offsets from 0x04000200
REG_IF		= 0x02

SIO_OURS	= 0x6103	@; multiplayer, IRQ, 115200, bit 8 = agent marker
SIO_PINS	= 0xFC		@; SI, SD, ID, error, busy: not ours to compare
SIO_PAGE	= 0x0E00
RCNT_COUNT	= 0x01F0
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
	tst	r1, #0xC000		@; normal/multiplayer/UART mode?
	bne	check_gpio
	bic	r3, r3, #SIO_PINS
	bic	r3, r3, #SIO_PAGE
	mov	r12, #SIO_OURS & 0xFF00
	orr	r12, r12, #SIO_OURS & 0xFF
	cmp	r3, r12
	beq	ours
	cmp	r3, #0			@; port never programmed: take it
	beq	hello
	b	chain			@; the game owns the port
check_gpio:
	mov	r1, r1, lsr #4		@; low 4 bits mirror the pins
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
	ldrh	r1, [r2, #REG_SIOCNT]
	tst	r1, #0x80		@; served late, the next exchange is already
	bne	ack			@; running: its word is not there yet, and an
					@; answer written now would go out half way.
					@; Drop this one, the parent's count catches it.
	ldrh	r1, [r2, #REG_SIOMULTI0]
	tst	r1, #0x8000
	beq	read
	tst	r1, #0x4000
	bne	status
	and	r3, r1, #7		@; SETPAGE
	mov	r12, #SIO_OURS & 0xFF00
	orr	r12, r12, #SIO_OURS & 0xFF
	orr	r12, r12, r3, lsl #9
	strh	r12, [r2, #REG_SIOCNT]
	mov	r12, #0
	strh	r12, [r2, #REG_RCNT]
	b	reply
read:
	ldrh	r3, [r2, #REG_SIOCNT]
	and	r3, r3, #SIO_PAGE
	adr	r12, pages
	ldr	r3, [r12, r3, lsr #7]
	add	r3, r3, r1, lsl #1
	ldrb	r1, [r3]		@; bytewise: save RAM is 8 bit
	ldrb	r12, [r3, #1]
	orr	r1, r1, r12, lsl #8
	ldrh	r3, [r2, #REG_RCNT]
	add	r3, r3, #0x10
	and	r3, r3, #RCNT_COUNT
	strh	r3, [r2, #REG_RCNT]
	b	reply
status:
	tst	r1, #1
	ldreq	r1, link_magic
	beq	reply
	ldrh	r1, [r2, #REG_RCNT]
	and	r1, r1, #RCNT_COUNT
	mov	r1, r1, lsr #4
	ldrh	r3, [r2, #REG_SIOCNT]
	and	r3, r3, #SIO_PAGE
	orr	r1, r1, r3, lsr #1

reply:
	strh	r1, [r2, #REG_SIOMLT_SEND]
ack:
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

pages:
	.word	0x02000000, 0x02010000, 0x02020000, 0x02030000
	.word	0x03000000, 0x0E000000, 0x08000000, 0x04000000
link_magic:
	.word	0x4C02			@; "L", protocol 2
Link_agent_return:
	.word	0x12345678		@; patched: original entry point
Link_agent_next:
	.word	0			@; patched: next ARM handler, 0 = the game's
Link_agent_end:
