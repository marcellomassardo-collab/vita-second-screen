// Second Screen: the Vita as a screen of the PC, over the USB cable of vitacompanion.
// The PC sends JPEG pictures; the touches and buttons go back, for the mouse.
// The line is borrowed from vitacompanion's kernel module while the app runs (vitaCompanionKernelUsbLend).
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#include <psp2/touch.h>
#include <stdint.h>
#include <string.h>
#include <turbojpeg.h>
#include <vitacompanion_kernel.h>

#define W 960
#define H 544
#define CHUNK (64 * 1024) // the largest read of the kernel module (VITACOMPANION_USB_MAX_TRANSFER)
#define FRAME_MAX (2 * 1024 * 1024)
#define MAGIC_FRAME 0x31435356u // "VSC1": PC -> Vita, a picture
#define MAGIC_STRIPS 0x32435356u // "VSC2": the same in horizontal strips, each its own JPEG (decoded on several cores)
#define STRIPS_MAX 4
#define MAGIC_INPUT 0x31545356u // "VST1": Vita -> PC, touch and buttons

// VSC2: the `size` bytes are u32 count, count x u32 length, then the strips' JPEGs one after the other, top to bottom
// PC -> Vita: this header, then `size` bytes of JPEG (and one byte more when the total would be a multiple of 512, so
// every picture ends with a short USB packet and a read never runs into the next one)
typedef struct {
	uint32_t magic, size;
	uint16_t w, h;
	uint32_t seq;
} FrameHead;

// Vita -> PC (16 bytes)
typedef struct {
	uint32_t magic, buttons;
	uint16_t x, y; // front touch, 0..1919 x 0..1087
	uint8_t down, frames_ok;
	uint16_t seq;
} InputMsg;

static uint32_t *fb[2];
static int cur;
static volatile int run = 1;
static volatile unsigned frames_shown;

// three picture buffers: the main thread reads into one, the decoder works on another, and a whole picture that
// comes while the decoder is busy waits in the third (a newer one takes its place)
static uint8_t frame[3][FRAME_MAX];
// the strips are decoded here, in memory with the CPU's cache, then copied to the screen in one go (decoding straight
// into video memory, written without cache, was slow)
static uint32_t work[W * H];
static SceUID sema_full, hand_lock;
static int decoding = -1, pending = -1; // (under hand_lock)
static tjhandle tj;

