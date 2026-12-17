// Plays the dongle (multiplayer-mode parent) against a ROM patched with the
// link agent, inside mGBA. Usage: harness patched.gba
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "notice/notice_art.h"

#define MAGIC 0x4C08
#define ADDR_HI(o) (0xA000 | ((o) >> 8))
#define ADDR_LO(o) (0xA100 | ((o) & 0xFF))
#define ARM 0xA200
#define DATA(o, b) (0xB000 | ((o) & 0xF) << 8 | (b))
#define OLD_DATA(b) (0xA300 | (b)) // v3, refused
#define RESET_ARM 0xA500
#define RESET_GAME 0xA600
#define RESET_MENU 0xA601
#define DEAD 0xDEAD
#define READ(offset) (((offset) >> 1) & 0x7FFF)
#define SETPAGE(page) (0x8000 | (page))
#define STATUS_MAGIC 0xC000
#define STATUS_STATE 0xC001
#define MAX_RUN 30 // the agent's read counter wraps at 32
#define KEY_A 0x001
#define KEY_B 0x002
#define KEY_L 0x200
#define FRAME_CYCLES 280896
#define GAP_FAST 7000 // one 36 bit exchange at 115200 baud plus a pause
#define GAP_SLOW (FRAME_CYCLES + 20000) // for games that mask our interrupt

static struct mCore* core;
static struct GBA* gba;
static int failures;

#define CHECK(cond, ...) \
	do { \
		if (!(cond)) { \
			failures++; \
			printf("FAIL %s:%d: ", __FILE__, __LINE__); \
			printf(__VA_ARGS__); \
			printf("\n"); \
		} \
	} while (0)

// The one thing logged that matters: the kernel's switch back to itself
// (RESET_MENU writes 0xD200 to 0x09FE0000 first; mGBA calls it a bad store).
static bool kernelSwitch;
static color_t* video;
static unsigned videoW, videoH;
static void quiet(struct mLogger* l, int cat, enum mLogLevel lvl, const char* fmt, va_list args) {
	(void) l; (void) cat; (void) lvl;
	char line[160];
	vsnprintf(line, sizeof line, fmt, args);
	if (strstr(line, "09FE0000")) {
		kernelSwitch = true;
	}
}
static struct mLogger logger = { .log = quiet };

static uint16_t* io(int reg) {
	return &gba->memory.io[reg >> 1];
}

static bool agentOwnsPort(void) {
	return (*io(REG_RCNT) & 0xC000) == 0 && (*io(REG_SIOCNT) & 0xF103) == 0x6103;
}

// The parent lives on the emulator's clock: every `gap` cycles it runs one
// exchange if it has a word queued. Like the real thing it cannot tell
// whether the agent served the previous word.
#define QUEUE 300
static uint16_t txq[QUEUE], rxq[QUEUE];
static int txn, txi;
static int gap = GAP_FAST;
static struct mTimingEvent clockEvent;

static void masterClock(struct mTiming* timing, void* context, uint32_t cyclesLate) {
	(void) context;
	if (txi < txn && agentOwnsPort()) {
		rxq[txi] = *io(REG_SIOMLT_SEND);
		*io(REG_SIOMULTI0) = txq[txi];
		*io(REG_SIOMULTI1) = rxq[txi];
		txi++;
		GBARaiseIRQ(gba, GBA_IRQ_SIO, cyclesLate);
	}
	mTimingSchedule(timing, &clockEvent, gap); // a real parent never shortens the pause
}

static void frames(int n, int keys) {
	core->setKeys(core, keys);
	for (int i = 0; i < n; i++) {
		core->runFrame(core);
	}
}

// Send txq[0..n), leaving what came back in rxq. False on timeout.
static bool transact(int n) {
	int maxFrames = (int) ((long long) n * gap / FRAME_CYCLES) + 30;
	txn = n, txi = 0;
	for (int i = 0; i < maxFrames && txi < txn; i++) {
		core->runFrame(core);
	}
	bool done = txi == txn;
	txn = txi = 0;
	return done;
}

