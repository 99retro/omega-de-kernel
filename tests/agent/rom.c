// Stand-in game for the link agent tests: a VBlank-driven loop that keeps
// known values in EWRAM and IWRAM, and can grab the link port like a
// multiplayer game does (A = take the port, B = let it go, L = rewrite IE every frame).
// Sprites are on and OAM is rewritten (all hidden) every frame, like a game's
// OAM update; R switches the OBJ tiles to 2D mapping.
#include <gba.h>
#include <stdio.h>

#define EWRAM_FRAMES (*(volatile u32*)0x02000100)
#define EWRAM_PATTERN ((volatile u8*)0x02000200)
#define R16(a) (*(volatile u16*)(0x04000000 + (a)))
#define R32(a) (*(volatile u32*)(0x04000000 + (a)))
#define IWRAM_VALUE (*(volatile u32*)0x03000400)

int main(void) {
	irqInit();
	irqEnable(IRQ_VBLANK);
	consoleDemoInit();
	iprintf("\n GBA LINK - TESTE AGENTE\n\n A: jogo pega a porta\n B: jogo solta a porta\n L: jogo reescreve IE\n");
	// Which link registers hold a value on this machine? (The agent needs a
	// few bits of storage. Emulators say yes to everything.)
	VBlankIntrWait();
	VBlankIntrWait();
	REG_IME = 0;
	u16 sio = REG_SIOCNT, rcnt = REG_RCNT;
	R32(0x154) = 0xA5A51234;
	R32(0x150) = 0x5A5A4321;
	R16(0x140) = 0x0040;
	R16(0x158) = 0x0030;
	REG_SIOCNT = sio | 0x0E00;
	REG_RCNT = rcnt | 0x01F0;
	u32 jt = R32(0x154), jr = R32(0x150);
	u16 jc = R16(0x140), js = R16(0x158), sc = REG_SIOCNT, rc = REG_RCNT;
	REG_RCNT = rcnt;
	REG_SIOCNT = sio;
	R16(0x140) = 0;
	R16(0x158) = 0;
	REG_IME = 1;
	iprintf("\x1b[11;1HJTRANS %08lX (A5A51234)\x1b[12;1HJRECV  %08lX (5A5A4321)\x1b[13;1HJOYCNT %04X (0040)\x1b[14;1HJOYSTAT %04X (0030)\x1b[15;1HSIOCNT %04X>%04X (+0E00)\x1b[16;1HRCNT   %04X>%04X (+01F0)",
		jt, jr, jc, js, sio, sc, rcnt, rc);
	for (int i = 0; i < 64; i++) {
		EWRAM_PATTERN[i] = (u8)(i * 7 + 3);
	}
	IWRAM_VALUE = 0xC0FFEE42;
	while (1) {
		VBlankIntrWait();
		for (int i = 0; i < 128; i++) {
			((volatile u16*)0x07000000)[i * 4] = 0x0200; // hidden
		}
		for (int i = 0; i < 0x200; i++) {
			((volatile u32*)0x06017800)[i] = 0x22222222; // sprite tiles streamed in
		}
		EWRAM_FRAMES++;
		if (!(EWRAM_FRAMES & 63)) {
			iprintf("\x1b[8;1HSIOCNT %04X RCNT %04X", REG_SIOCNT, REG_RCNT);
		}
		u16 keys = ~REG_KEYINPUT;
		REG_DISPCNT = MODE_0 | BG0_ON | OBJ_ON | ((keys & KEY_R) ? 0 : OBJ_1D_MAP);
		if (keys & KEY_L) {
			REG_IE = IRQ_VBLANK; // some games rewrite IE every frame
		}
		if (keys & KEY_A) {
			REG_RCNT = 0;
			REG_SIOCNT = 0x2003; // multiplayer mode, 115200
		}
		if (keys & KEY_B) {
			REG_SIOCNT = 0;
		}
	}
}
