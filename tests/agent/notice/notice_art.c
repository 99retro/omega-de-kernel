#include "notice_art.h"
#include "font8x8.h"
#include <string.h>

static void put(uint8_t *tiles, int x, int y, int c) {
    int sprite = x / 32, tx = (x % 32) / 8, ty = y / 8;
    uint8_t *b = tiles + sprite * 256 + (ty * 4 + tx) * 32 + (y % 8) * 4 + (x % 8) / 2;
    if (x & 1) *b = (*b & 0x0F) | c << 4;
    else *b = (*b & 0xF0) | c;
}

static void text(uint8_t *tiles, const char *s, int x, int y, int c) {
    for (int n = 0; *s && n < 15; s++, n++, x += 8) {
        uint8_t ch = (uint8_t)*s;
        if (ch < 32) ch = '?';
        const uint8_t *g = font8x8[ch - 32];
        for (int r = 0; r < 8; r++)
            for (int k = 0; k < 8; k++)
                if (g[r] & (0x80 >> k)) put(tiles, x + k, y + r, c);
    }
}

#define RGB(r, g, b) (uint16_t)((r) >> 3 | ((g) >> 3) << 5 | ((b) >> 3) << 10)

void notice_art(const char *line1, const char *line2, uint8_t tiles[1024], uint16_t pal[16]) {
    memset(pal, 0, 32);
    pal[1] = RGB(0x1E, 0x15, 0x3A);  // box: 99retro night purple
    pal[2] = RGB(0xF2, 0xB8, 0x3C);  // edge and title: gold
    pal[3] = RGB(0xF4, 0xF0, 0xE8);  // text: off-white
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 128; x++)
            put(tiles, x, y, (x < 2 || x > 125) ? 2 : 1);
    text(tiles, line1, 4, 0, 2);
    text(tiles, line2, 4, 8, 3);
}

void notice_oam(int map_1d, const uint16_t old[16], uint16_t oam[16]) {
    for (int k = 0; k < 4; k++) {
        int tile = 960 + (map_1d ? 8 * k : 4 * k);
        oam[k * 4 + 0] = 4 | 1 << 14;                 // y 4, wide, 16 colours
        oam[k * 4 + 1] = (56 + 32 * k) | 2 << 14;     // x, 32x16
        oam[k * 4 + 2] = tile | 0 << 10 | 15 << 12;   // priority 0, palette 15
        oam[k * 4 + 3] = old[k * 4 + 3];
    }
}

uint32_t notice_tile_at(int map_1d, int i) {
    if (map_1d) return i;
    int sprite = i / 256, t = (i % 256) / 32, tx = t % 4, ty = t / 4;
    return ((ty * 32) + sprite * 4 + tx) * 32 + i % 32;
}

uint32_t notice_stage_at(int map_1d, int i) {
    uint32_t t = notice_tile_at(map_1d, i);
    return t < 0x200 ? t : 0x200 | (t & 0x1FF);
}