static bool exchange(uint16_t out, uint16_t* in) {
	txq[0] = out;
	bool done = transact(1);
	*in = rxq[0];
	return done;
}

// 64 KiB pages the agent can reach. -1: not readable.
static int pageOf(uint32_t addr) {
	switch (addr >> 24) {
	case 2: return (addr >> 16) & 3;
	case 3: return 4;
	case 0xE: return 5;
	case 8: return addr < 0x08010000 ? 6 : -1;
	case 4: return 7;
	}
	return -1;
}

// One run of n READs inside a page. The answer to word i arrives with word
// i + 1, so the run ends by asking for the read counter, which proves no
// word was dropped.
static bool readRun(int page, uint32_t offset, uint8_t* out, int n) {
	int k = 0;
	txq[k++] = SETPAGE(page);
	for (int i = 0; i < n; i++) {
		txq[k++] = READ(offset + i * 2);
	}
	txq[k++] = STATUS_STATE;
	txq[k++] = STATUS_MAGIC;
	if (!transact(k)) {
		return false;
	}
	if (rxq[n + 2] != (page << 8 | n)) {
		if (getenv("LINK_DEBUG")) {
			printf("run page %d offset %04X n=%d gap=%d: state %04X\n", page, offset, n, gap, rxq[n + 2]);
		}
		return false;
	}
	for (int i = 0; i < n; i++) {
		out[i * 2] = rxq[i + 2];
		out[i * 2 + 1] = rxq[i + 2] >> 8;
	}
	return true;
}

static int retries;

// Read len bytes from an even address, repeating runs that lost a word and
// falling back to one word per frame when the game keeps our interrupt masked.
static bool readEven(uint32_t addr, uint8_t* out, int len) {
	while (len > 0) {
		int page = pageOf(addr);
		if (page < 0) {
			return false;
		}
		uint32_t offset = addr & 0xFFFF;
		int n = (len + 1) / 2;
		int max = gap == GAP_FAST ? MAX_RUN : 8;
		if (n > max) {
			n = max;
		}
		if (n > (int) (0x10000 - offset) / 2) {
			n = (0x10000 - offset) / 2;
		}
		uint8_t buf[MAX_RUN * 2];
		int tries = 0;
		while (!readRun(page, offset, buf, n)) {
			if (!agentOwnsPort()) {
				return false;
			}
			retries++;
			if (++tries == 3) {
				gap = GAP_SLOW;
				n = n > 8 ? 8 : n;
			}
			if (tries == 8) {
				return false;
			}
		}
		int got = n * 2 > len ? len : n * 2;
		memcpy(out, buf, got);
		addr += got, out += got, len -= got;
	}
	return true;
}

static bool readMem(uint32_t addr, uint8_t* out, int len) {
	if (addr & 1) { // READ is word aligned: fetch the byte before as well
		uint8_t first[2];
		if (!readEven(addr - 1, first, 2)) {
			return false;
		}
		*out++ = first[1];
		addr++, len--;
	}
	return readEven(addr, out, len);
}

static uint32_t read32(uint32_t addr) {
	uint8_t b[4] = { 0 };
	CHECK(readMem(addr, b, 4), "no answer for %08X", addr);
	return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t) b[3] << 24;
}

// Write len (<= 28) bytes as the ESP does: the address first, checked from
// ADDR_LO's answer (it comes back during ARM's exchange), then the bytes,
// each answered with the offset of the next. False if any answer is off.
static bool writeOnce(uint32_t addr, const uint8_t* data, int len) {
	int page = pageOf(addr);
	uint16_t off = addr & 0xFFFF;
	txq[0] = SETPAGE(page), txq[1] = ADDR_HI(off), txq[2] = ADDR_LO(off), txq[3] = ARM;
	if (!transact(4) || rxq[2] != ADDR_HI(off) || rxq[3] != off) {
		return false;
	}
	for (int i = 0; i < len; i++) {
		txq[i] = DATA(off + i, data[i]);
	}
	txq[len] = STATUS_MAGIC;
	if (!transact(len + 1) || rxq[0] != off) {
		return false;
	}
	for (int i = 0; i < len; i++) {
		if (rxq[i + 1] != (uint16_t) (off + i + 1)) {
			return false;
		}
	}
	return true;
}

