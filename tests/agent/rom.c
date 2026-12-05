// Stand-in game for the link agent tests: a VBlank-driven loop that keeps
// known values in EWRAM and IWRAM, and can grab the link port like a
// multiplayer game does (A = take the port, B = let it go, L = rewrite IE every frame).
#include <gba.h>

#define EWRAM_FRAMES (*(volatile u32*)0x02000100)
#define EWRAM_PATTERN ((volatile u8*)0x02000200)
#define IWRAM_VALUE (*(volatile u32*)0x03000400)

int main(void) {
	irqInit();
	irqEnable(IRQ_VBLANK);
	for (int i = 0; i < 64; i++) {
		EWRAM_PATTERN[i] = (u8)(i * 7 + 3);
	}
	IWRAM_VALUE = 0xC0FFEE42;
	while (1) {
		VBlankIntrWait();
		EWRAM_FRAMES++;
		u16 keys = ~REG_KEYINPUT;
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