static void show(int i)
{
	SceDisplayFrameBuf f = { sizeof(f), fb[i], W, SCE_DISPLAY_PIXELFORMAT_A8B8G8R8, W, H };
	sceDisplaySetFrameBuf(&f, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

// waiting for the PC: dark screen with a small moving bar (the app is alive)
static void idle_picture(unsigned t)
{
	uint32_t *p = fb[cur ^ 1];
	for (int i = 0; i < W * H; i++)
		p[i] = 0xff1c1410;
	const int x0 = (int)(t * 6 % (W - 120));
	for (int y = H / 2 - 3; y < H / 2 + 3; y++)
		for (int x = x0; x < x0 + 120; x++)
			p[y * W + x] = 0xffffaa5a;
	cur ^= 1;
	show(cur);
}

// one worker a core: decodes its strip of the picture handed over
typedef struct {
	SceUID go;
	tjhandle tj;
	const uint8_t *jpeg;
	unsigned len;
	uint32_t *dst;
	int w, h, ok;
} Strip;
static Strip strips[STRIPS_MAX];
static SceUID sema_done;
static volatile int strips_run = 1; // (the workers end after the decoder, which may still be waiting for them)

static int strip_thread(SceSize args, void *argp)
{
	Strip *st = *(Strip **)argp;
	(void)args;
	while (strips_run) {
		SceUInt timeout = 200 * 1000;
		if (sceKernelWaitSema(st->go, 1, &timeout) < 0)
			continue;
		st->ok = tjDecompress2(st->tj, st->jpeg, st->len, (unsigned char *)st->dst, st->w, W * 4, st->h, TJPF_RGBX,
		                       TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0;
		sceKernelSignalSema(sema_done, 1);
	}
	return 0;
}

static int decode_thread(SceSize args, void *argp)
{
	(void)args; (void)argp;
	while (run) {
		SceUInt timeout = 200 * 1000;
		if (sceKernelWaitSema(sema_full, 1, &timeout) < 0)
			continue;
	next:;
		const uint8_t *buf = frame[decoding];
		const FrameHead *h = (const FrameHead *)buf;
		const int w = h->w > W ? W : h->w, hh = h->h > H ? H : h->h;
		// the black edges around a smaller picture: cleared in both buffers when the size changes, not every time
		static int last_w, last_h;
		if (w != last_w || hh != last_h) {
			memset(fb[0], 0, W * H * 4);
			memset(fb[1], 0, W * H * 4);
			last_w = w;
			last_h = hh;
		}
		uint32_t *const shown_at = fb[cur ^ 1] + ((H - hh) / 2) * W + (W - w) / 2;
		uint32_t *dst = work;
		int ok = 0;
		if (h->magic == MAGIC_FRAME)
			ok = tjDecompress2(tj, buf + sizeof(FrameHead), h->size, (unsigned char *)dst, w, W * 4, hh, TJPF_RGBX,
			                   TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0;
		else {
			const uint32_t *lens = (const uint32_t *)(buf + sizeof(FrameHead));
			const unsigned n = lens[0];
			if (n >= 1 && n <= STRIPS_MAX && 4 + 4 * n <= h->size) {
				const uint8_t *jp = (const uint8_t *)(lens + 1 + n), *end = buf + sizeof(FrameHead) + h->size;
				int y = 0, sent = 0;
				for (unsigned i = 0; i < n; i++) {
					int sw, sh, sub, cs;
					if (lens[1 + i] > (size_t)(end - jp) || tjDecompressHeader3(tj, jp, lens[1 + i], &sw, &sh, &sub, &cs) < 0 ||
					    y + sh > hh)
						break;
					Strip *st = &strips[i];
					st->jpeg = jp; st->len = lens[1 + i]; st->dst = dst + y * W; st->w = w; st->h = sh;
					sceKernelSignalSema(st->go, 1);
					sent++;
					jp += lens[1 + i];
					y += sh;
				}
				ok = sent > 0;
				for (int i = 0; i < sent; i++) {
					sceKernelWaitSema(sema_done, 1, NULL);
					ok &= strips[i].ok;
				}
			}
		}
		if (ok) {
			if (w == W)
				memcpy(shown_at, work, (size_t)W * hh * 4);
			else
				for (int y = 0; y < hh; y++)
					memcpy(shown_at + y * W, work + y * W, (size_t)w * 4);
			cur ^= 1;
			show(cur);
			frames_shown++;
		}
		sceKernelLockMutex(hand_lock, 1, NULL);
		decoding = pending;
		pending = -1;
		sceKernelUnlockMutex(hand_lock, 1);
		if (decoding >= 0 && run)
			goto next;
	}
	return 0;
}

// vitacompanion darkens the panel after 10 minutes without a button or a touch: here somebody may only be watching. While
// the pictures change it is told so; a still one goes dark all the same (the OLED), and is lit when it moves again.
// Two changes within 30 seconds, because the clock of the PC alone, one a minute, is nobody watching.
static void keep_lit(const FrameHead *h)
{
	static uint32_t before;
	static SceUInt64 changed, told;
	const uint8_t *p = (const uint8_t *)(h + 1);
	uint32_t sum = 2166136261u;
	for (unsigned i = 0; i < h->size; i++)
		sum = (sum ^ p[i]) * 16777619u;
	if (sum == before)
		return;
	before = sum;
	const SceUInt64 now = sceKernelGetProcessTimeWide();
	if (changed && now - changed < 30 * 1000000ull && (!told || now - told > 5 * 1000000ull)) {
		told = now;
		vitaCompanionKernelSetPanel(1);
	}
	changed = now;
}

static int input_thread(SceSize args, void *argp)
{
	(void)args; (void)argp;
	InputMsg last = { 0 };
	uint16_t seq = 0;
	unsigned quiet = 0;
	while (run) {
		SceTouchData td;
		SceCtrlData pad;
		InputMsg m = { MAGIC_INPUT, 0, last.x, last.y, 0, 0, 0 };
		if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &td, 1) > 0 && td.reportNum > 0) {
			m.x = td.report[0].x;
			m.y = td.report[0].y;
			m.down = (uint8_t)td.reportNum;
		}
		if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0)
			m.buttons = pad.buttons;
		if ((pad.buttons & (SCE_CTRL_START | SCE_CTRL_SELECT)) == (SCE_CTRL_START | SCE_CTRL_SELECT))
			run = 0;
		m.frames_ok = (uint8_t)frames_shown;
		// sent when something changed, and twice a second anyway (the PC knows the app is there)
		if (m.x != last.x || m.y != last.y || m.down != last.down || m.buttons != last.buttons || ++quiet >= 30) {
			quiet = 0;
			m.seq = seq++;
			vitaCompanionKernelUsbWrite(&m, sizeof(m), 100 * 1000);
			last = m;
		}
		sceKernelDelayThread(8 * 1000);
	}
	return 0;
}

int main(void)
{
	SceUID mem = sceKernelAllocMemBlock("vscr_fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 4 * 1024 * 1024, NULL);
	if (mem < 0)
		return sceKernelExitProcess(0);
	sceKernelGetMemBlockBase(mem, (void **)&fb[0]);
	fb[1] = fb[0] + 512 * 1024; // (2 MB each)

	sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	scePowerSetArmClockFrequency(444);
	tj = tjInitDecompress();
	sema_full = sceKernelCreateSema("vscr_full", 0, 0, 1, NULL);
	hand_lock = sceKernelCreateMutex("vscr_hand", 0, 0, NULL);

	// vitacompanion first answers the PC's launch request (taking the line before would leave the PC waiting)
	idle_picture(0);
	sceKernelDelayThread(3000 * 1000);

	// borrow the line (vitacompanion's own thread waits a read of up to a second: the call waits for it)
	while (run && vitaCompanionKernelUsbLend(1) < 0) {
		idle_picture(0);
		sceKernelDelayThread(500 * 1000);
	}
	SceUID th = sceKernelCreateThread("vscr_input", input_thread, 0x10000100, 0x4000, 0, 0, NULL);
	if (th >= 0)
		sceKernelStartThread(th, 0, NULL);
	SceUID dth = sceKernelCreateThread("vscr_decode", decode_thread, 0x10000100, 0x10000, 0, SCE_KERNEL_CPU_MASK_USER_1, NULL);
	if (dth >= 0)
		sceKernelStartThread(dth, 0, NULL);
	// the strip workers, one a core (the USB reads mostly wait in the kernel)
	sema_done = sceKernelCreateSema("vscr_done", 0, 0, STRIPS_MAX, NULL);
	SceUID sth[STRIPS_MAX];
	static const int cores[STRIPS_MAX] = { SCE_KERNEL_CPU_MASK_USER_0, SCE_KERNEL_CPU_MASK_USER_1, SCE_KERNEL_CPU_MASK_USER_2,
	                                       SCE_KERNEL_CPU_MASK_USER_0 };
	for (int i = 0; i < STRIPS_MAX; i++) {
		Strip *st = &strips[i];
		st->go = sceKernelCreateSema("vscr_go", 0, 0, 1, NULL);
		st->tj = tjInitDecompress();
		sth[i] = sceKernelCreateThread("vscr_strip", strip_thread, 0x10000100, 0x10000, 0, cores[i], NULL);
		if (sth[i] >= 0)
			sceKernelStartThread(sth[i], sizeof(st), &st);
	}

	// the app lives while the PC sends: it closes (and gives the line back) after 5 s without data, 45 s at the start
	SceUInt64 last_data = sceKernelGetProcessTimeWide();
	unsigned have = 0, t = 0, waited = 0, fill = 0;
	while (run) {
		sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
		if (sceKernelGetProcessTimeWide() - last_data > (frames_shown ? 5 : 45) * 1000000ull)
			break;
		uint8_t *const cur_frame = frame[fill];
		unsigned want = have < sizeof(FrameHead) ? CHUNK : 0;
		if (have >= sizeof(FrameHead)) {
			const FrameHead *h = (const FrameHead *)cur_frame;
			unsigned need = sizeof(FrameHead) + h->size;
			want = need > have ? need - have : 0;
			if (want > CHUNK)
				want = CHUNK;
		}
		if (want) {
			if (have + want > FRAME_MAX)
				want = FRAME_MAX - have;
			int r = vitaCompanionKernelUsbRead(cur_frame + have, CHUNK <= FRAME_MAX - have ? CHUNK : want, 20 * 1000);
			if (r <= 0) {
				if (++waited > 50 && !frames_shown) { // (a second with nothing: the waiting picture)
					waited = 0;
					idle_picture(t++);
				}
				if (r < 0 && r != VITACOMPANION_USB_ERROR_TIMEOUT)
					sceKernelDelayThread(50 * 1000);
				continue;
			}
			waited = 0;
			last_data = sceKernelGetProcessTimeWide();
			if (have == 0 && (r < (int)sizeof(FrameHead) ||
			                  (((FrameHead *)cur_frame)->magic != MAGIC_FRAME && ((FrameHead *)cur_frame)->magic != MAGIC_STRIPS)))
				continue; // (not the start of a picture: dropped, the next short packet ends it)
			have += (unsigned)r;
			const FrameHead *h = (const FrameHead *)cur_frame;
			if (h->size > FRAME_MAX - sizeof(FrameHead)) {
				have = 0;
				continue;
			}
			if (have < sizeof(FrameHead) + h->size)
				continue;
		}
		keep_lit((const FrameHead *)cur_frame);
		// a whole picture: to the decoder when it is free, otherwise it waits its turn (in place of an older one waiting)
		sceKernelLockMutex(hand_lock, 1, NULL);
		if (decoding < 0) {
			decoding = (int)fill;
			sceKernelSignalSema(sema_full, 1);
		} else
			pending = (int)fill;
		for (fill = 0; (int)fill == decoding || (int)fill == pending; fill++)
			;
		sceKernelUnlockMutex(hand_lock, 1);
		have = 0;
	}
	run = 0;
	if (th >= 0)
		sceKernelWaitThreadEnd(th, NULL, NULL);
	if (dth >= 0)
		sceKernelWaitThreadEnd(dth, NULL, NULL);
	strips_run = 0;
	for (int i = 0; i < STRIPS_MAX; i++)
		if (sth[i] >= 0)
			sceKernelWaitThreadEnd(sth[i], NULL, NULL);
	vitaCompanionKernelUsbLend(0);
	tjDestroy(tj);
	return sceKernelExitProcess(0);
}
