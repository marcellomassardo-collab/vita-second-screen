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
#define MAGIC_INPUT 0x31545356u // "VST1": Vita -> PC, touch and buttons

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
	static uint8_t frame[FRAME_MAX];

	sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
	sceCtrlSetSamplingMode(SCE_CTRL_MODE_DIGITAL);
	scePowerSetArmClockFrequency(444);
	tjhandle tj = tjInitDecompress();

	// borrow the line (vitacompanion's own thread waits a read of up to a second: the call waits for it)
	while (run && vitaCompanionKernelUsbLend(1) < 0) {
		idle_picture(0);
		sceKernelDelayThread(500 * 1000);
	}
	SceUID th = sceKernelCreateThread("vscr_input", input_thread, 0x10000100, 0x4000, 0, 0, NULL);
	if (th >= 0)
		sceKernelStartThread(th, 0, NULL);

	unsigned have = 0, t = 0, waited = 0;
	while (run) {
		sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
		unsigned want = have < sizeof(FrameHead) ? CHUNK : 0;
		if (have >= sizeof(FrameHead)) {
			const FrameHead *h = (const FrameHead *)frame;
			unsigned need = sizeof(FrameHead) + h->size;
			want = need > have ? need - have : 0;
			if (want > CHUNK)
				want = CHUNK;
		}
		if (want) {
			if (have + want > FRAME_MAX)
				want = FRAME_MAX - have;
			int r = vitaCompanionKernelUsbRead(frame + have, CHUNK <= FRAME_MAX - have ? CHUNK : want, 20 * 1000);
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
			if (have == 0 && (r < (int)sizeof(FrameHead) || ((FrameHead *)frame)->magic != MAGIC_FRAME))
				continue; // (not the start of a picture: dropped, the next short packet ends it)
			have += (unsigned)r;
			const FrameHead *h = (const FrameHead *)frame;
			if (h->size > FRAME_MAX - sizeof(FrameHead)) {
				have = 0;
				continue;
			}
			if (have < sizeof(FrameHead) + h->size)
				continue;
		}
		const FrameHead *h = (const FrameHead *)frame;
		const int w = h->w > W ? W : h->w, hh = h->h > H ? H : h->h;
		uint32_t *dst = fb[cur ^ 1];
		if (w != W || hh != H)
			memset(dst, 0, W * H * 4);
		dst += ((H - hh) / 2) * W + (W - w) / 2;
		if (tjDecompress2(tj, frame + sizeof(FrameHead), h->size, (unsigned char *)dst, w, W * 4, hh, TJPF_RGBX,
		                  TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0) {
			cur ^= 1;
			show(cur);
			frames_shown++;
		}
		have = 0;
	}
	run = 0;
	if (th >= 0)
		sceKernelWaitThreadEnd(th, NULL, NULL);
	vitaCompanionKernelUsbLend(0);
	tjDestroy(tj);
	return sceKernelExitProcess(0);
}