// As the ESP does: a run refused (a word served late) is sent again.
static bool writeMem(uint32_t addr, const uint8_t* data, int len) {
	for (int tries = 0; tries < 5; tries++) {
		if (writeOnce(addr, data, len)) {
			return true;
		}
		retries++;
	}
	return false;
}

// A 24-bit BMP of the screen (sips turns it into a PNG).
static void screenshot(const char* path) {
	FILE* f = fopen(path, "wb");
	uint32_t row = videoW * 3, size = 54 + row * videoH;
	uint8_t h[54] = { 'B', 'M' };
	h[2] = size, h[3] = size >> 8, h[4] = size >> 16, h[10] = 54, h[14] = 40;
	h[18] = videoW, h[19] = videoW >> 8, h[22] = videoH, h[26] = 1, h[28] = 24;
	fwrite(h, 1, 54, f);
	for (int y = videoH - 1; y >= 0; y--) {
		for (unsigned x = 0; x < videoW; x++) {
			uint32_t c = video[y * videoW + x];
			uint8_t px[3] = { c >> 16, c >> 8, c }; // B, G, R
			fwrite(px, 1, 3, f);
		}
	}
	fclose(f);
}

static bool writeBig(uint32_t addr, const uint8_t* data, int len) {
	for (int at = 0; at < len; at += 28) {
		if (!writeMem(addr + at, data + at, len - at < 28 ? len - at : 28)) {
			return false;
		}
	}
	return true;
}

// Keep the link busy for n frames, about one word per 1.8 ms as the ESP pings.
static int shown, missed; // frames with and without the box while pinged (after it first showed)
static void ping(int n, int keys) {
	core->setKeys(core, keys);
	int was = gap, k = FRAME_CYCLES / 30000;
	gap = 30000;
	for (int f = 0; f < n; f++) {
		for (int i = 0; i < k; i++) {
			txq[i] = STATUS_MAGIC;
		}
		transact(k);
		uint32_t edge = video[8 * videoW + 56], inside = video[8 * videoW + 60];
		bool on = edge != inside && (edge & 0xFF) > 0xC0;
		if (on) shown++; else if (shown) missed++;
		if (getenv("NOTICE_TRACE")) putchar(on ? '#' : '.');
	}
	if (getenv("NOTICE_TRACE")) putchar('\n');
	gap = was;
}

// The achievement notice, as the ESP shows it (agent v6): staged at the end of
// EWRAM, flag set, pinged while it shows, then the game's own tiles, palette and
// OAM staged back for a moment, the flag cleared and the stage zeroed. The game
// trashes OBJ VRAM's tail every frame, like Castlevania.
static void noticeTest(int map1d, const char* shot) {
	int keys = map1d ? 0 : 0x100; // R: 2D mapping
	frames(2, keys);
	uint8_t tiles[1024], stage[1024], old[1024];
	uint16_t pal[16], oam[16], oldOam[16], oldPal[16], got[16];
	if (map1d) { // with a badge: a ring of colours on see-through
		uint8_t rgba[16 * 16 * 4];
		for (int i = 0; i < 256; i++) {
			int x = i % 16 - 8, y = i / 16 - 8, r2 = x * x + y * y;
			uint8_t* p = rgba + i * 4;
			p[0] = 40 + 13 * (i % 16), p[1] = 200 - 12 * (i / 16), p[2] = r2 < 20 ? 255 : 60, p[3] = r2 < 64 ? 255 : 0;
		}
		notice_art_badge("Primeiro passo", "+10 Achou a espada", rgba, tiles, pal);
	} else {
		notice_art("Primeiro passo", "10 pts  Achou a espada", tiles, pal);
	}
	CHECK(readMem(0x040043E0, (uint8_t*) oldOam, 32) && readMem(0x040047E0, (uint8_t*) oldPal, 32), "OAM/palette read");
	uint32_t second = 0x0400F800 + (map1d ? 0x200 : 0x400);
	CHECK(readMem(0x0400F800, old, 512) && readMem(second, old + 512, 512), "VRAM read");
	notice_oam(map1d, oldOam, oam);
	for (int i = 0; i < 1024; i++) {
		stage[notice_stage_at(map1d, i)] = tiles[i];
	}
	CHECK(writeBig(NOTICE_STAGE, stage, 1024) && writeBig(NOTICE_PAL, (uint8_t*) pal, 32) && writeBig(NOTICE_OAM, (uint8_t*) oam, 32), "stage");
	static const uint8_t magic[4] = { 0x49, 0x54, 0x4F, 0x4E };
	CHECK(writeMem(NOTICE_FLAG, magic, 4), "notice flag");
	shown = missed = 0;
	ping(30, keys);
	CHECK(!missed, "the box missed %d of %d frames", missed, shown + missed);
	// On screen: the box's gold edge at its left side.
	uint32_t edge = video[8 * videoW + 56], inside = video[8 * videoW + 60];
	CHECK(edge != inside && (edge & 0xFF) > 0xC0, "no notice on screen (%06X %06X)", edge, inside);
	screenshot(shot);
	CHECK(writeBig(NOTICE_STAGE, old, 1024) && writeBig(NOTICE_PAL, (uint8_t*) oldPal, 32) && writeBig(NOTICE_OAM, (uint8_t*) oldOam, 32), "stage back");
	ping(3, keys);
	static uint8_t zero[NOTICE_END - NOTICE_STAGE];
	CHECK(writeMem(NOTICE_FLAG, zero, 4) && writeBig(NOTICE_STAGE, zero, sizeof zero), "notice off");
	frames(3, keys);
	CHECK(readMem(0x040047E0, (uint8_t*) got, 32) && !memcmp(got, oldPal, 32), "palette not back");
	uint8_t back[sizeof zero];
	CHECK(readMem(NOTICE_STAGE, back, sizeof back) && !memcmp(back, zero, sizeof zero), "stage not zeroed");
	uint16_t in = 0;
	CHECK(exchange(STATUS_MAGIC, &in) && in == MAGIC, "agent gone after the notice");
}

// RESET_ARM then the reset. RESET_ARM's answer comes back during the reset's
// own exchange: when it is 5AFE the agent saw it too and the reset is under
// way; else a word was dropped and the pair is sent again.
static bool reset(uint16_t which) {
	for (int i = 0; i < 5; i++) {
		txq[0] = RESET_ARM, txq[1] = which;
		if (transact(2) && rxq[1] == 0x5AFE) {
			return true;
		}
	}
	return false;
}

// Verified bytes read from EWRAM during one second of game time.
static int bytesPerSecond(int keys) {
	uint8_t buf[256];
	int bytes = 0;
	core->setKeys(core, keys);
	uint32_t start = core->frameCounter(core);
	while (core->frameCounter(core) - start < 60) {
		int len = gap == GAP_FAST ? 256 : 16;
		if (!readMem(0x02000200, buf, len)) {
			break;
		}
		for (int i = 0; i < 64 && i < len; i++) {
			CHECK(buf[i] == (uint8_t) (i * 7 + 3), "EWRAM[%d] = %02X", i, buf[i]);
		}
		bytes += len;
	}
	return bytes;
}

