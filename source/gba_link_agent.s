@;--------------------------------------------------------------------
@; Link agent: answers memory reads over the link port while a game runs.
@;
@; Appended to the game ROM and chained in front of the IRQ handler. The
@; GBA is a multiplayer-mode child at 115200 baud; a dongle on the link
@; port is the parent. Multiplayer mode needs only SC, SD, SI and GND,
@; which is all the child end of a 2-player cable carries (no SO).
@;
@; Protocol v5. Words are 16 bit. Each exchange carries one command in and
@; the answer to the previous command out.
@;   0nnnnnnn nnnnnnnn  READ     answer the 2 bytes at page base + n * 2
@;   100..... .....ppp  SETPAGE  select page p, zero the read counter,
@;                               answer the command itself
@;   11...... .......0  STATUS   answer LINK_MAGIC
@;   11...... .......1  STATUS   answer page << 8 | read counter
@; v3 adds writes and resets (0xAxxx), each a short sequence. The agent
@; checks a step against the answer to the step before, which it reads back
@; from SIOMULTI1: in multiplayer mode the hardware keeps there the word
@; this GBA itself sent in the exchange that just ended.
@;   A0hh  ADDR_HI  answer A0hh
@;   A1ll  ADDR_LO  after ADDR_HI: answer hhll, the byte offset in the page
@;   A200  ARM      after ADDR_LO: answer hhll again
@;   Bobb  DATA     after ARM or DATA: write byte bb at page base + the
@;                  offset answered last, answer offset + 1. o is the low
@;                  nibble of the offset the parent means: a DATA that finds
@;                  another offset answered (a word served late, or lost)
@;                  is refused, so a byte never lands one place off.
@;   A500  RESET_ARM  answer 5AFE
@;   A600  RESET_GAME after RESET_ARM: restart the game (no answer)
@;   A601  RESET_MENU after RESET_ARM: back to the EZ-Flash menu
@; A step out of order answers DEAD and starts over. The parent sends ARM,
@; and then DATA, only once it has seen ADDR_LO's answer come back right
@; (it arrives during ARM's exchange): a corrupted address is never written
@; to, and each DATA's answer tells the parent where the next byte goes.
@; Writes are bytewise (save RAM is 8 bit) and only to pages 0-5: ROM and
@; I/O answer DEAD, but for the blend registers 0x50-0x55: the parent
@; brightens the screen there for a moment when an achievement unlocks. The step reached is kept in JOYSTAT bits 4-5, which hold
@; on hardware; every other command clears it.
@; Pages are 64 KiB: 0-3 EWRAM, 4 IWRAM, 5 save RAM, 6 ROM start, 7 I/O.
@; v5, the achievement notice. Page 7 also reaches video memory:
@;   0000-3FFF I/O, 4000-43FF OAM, 4400-47FF palettes, 8000-FFFF OBJ VRAM
@;   (0x06010000-0x06017FFF). Written on page 7: DISPSTAT (04-05), the blend
@;   registers (50-55) and OBJ VRAM from F800 (its last 2 KiB, halfword
@;   read-modify-write: VRAM ignores byte writes).
@; While the word at 0x06017FFC is NOTICE_MAGIC, at every VCount interrupt
@; (the parent sets DISPSTAT's line, in the VBlank, after the game's own OAM
@; update) the agent copies 32 bytes from 0x06017FC0 to OAM 124-127 and 32
@; from 0x06017FA0 to OBJ palette 15, and keeps the VCount interrupt enabled.
@; The game never sees that interrupt meanwhile. The parent lays out the
@; tiles (0x06017800 on) and both blocks, sets the word, and at the end puts
@; the original OAM and palette in the blocks, waits, clears the word.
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
REG_JOYSTAT	= 0x58
REG_SIOMULTI1	= 0x22
REG_IE		= 0x00		@; offsets from 0x04000200
REG_IF		= 0x02

SIO_OURS	= 0x6103	@; multiplayer, IRQ, 115200, bit 8 = agent marker
SIO_PINS	= 0xFC		@; SI, SD, ID, error, busy: not ours to compare
SIO_PAGE	= 0x0E00
RCNT_COUNT	= 0x01F0
IRQ_SERIAL	= 0x80
IRQ_VCOUNT	= 0x04

Link_agent_start:
	mov	r0, #0x4000000
	adr	r1, Link_agent_irq
	str	r1, [r0, #-4]		@; 0x03FFFFFC mirrors 0x03007FFC
	ldr	pc, Link_agent_return

Link_agent_irq:
	add	r2, r0, #0x200
	ldrh	r1, [r2, #REG_IF]
	tst	r1, #IRQ_VCOUNT
	beq	link_irq
	mov	r12, #0x06000000
	add	r12, r12, #0x18000
	ldr	r3, [r12, #-4]!		@; 0x06017FFC
	ldr	r1, notice_magic
	cmp	r3, r1
	bne	link_irq		@; no notice: the game's own VCount
	sub	r12, r12, #0x5C		@; 0x06017FA0: palette, then OAM
	mov	r3, #0x05000000
	add	r3, r3, #0x3E0
	stmfd	sp!, {r4-r7}
	ldmia	r12!, {r4-r7}
	stmia	r3!, {r4-r7}
	ldmia	r12!, {r4-r7}
	stmia	r3!, {r4-r7}
	add	r3, r3, #0x02000000	@; 0x07000000 + 0x3E0 + 0x20
	sub	r3, r3, #0x20
	ldmia	r12!, {r4-r7}
	stmia	r3!, {r4-r7}
	ldmia	r12!, {r4-r7}
	stmia	r3!, {r4-r7}
	ldmfd	sp!, {r4-r7}
	mov	r1, #IRQ_VCOUNT
	strh	r1, [r2, #REG_IF]
	ldrh	r1, [r2, #REG_IF]
	ldrh	r3, [r2, #REG_IE]
	tst	r1, r3
	bxeq	lr			@; nothing else pending
link_irq:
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
	tst	r1, #0x2000
	bne	steps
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
	stmfd	sp!, {lr}
	bl	map7
	ldmfd	sp!, {lr}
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
	mov	r3, #0
reply_step:
	strh	r3, [r2, #REG_JOYSTAT]
	strh	r1, [r2, #REG_SIOMLT_SEND]
ack:
	add	r2, r0, #0x200
	mov	r1, #IRQ_SERIAL
	strh	r1, [r2, #REG_IF]	@; acknowledge our interrupt
	mov	r12, #0x06000000
	add	r12, r12, #0x18000
	ldr	r3, [r12, #-4]
	ldr	r12, notice_magic
	ldrh	r1, [r2, #REG_IE]
	orr	r1, r1, #IRQ_SERIAL
	cmp	r3, r12
	orreq	r1, r1, #IRQ_VCOUNT	@; a notice shows: keep its interrupt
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

@; Writes and resets. r1 command, r2 0x04000100; r4/r5 borrowed on the
@; IRQ stack.
steps:
	stmfd	sp!, {r4, r5}
	ldrh	r4, [r2, #REG_JOYSTAT]
	and	r4, r4, #0x30		@; step reached << 4
	ldrh	r5, [r2, #REG_SIOMULTI1] @; our last answer, as it went out
	and	r3, r1, #0xF000
	cmp	r3, #0xB000
	beq	data
	cmp	r3, #0xA000
	bne	step_bad
	and	r3, r1, #0x0F00
	and	r1, r1, #0xFF
	cmp	r3, #0x0000
	beq	addr_hi
	cmp	r3, #0x0100
	beq	addr_lo
	cmp	r3, #0x0200
	beq	arm
	cmp	r3, #0x0500
	beq	reset_arm
	cmp	r3, #0x0600
	beq	reset
step_bad:
	mov	r1, #0xDE00
	orr	r1, r1, #0xAD
	mov	r3, #0
	b	step_done
addr_hi:
	orr	r1, r1, #0xA000
	mov	r3, #0x10
	b	step_done
addr_lo:
	cmp	r4, #0x10
	bne	step_bad
	and	r3, r5, #0xFF00
	cmp	r3, #0xA000
	bne	step_bad
	and	r5, r5, #0xFF
	orr	r1, r1, r5, lsl #8
	mov	r3, #0x20
	b	step_done
arm:
	cmp	r4, #0x20
	bne	step_bad
	mov	r1, r5
	mov	r3, #0x30
	b	step_done
data:
	cmp	r4, #0x30
	bne	step_bad
	and	r3, r1, #0x0F00
	and	r12, r5, #0x0F
	cmp	r3, r12, lsl #8
	bne	step_bad
	and	r1, r1, #0xFF
	ldrh	r3, [r2, #REG_SIOCNT]
	and	r3, r3, #SIO_PAGE
	cmp	r3, #6 << 9
	blo	data_ok
	cmp	r3, #7 << 9		@; ROM: no
	bne	step_bad
	cmp	r5, #0xF800		@; page 7: OBJ VRAM's last 2 KiB,
	bhs	data_vram
	sub	r12, r5, #0x50		@; the blend registers BLDCNT, BLDALPHA,
	cmp	r12, #5			@; BLDY (0x50-0x55),
	bls	data_ok
	sub	r12, r5, #4		@; DISPSTAT (0x04-0x05)
	cmp	r12, #1
	bhi	step_bad
data_ok:
	adr	r12, pages
	ldr	r3, [r12, r3, lsr #7]
	strb	r1, [r3, r5]
data_next:
	add	r1, r5, #1
	mov	r3, #0x30
step_done:
	ldmfd	sp!, {r4, r5}
	b	reply_step
data_vram:
	add	r12, r5, #0x06000000
	add	r12, r12, #0x8000
	tst	r12, #1
	bic	r12, r12, #1
	ldrh	r3, [r12]
	bicne	r3, r3, #0xFF00
	orrne	r3, r3, r1, lsl #8
	biceq	r3, r3, #0xFF
	orreq	r3, r3, r1
	strh	r3, [r12]
	b	data_next

@; Page 7 address (0x0400xxxx) in r3 to the memory it stands for; other pages
@; untouched. r12 free. Called with bl: lr is saved and put back around it.
map7:
	and	r12, r3, #0xFF000000
	cmp	r12, #0x04000000
	bxne	lr
	sub	r12, r3, #0x04000000
	cmp	r12, #0x8000
	addhs	r3, r12, #0x06000000	@; 8000-FFFF: 0x06010000 on
	addhs	r3, r3, #0x8000
	bxhs	lr
	subs	r12, r12, #0x4000
	bxlo	lr			@; I/O
	cmp	r12, #0x400
	addlo	r3, r12, #0x07000000	@; OAM
	subhs	r12, r12, #0x400
	addhs	r3, r12, #0x05000000	@; palettes (and on)
	bx	lr

reset_arm:
	ldr	r1, reset_word
	mov	r3, #0
	b	step_done
reset:
	ldr	r3, reset_word
	cmp	r5, r3
	bne	step_bad
	cmp	r1, #1
	beq	reset_menu
	@; The game: how the kernel's reset hotkey ends, without switching the
	@; cartridge. RegisterRamReset 0xFC clears I/O, sound, SIO and video;
	@; SoftReset clears the top of IWRAM and enters the ROM, whose patched
	@; entry puts the kernel's stub and this agent back in front of the game.
	mov	r0, #0x4000000
	add	r1, r0, #0x200
	strh	r0, [r1, #8]		@; IME off (the low half of 0x4000000 is 0)
	mov	r1, #0
	str	r1, [r0, #-8]		@; 0x03007FF8: SoftReset's flag (7FFA) = 0: ROM
	mov	r0, #0xFC
	swi	0x010000		@; RegisterRamReset
	swi	0x000000		@; SoftReset
reset_menu:
	@; The menu: the kernel's reset hotkey (gba_sleep_patch.s reset_now),
	@; run from EWRAM since it switches the cartridge back to the kernel.
	adr	r1, menu_code
	adr	r3, menu_end
	mov	r2, #0x02000000
1:	ldr	r0, [r1], #4
	str	r0, [r2], #4
	cmp	r1, r3
	blt	1b
	mov	r0, #0x02000000
	add	r0, r0, #1
	bx	r0
reset_word:
	.word	0x5AFE

	.thumb
menu_code:			@; gba_sleep_patch.s reset_code, unchanged
	mov r0,#0x20
	lsl r3,r0,#22 @;#0x8000000 r3
	lsl r0,r0,#12 @;#0x0020000
	add r4,r3,r0  @;#0x8020000 r4
	add r5,r4,r0  @;#0x8040000 r5
	lsl r1,r0,#8  @;#0x2000000
	add r2,r3,r1  @;#0xa000000
	lsr r1,r3,#4  @;#0x0800000
	sub r6,r2,r1  @;#0x9800000
	lsr r1,r1,#4  @;#0x0080000
	add r6,r6,r1  @;#0x9880000 r6
	sub r2,r2,r0  @;#0x9fe0000 r2
	sub r7,r2,r0  @;#0x9fc0000 r7
	mov r0,#210
	lsl r0,r0,#8  @;0xd200 r0
	mov r1,#21
	lsl r1,r1,#8  @;0x1500 r1
	strh r0,[r2]
	strh r1,[r3]
	strh r0,[r4]
	strh r1,[r5]
	lsr r0,r3,#12 @;#0x0008000 r0
	add r0,#2
	strh r0,[r6]
	strh r1,[r7]
	lsl r1,r0,#11 @;#0x4000000
	sub r1,r1,#8  @;#0x3FFFFFA
	mov r0,#0xfc  @;#252 r0
	str r0,[r1]   @;#0x3FFFFFA (mirror of #0x3007FFA
	swi 0x01
	swi 0x00
	.align	2
menu_end:
	.arm

pages:
	.word	0x02000000, 0x02010000, 0x02020000, 0x02030000
	.word	0x03000000, 0x0E000000, 0x08000000, 0x04000000
link_magic:
	.word	0x4C05			@; "L", protocol 5
notice_magic:
	.word	0x4E4F5449		@; "ITON": a notice shows
Link_agent_return:
	.word	0x12345678		@; patched: original entry point
Link_agent_next:
	.word	0			@; patched: next ARM handler, 0 = the game's
Link_agent_end:
