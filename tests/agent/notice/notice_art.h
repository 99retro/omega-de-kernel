// The achievement notice drawn on the GBA itself: a 128x16 box made of four
// 32x16 sprites (OAM 124-127, OBJ palette 15), tiles in OBJ VRAM from 0x06017800.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define NOTICE_TILES 0x06017800u  // tile 960: 1 KiB (1D), or 512 bytes each at rows 30 and 31 (2D)
// Agent v6: the notice is laid out at the end of EWRAM, which the agent copies to OBJ VRAM, OBJ
// palette 15 and OAM 124-127 at every serial interrupt while NOTICE_FLAG holds NOTICE_MAGIC.
#define NOTICE_STAGE 0x0203F800u  // 1 KiB of tiles, as notice_stage_at lays them out
#define NOTICE_PAL 0x0203FC00u
#define NOTICE_OAM 0x0203FC20u
#define NOTICE_FLAG 0x0203FC40u
#define NOTICE_END 0x0203FC44u
#define NOTICE_MAGIC 0x4E4F5449u

// Lines are Latin-1, at most 15 characters each are shown. tiles: 1024 bytes,
// sprite k's 8 tiles at k * 256 (4 wide, 2 high, row by row).
void notice_art(const char *line1, const char *line2, uint8_t tiles[1024], uint16_t pal[16]);
// The same with the achievement's badge (16x16, RGBA) at the left, in palette entries 4-15 (its 12
// colours used most), and 13 characters a line.
void notice_art_badge(const char *line1, const char *line2, const uint8_t rgba[16 * 16 * 4], uint8_t tiles[1024],
                      uint16_t pal[16]);
// OAM 124-127 for the box at the top centre. attr3 (the affine parameters
// sharing those entries) comes from the game's own OAM, in old.
void notice_oam(int map_1d, const uint16_t old[16], uint16_t oam[16]);
// Where tile byte i of tiles[] goes, from NOTICE_TILES, for the mapping.
uint32_t notice_tile_at(int map_1d, int i);
// Where it goes in the stage: its first 512 bytes land at NOTICE_TILES, the rest at
// NOTICE_TILES + 0x200 (1D) or + 0x400 (2D, the next tile row).
uint32_t notice_stage_at(int map_1d, int i);
#ifdef __cplusplus
}
#endif