int main(int argc, char** argv) {
	if (argc != 2) {
		return 2;
	}
	mLogSetDefaultLogger(&logger);
	core = mCoreFind(argv[1]);
	if (!core || !core->init(core)) {
		printf("cannot start core\n");
		return 2;
	}
	mCoreInitConfig(core, NULL);
	unsigned w, h;
	core->desiredVideoDimensions(core, &w, &h);
	video = malloc(w * h * sizeof(color_t));
	videoW = w, videoH = h;
	core->setVideoBuffer(core, video, w);
	if (!mCoreLoadFile(core, argv[1])) {
		printf("cannot load %s\n", argv[1]);
		return 2;
	}
	core->reset(core);
	gba = core->board;
	clockEvent.name = "Link master";
	clockEvent.callback = masterClock;
	mTimingSchedule(&gba->timing, &clockEvent, gap);

	uint16_t in = 0;
	uint32_t v;

	if (getenv("DUMP_VRAM")) { // the libgba console font, for the notice art
		frames(60, 0);
		FILE* f = fopen(getenv("DUMP_VRAM"), "wb");
		fwrite(gba->video.vram, 1, 0x8000, f);
		fclose(f);
		return 0;
	}
	if (getenv("LINK_SMOKE")) { // any patched game: does the agent come up and read its header?
		frames(600, 0);
		uint8_t title[16] = { 0 };
		bool hello = exchange(STATUS_MAGIC, &in) && in == MAGIC;
		bool read = hello && readMem(0x080000A0, title, 16);
		printf("agent %s, header \"%.16s\", %d runs repeated, frame %u\n", hello ? "answers" : "SILENT", read ? (char*) title : "?", retries, (unsigned) core->frameCounter(core));
		return !read;
	}

	// The agent takes the idle port and offers its magic.
	frames(30, 0);
	CHECK(exchange(STATUS_MAGIC, &in), "agent never took the port");
	CHECK(in == MAGIC, "hello %04X", in);

	// ROM header, IWRAM.
	v = read32(0x080000A0);
	CHECK(v == 0x4B4E494C, "ROM title %08X", v); // "LINK"
	v = read32(0x03000400);
	CHECK(v == 0xC0FFEE42, "IWRAM %08X", v);

	// Block read.
	uint8_t got[64];
	CHECK(readMem(0x02000200, got, 64), "block read failed");
	for (int i = 0; i < 64; i++) {
		CHECK(got[i] == (uint8_t) (i * 7 + 3), "EWRAM[%d] = %02X", i, got[i]);
	}

	// Unaligned read, and one that crosses into the next page.
	v = read32(0x02000201);
	CHECK(v == 0x1F18110A, "unaligned %08X", v);
	v = read32(0x0200FFFE);
	CHECK(v == 0, "page crossing %08X", v);
	CHECK(retries == 0, "%d runs repeated against an idle game", retries);

	// The game keeps running at full speed while we talk.
	uint32_t f0 = read32(0x02000100);
	uint32_t c0 = core->frameCounter(core);
	int fast = bytesPerSecond(0);
	uint32_t f1 = read32(0x02000100);
	uint32_t c1 = core->frameCounter(core);
	CHECK(f1 - f0 >= c1 - c0 - 2 && f1 - f0 <= c1 - c0 + 2, "game frames %u vs emulated %u", f1 - f0, c1 - c0);
	CHECK(fast > 3000, "only %d bytes/s", fast);
	// A game handler that acknowledges every pending interrupt at once (as
	// libgba's does) now and then swallows ours. Rare, caught, repeated.
	CHECK(retries <= 3, "%d runs repeated against an idle game", retries);
	int idleRetries = retries;
	retries = 0;

	// A game that rewrites IE every frame drops words: the address check
	// catches it and the parent slows down to one word per frame.
	core->setKeys(core, KEY_L);
	v = read32(0x03000400);
	CHECK(v == 0xC0FFEE42, "IWRAM with IE rewritten %08X", v);
	CHECK(retries > 0 && gap == GAP_SLOW, "dropped words went unnoticed");
	int slow = bytesPerSecond(KEY_L);
	CHECK(slow >= 32, "only %d bytes/s with IE rewritten", slow);
	gap = GAP_FAST;

	// v3: writes, checked by reading back.
	core->setKeys(core, 0);
	uint8_t pattern[16], back[16];
	for (int i = 0; i < 16; i++) {
		pattern[i] = (uint8_t) (0x5A ^ i * 13);
	}
	CHECK(writeMem(0x02001000, pattern, 16), "EWRAM write");
	CHECK(readMem(0x02001000, back, 16) && !memcmp(back, pattern, 16), "EWRAM write did not land");
	CHECK(writeMem(0x03000501, pattern, 5), "IWRAM odd write");
	CHECK(readMem(0x03000501, back, 5) && !memcmp(back, pattern, 5), "IWRAM odd write did not land");
	CHECK(writeMem(0x0E000010, pattern, 8), "save RAM write");
	CHECK(readMem(0x0E000010, back, 8) && !memcmp(back, pattern, 8), "save RAM write did not land");
	CHECK(writeMem(0x0E00FFFE, pattern, 2), "save RAM write at the page end");
	// Out of order, refused pages, wrong arming: DEAD and nothing written.
	txq[0] = SETPAGE(0), txq[1] = DATA(0, 0x77), txq[2] = STATUS_MAGIC;
	CHECK(transact(3) && rxq[2] == DEAD, "DATA without ARM answered %04X", rxq[2]);
	txq[0] = SETPAGE(0), txq[1] = ADDR_LO(0x1000), txq[2] = ARM, txq[3] = STATUS_MAGIC;
	CHECK(transact(4) && rxq[2] == DEAD && rxq[3] == DEAD, "ADDR_LO without ADDR_HI answered %04X %04X", rxq[2], rxq[3]);
	CHECK(readMem(0x02001000, back, 1) && back[0] == pattern[0], "a refused write landed");
	txq[0] = SETPAGE(6), txq[1] = ADDR_HI(0x10), txq[2] = ADDR_LO(0x10), txq[3] = ARM, txq[4] = DATA(0x10, 0), txq[5] = STATUS_MAGIC;
	CHECK(transact(6) && rxq[5] == DEAD, "ROM write answered %04X", rxq[5]);
	txq[0] = SETPAGE(7), txq[1] = ADDR_HI(0x200), txq[2] = ADDR_LO(0x200), txq[3] = ARM, txq[4] = DATA(0x200, 0), txq[5] = STATUS_MAGIC;
	CHECK(transact(6) && rxq[5] == DEAD, "I/O write answered %04X", rxq[5]);
	// The Castlevania case: a game that holds our interrupt back while the
	// parent sends at full speed. Words get served late; none may land one
	// place off. Save RAM around the run is checked untouched.
	{
		uint8_t around[96], want[96], run[28];
		for (int i = 0; i < 96; i++) {
			want[i] = (uint8_t) (i * 7 + 1);
		}
		CHECK(writeMem(0x0E000200, want, 28) && writeMem(0x0E000200 + 28, want + 28, 28) && writeMem(0x0E000200 + 56, want + 56, 28) && writeMem(0x0E000200 + 84, want + 84, 12), "save RAM fill");
		for (int i = 0; i < 28; i++) {
			run[i] = (uint8_t) ~want[34 + i];
		}
		core->setKeys(core, KEY_L);
		int before = retries, landed = 0;
		for (int k = 0; k < 20; k++) {
			landed += writeOnce(0x0E000200 + 34, run, 28);
			for (int i = 0; i < 28; i++) {
				run[i] = ~run[i];
			}
			CHECK(readMem(0x0E000200, around, 96), "save RAM read back");
			for (int i = 0; i < 96; i++) {
				if (i >= 34 && i < 62) continue;
				CHECK(around[i] == want[i], "a byte landed off the run at +%d (try %d)", i, k);
			}
		}
		core->setKeys(core, 0);
		printf("IE rewritten: %d of 20 runs went through whole, nothing off the run\n", landed);
		(void) before;
	}

	// The unlock flash: the blend registers are the only I/O written.
	{
		static const uint8_t bright[2] = { 0xBF, 0x00 }, none[2] = { 0, 0 };
		uint8_t b[2];
		CHECK(writeMem(0x04000050, bright, 2) && readMem(0x04000050, b, 2) && b[0] == 0xBF && b[1] == 0, "BLDCNT write");
		CHECK(writeMem(0x04000050, none, 2) && readMem(0x04000050, b, 2) && b[0] == 0, "BLDCNT put back");
		CHECK(!writeOnce(0x04000056, none, 1) && !writeOnce(0x0400004E, none, 1), "I/O outside the blend registers written");
	}

	noticeTest(1, "out/notice-1d.bmp");
	noticeTest(0, "out/notice-2d.bmp");

	// A lost DATA: the next one names an offset the agent did not answer.
	txq[0] = SETPAGE(0), txq[1] = ADDR_HI(0x1000), txq[2] = ADDR_LO(0x1000), txq[3] = ARM;
	txq[4] = DATA(0x1001, 0x77), txq[5] = DATA(0x1002, 0x78), txq[6] = STATUS_MAGIC;
	CHECK(transact(7) && rxq[5] == DEAD && rxq[6] == DEAD, "DATA for the wrong offset answered %04X %04X", rxq[5], rxq[6]);
	CHECK(readMem(0x02001000, back, 3) && !memcmp(back, pattern, 3), "a byte for the wrong offset landed");
	txq[0] = SETPAGE(0), txq[1] = ADDR_HI(0x1000), txq[2] = ADDR_LO(0x1000), txq[3] = ARM, txq[4] = OLD_DATA(0x77), txq[5] = STATUS_MAGIC;
	CHECK(transact(6) && rxq[5] == DEAD, "v3 DATA answered %04X", rxq[5]);
	CHECK(readMem(0x02001000, back, 1) && back[0] == pattern[0], "a v3 DATA landed");
	txq[0] = SETPAGE(0), txq[1] = RESET_GAME, txq[2] = STATUS_MAGIC;
	CHECK(transact(3) && rxq[2] == DEAD, "RESET without RESET_ARM answered %04X", rxq[2]);
	CHECK(read32(0x03000400) == 0xC0FFEE42, "game state lost");

	// RESET_GAME: the game starts over (main puts the IWRAM value back) and
	// the agent is in front of it again.
	static const uint8_t zero[4];
	CHECK(writeMem(0x03000400, zero, 4) && read32(0x03000400) == 0, "IWRAM clear");
	CHECK(reset(RESET_GAME), "reset not sent");
	frames(30, 0);
	CHECK(exchange(STATUS_MAGIC, &in) && in == MAGIC, "agent gone after RESET_GAME (%04X)", in);
	CHECK(read32(0x03000400) == 0xC0FFEE42, "game did not restart");
	CHECK(!kernelSwitch, "RESET_GAME touched the cartridge");

	// RESET_MENU: the kernel hotkey's code runs from EWRAM (on the cartridge
	// it switches to the kernel; here the ROM stays and the game restarts).
	CHECK(writeMem(0x03000400, zero, 4), "IWRAM clear");
	CHECK(reset(RESET_MENU), "reset not sent");
	frames(30, 0);
	CHECK(exchange(STATUS_MAGIC, &in) && in == MAGIC, "agent gone after RESET_MENU (%04X)", in);
	CHECK(kernelSwitch, "RESET_MENU did not switch the cartridge to the kernel");
	CHECK(read32(0x03000400) == 0xC0FFEE42, "game did not restart after RESET_MENU");

	// The game takes the port: the agent must leave it alone.
	frames(3, KEY_A);
	frames(30, 0);
	CHECK((*io(REG_SIOCNT) & 0x3100) == 0x2000, "agent clobbered the game's mode: %04X", *io(REG_SIOCNT));
	CHECK(!exchange(STATUS_MAGIC, &in), "agent answered while the game owns the port");

	// The game lets go: the agent comes back with its magic.
	frames(3, KEY_B);
	frames(3, 0);
	CHECK(exchange(STATUS_MAGIC, &in), "agent did not come back");
	CHECK(in == MAGIC, "hello after release %04X", in);

	printf("%d bytes/s idle game (%d runs repeated), %d bytes/s with IE rewritten every frame\n", fast, idleRetries, slow);
	printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
	return failures != 0;
}
