// Plays the dongle (multiplayer-mode parent) against a ROM patched with the
// link agent, inside mGBA. Usage: harness patched.gba
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAGIC 0x4C02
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

static void quiet(struct mLogger* l, int cat, enum mLogLevel lvl, const char* fmt, va_list args) {
	(void) l; (void) cat; (void) lvl; (void) fmt; (void) args;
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
	color_t* video = malloc(w * h * sizeof(color_t));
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
