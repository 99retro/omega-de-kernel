// Plays the dongle (SPI master) against a ROM patched with the link agent,
// inside mGBA. Usage: harness patched.gba
#include <mgba/core/core.h>
#include <mgba/core/log.h>
#include <mgba/internal/gba/gba.h>
#include <mgba/internal/gba/io.h>
#include <stdio.h>
#include <stdlib.h>

#define MAGIC 0x4C4E4B01u
#define READ(addr) (0x10000000u | (addr))
#define KEY_A 0x001
#define KEY_B 0x002
#define KEY_L 0x200
#define CLOCK_CYCLES 2100 // CPU cycles while the master clocks 32 bits at 256 kHz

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

static bool agentReady(void) {
	return (*io(REG_RCNT) >> 4) == 0 && (*io(REG_SIOCNT) & 0x7081) == 0x5080;
}

// The master lives on the emulator's clock: every CLOCK_CYCLES it looks at
// the ready state and, if the agent is waiting, completes one exchange.
static uint32_t txq[64], rxq[64];
static int txn, txi;
static bool flood; // keep sending no-ops, for throughput
static int words;
static struct mTimingEvent clockEvent;

static void masterClock(struct mTiming* timing, void* context, uint32_t cyclesLate) {
	(void) context;
	if ((flood || txi < txn) && agentReady()) {
		uint32_t out = flood ? 0 : txq[txi];
		uint32_t in = *io(REG_SIODATA32_LO) | (uint32_t) *io(REG_SIODATA32_HI) << 16;
		*io(REG_SIODATA32_LO) = out;
		*io(REG_SIODATA32_HI) = out >> 16;
		*io(REG_SIOCNT) &= ~0x0080;
		gba->sio.siocnt = *io(REG_SIOCNT);
		GBARaiseIRQ(gba, GBA_IRQ_SIO, cyclesLate);
		if (!flood) {
			rxq[txi++] = in;
		}
		words++;
	}
	mTimingSchedule(timing, &clockEvent, CLOCK_CYCLES - cyclesLate);
}

static void frames(int n, int keys) {
	core->setKeys(core, keys);
	for (int i = 0; i < n; i++) {
		core->runFrame(core);
	}
}

// Send txq[0..n), leaving what came back in rxq. False on timeout.
static bool transact(int n, int maxFrames) {
	txn = n, txi = 0;
	for (int i = 0; i < maxFrames && txi < txn; i++) {
		core->runFrame(core);
	}
	bool done = txi == txn;
	txn = txi = 0;
	return done;
}

static bool exchange(uint32_t out, uint32_t* in) {
	txq[0] = out;
	bool done = transact(1, 30);
	*in = rxq[0];
	return done;
}

static uint32_t read32(uint32_t addr) {
	txq[0] = READ(addr), txq[1] = 0;
	CHECK(transact(2, 30), "no answer for %08X", addr);
	return rxq[1];
}

static int wordsPerSecond(int keys) {
	words = 0;
	flood = true;
	frames(60, keys);
	flood = false;
	return words;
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
	mTimingSchedule(&gba->timing, &clockEvent, CLOCK_CYCLES);

	uint32_t in = 0, v;

	// The agent takes the idle port and offers its magic.
	frames(30, 0);
	CHECK(exchange(0, &in), "agent never armed");
	CHECK(in == MAGIC, "hello %08X", in);

	// Aligned reads: ROM header, IWRAM.
	v = read32(0x080000A0);
	CHECK(v == 0x4B4E494C, "ROM title %08X", v); // "LINK"
	v = read32(0x03000400);
	CHECK(v == 0xC0FFEE42, "IWRAM %08X", v);

	// Pipelined block read: every exchange sends the next address and
	// returns the previous answer.
	uint8_t got[64];
	for (int i = 0; i <= 16; i++) {
		txq[i] = READ(0x02000200 + (i & 15) * 4);
	}
	CHECK(transact(17, 60), "block read stalled");
	for (int i = 0; i < 16; i++) {
		uint32_t word = rxq[i + 1];
		got[i * 4] = word, got[i * 4 + 1] = word >> 8, got[i * 4 + 2] = word >> 16, got[i * 4 + 3] = word >> 24;
	}
	for (int i = 0; i < 64; i++) {
		CHECK(got[i] == (uint8_t) (i * 7 + 3), "EWRAM[%d] = %02X", i, got[i]);
	}

	// Unaligned read.
	v = read32(0x02000201);
	CHECK(v == 0x1F18110A, "unaligned %08X", v);

	// Unknown opcodes answer the magic.
	exchange(0xF0000000, &in);
	exchange(0, &in);
	CHECK(in == MAGIC, "unknown op %08X", in);

	// The game keeps running at full speed while we talk.
	uint32_t f0 = read32(0x02000100);
	uint32_t c0 = core->frameCounter(core);
	int fast = wordsPerSecond(0);
	uint32_t f1 = read32(0x02000100);
	uint32_t c1 = core->frameCounter(core);
	CHECK(f1 - f0 >= c1 - c0 - 2 && f1 - f0 <= c1 - c0 + 2, "game frames %u vs emulated %u", f1 - f0, c1 - c0);
	CHECK(fast > 600, "only %d words/s", fast);

	// A game that rewrites IE every frame only slows us down.
	int slow = wordsPerSecond(KEY_L);
	CHECK(slow >= 50, "only %d words/s with IE rewritten", slow);
	v = read32(0x03000400);
	CHECK(v == 0xC0FFEE42, "IWRAM with IE rewritten %08X", v);

	// The game takes the port: the agent must leave it alone.
	frames(3, KEY_A);
	frames(30, 0);
	CHECK((*io(REG_SIOCNT) & 0x3000) == 0x2000, "agent clobbered the game's mode: %04X", *io(REG_SIOCNT));
	CHECK(!exchange(0, &in), "agent answered while the game owns the port");

	// The game lets go: the agent comes back with its magic.
	frames(3, KEY_B);
	frames(3, 0);
	CHECK(exchange(0, &in), "agent did not come back");
	CHECK(in == MAGIC, "hello after release %08X", in);

	printf("%d words/s idle game, %d words/s with IE rewritten every frame\n", fast, slow);
	printf(failures ? "FAILED (%d)\n" : "OK\n", failures);
	return failures != 0;
}
