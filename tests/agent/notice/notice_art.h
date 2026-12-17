// The achievement notice drawn on the GBA itself: a 128x16 box made of four
// 32x16 sprites (OAM 124-127, OBJ palette 15), tiles in OBJ VRAM from 0x06017800.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define NOTICE_TILES 0x06017800u  // 32 tiles (1 KiB); with 2D mapping rows 30 and 31, columns 0-15
#define NOTICE_PAL 0x06017FA0u    // 32 bytes the agent copies to OBJ palette 15 every frame
#define NOTICE_OAM 0x06017FC0u    // 32 bytes the agent copies to OAM 124-127 every frame
#define NOTICE_FLAG 0x06017FFCu   // NOTICE_MAGIC while the notice shows
#define NOTICE_MAGIC 0x4E4F5449u
#define NOTICE_LINE 220           // VCount line of the copy (in the VBlank, after the game's OAM update)

// Lines are Latin-1, at most 15 characters each are shown. tiles: 1024 bytes,
// sprite k's 8 tiles at k * 256 (4 wide, 2 high, row by row).
void notice_art(const char *line1, const char *line2, uint8_t tiles[1024], uint16_t pal[16]);
// OAM 124-127 for the box at the top centre. attr3 (the affine parameters
// sharing those entries) comes from the game's own OAM, in old.
void notice_oam(int map_1d, const uint16_t old[16], uint16_t oam[16]);
// Where tile byte i of tiles[] goes, from NOTICE_TILES, for the mapping.
uint32_t notice_tile_at(int map_1d, int i);
#ifdef __cplusplus
}
#endif
