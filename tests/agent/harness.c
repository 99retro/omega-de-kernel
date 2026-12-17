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
#define READ 0x0000
#define SETL(addr) (0x4000 | ((addr) & 0x3FFF))
#define SETH(addr) (0x8000 | (((addr) >> 14) & 0x3FFF))
#define STATUS_MAGIC 0xC000
#define STATUS_LO 0xC001
#define STATUS_HI 0xC002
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
	return (*io(REG_RCNT) >> 4) == 0 && (*io(REG_SIOCNT) & 0xFF03) == 0x6103;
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

// One run of n READs. The answer to word i arrives with word i + 1, so the
// run ends by asking for the address, which proves no word was dropped.
static bool readRun(uint32_t addr, uint8_t* out, int n) {
	int k = 0;
	txq[k++] = SETH(addr);
	txq[k++] = SETL(addr);
	for (int i = 0; i < n; i++) {
		txq[k++] = READ;
	}
	txq[k++] = STATUS_LO;
	txq[k++] = STATUS_HI;
	txq[k++] = STATUS_MAGIC;
	if (!transact(k)) {
		return false;
	}
	uint32_t end = (addr & 0x0FFFFFFF) + 2 * n;
	if (rxq[n + 3] != (end & 0xFFFF) || rxq[n + 4] != end >> 16) {
		if (getenv("LINK_DEBUG")) {
			printf("run %08X n=%d gap=%d: end %04X:%04X want %08X, echoes %04X %04X, frame %u\n", addr, n, gap, rxq[n + 4], rxq[n + 3], end, rxq[1], rxq[2], (unsigned) core->frameCounter(core));
		}
		return false;
	}
	for (int i = 0; i < n; i++) {
		out[i * 2] = rxq[i + 3];
		out[i * 2 + 1] = rxq[i + 3] >> 8;
	}
	return true;
}

static int retries;

// Read len bytes (even), repeating runs that lost a word and falling back to
// one word per frame when the game keeps our interrupt masked.
static bool readMem(uint32_t addr, uint8_t* out, int len) {
	while (len > 0) {
		int n = len / 2;
		int max = gap == GAP_FAST ? 64 : 8;
		if (n > max) {
			n = max;
		}
		int tries = 0;
		while (!readRun(addr, out, n)) {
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
		addr += n * 2, out += n * 2, len -= n * 2;
	}
	return true;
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

	// Unaligned read, and one whose address carries out of the SETL bits.
	v = read32(0x02000201);
	CHECK(v == 0x1F18110A, "unaligned %08X", v);
	v = read32(0x02003FFE);
	CHECK(v == 0, "carry %08X", v);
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
