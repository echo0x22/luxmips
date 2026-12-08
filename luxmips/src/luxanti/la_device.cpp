/* SPDX-License-Identifier: GPL-2.0-only */
/* luxanti device: an IrrlichtMt device for the VF320 (no SDL, no window system).
 *
 * Replaces irr/src/Irrlicht.cpp (createDeviceEx and the few globals in it) so that no upstream
 * file has to be edited: the only device is CIrrDeviceLux, the only driver la_driver.cpp's
 * software renderer, which reports itself as EDT_NULL (Luanti then uses plain base materials
 * instead of GLSL; luxanti's shader hook gives them their lighting model back).
 *
 * The device owns the frame loop's edges: run() polls the input layer (which may block in the
 * system panel), the cursor is ours (relative mode = playing, absolute = a menu is open and the
 * D-pad/stick moves a pointer that the driver draws), and the game's monotonic clock can be
 * stopped (the build wraps clock_gettime: Luanti's client and server threads all measure time
 * through it, so while the panel is open the whole game stands still). */
#include "irrlicht.h"
#include "CIrrDeviceStub.h"
#include "CImage.h"
#include "IImageLoader.h"
#include "IImageWriter.h"
#include "os.h"
#include "matrix4.h"
#include "SMaterial.h"
#include "IOSOperator.h"
#include <string>
#include "luxanti.h"
#include "la_irr.h"

#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/*########################################################################################################################*
*--------------------------------------------------------Clock------------------------------------------------------------*
*#########################################################################################################################*/
static uint64_t paused_ns, pause_start_ns;
static volatile int clock_paused;

static uint64_t real_ns(void)
{
	struct timespec t;

	la_real_clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

extern "C" int la_wrap_clock_gettime(clockid_t id, struct timespec *t) __asm__("__wrap_" LA_CLOCK_SYMBOL);
extern "C" int la_wrap_clock_gettime(clockid_t id, struct timespec *t)
{
	uint64_t ns;

	/* Luanti uses CLOCK_MONOTONIC_RAW: all monotonic clocks are answered from one base, so
	 * that nothing jumps when the first pause starts */
	if (id != CLOCK_MONOTONIC && id != CLOCK_MONOTONIC_RAW && id != CLOCK_BOOTTIME)
		return la_real_clock_gettime(id, t);
	ns = (clock_paused ? pause_start_ns : real_ns()) - paused_ns;
	t->tv_sec = (time_t)(ns / 1000000000u);
	t->tv_nsec = (long)(ns % 1000000000u);
	return 0;
}

void la_clock_pause(int paused)
{
	if (paused && !clock_paused) {
		pause_start_ns = real_ns();
		clock_paused = 1;
	} else if (!paused && clock_paused) {
		paused_ns += real_ns() - pause_start_ns;
		clock_paused = 0;
	}
}

uint32_t la_now_ms(void) { return (uint32_t)(real_ns() / 1000000u); }
uint64_t la_now_us(void) { return real_ns() / 1000u; }

/*########################################################################################################################*
*--------------------------------------------------------Cursor-----------------------------------------------------------*
*#########################################################################################################################*/
class CLuxCursor : public gui::ICursorControl
{
public:
	CLuxCursor(int w, int h) : W(w), H(h), Pos(w / 2, h / 2) {}
	void setVisible(bool visible) override { Visible = visible; }
	bool isVisible() const override { return Visible; }
	void setPosition(const core::position2d<f32> &pos) override { setPosition(pos.X, pos.Y); }
	void setPosition(f32 x, f32 y) override { setPosition((s32)(x * (f32)W), (s32)(y * (f32)H)); }
	void setPosition(const core::position2d<s32> &pos) override { setPosition(pos.X, pos.Y); }
	void setPosition(s32 x, s32 y) override
	{
		Pos.X = core::clamp(x, 0, W - 1);
		Pos.Y = core::clamp(y, 0, H - 1);
	}
	const core::position2d<s32> &getPosition(bool updateCursor) override { return Pos; }
	core::position2d<f32> getRelativePosition(bool updateCursor) override
	{
		return core::position2d<f32>((f32)Pos.X / (f32)W, (f32)Pos.Y / (f32)H);
	}
	void setReferenceRect(core::rect<s32> *rect) override {}
	void setRelativeMode(bool relative) override { Relative = relative; }

	int W, H;
	core::position2d<s32> Pos;
	bool Visible = true, Relative = false;
};

/* clipboard inside the process (replaces irr/src/COSOperator.cpp, which needs SDL) */
class CLuxOSOperator : public IOSOperator
{
public:
	void copyToClipboard(const c8 *text) const override { Clip = text ? text : ""; }
	void copyToPrimarySelection(const c8 *text) const override { copyToClipboard(text); }
	const c8 *getTextFromClipboard() const override { return Clip.c_str(); }
	const c8 *getTextFromPrimarySelection() const override { return Clip.c_str(); }
	mutable std::string Clip;
};

/*########################################################################################################################*
*--------------------------------------------------------Device-----------------------------------------------------------*
*#########################################################################################################################*/
namespace video {
IVideoDriver *createLuxDriver(io::IFileSystem *io, const core::dimension2d<u32> &screenSize);
}

static class CIrrDeviceLux *the_device;

class CIrrDeviceLux : public CIrrDeviceStub
{
public:
	CIrrDeviceLux(const SIrrlichtCreationParameters &params) : CIrrDeviceStub(params)
	{
		int w = (int)params.WindowSize.Width, h = (int)params.WindowSize.Height;

		the_device = this;
		if (la_display_init(&w, &h)) {
			os::Printer::log("luxanti: cannot use the projector framebuffer /dev/fb0", ELL_ERROR);
			return;
		}
		Size = core::dimension2d<u32>((u32)w, (u32)h);
		Cursor = new CLuxCursor(w, h);
		CursorControl = Cursor;
		Operator = new CLuxOSOperator();
		VideoDriver = video::createLuxDriver(FileSystem, Size);
		createGUIAndScene();
		la_input_init();
		la_guard_start();
	}

	~CIrrDeviceLux() override
	{
		la_input_close();
		the_device = nullptr;
	}

	bool run() override
	{
		os::Timer::tick();
		la_bench_frame();
		if (la_input_poll() || la_guard_quit())
			Close = true;
		return !Close;
	}
	void yield() override { sched_yield(); }
	void sleep(u32 timeMs, bool pauseTimer) override
	{
		const bool wasStopped = Timer ? Timer->isStopped() : true;

		if (pauseTimer && !wasStopped)
			Timer->stop();
		usleep(timeMs * 1000);
		if (pauseTimer && !wasStopped)
			Timer->start();
	}
	void setWindowCaption(const wchar_t *text) override {}
	bool isWindowActive() const override { return true; }
	bool isWindowFocused() const override { return true; }
	bool isWindowMinimized() const override { return false; }
	bool isFullscreen() const override { return true; }
	void closeDevice() override { Close = true; }
	void setResizable(bool resize) override {}
	void minimizeWindow() override {}
	void maximizeWindow() override {}
	void restoreWindow() override {}
	core::position2di getWindowPosition() override { return core::position2di(0, 0); }
	E_DEVICE_TYPE getType() const override { return EIDT_BEST; }
	/* 48 dpi: Luanti scales its GUI by dpi / 96; the 288x216 picture is small */
	float getDisplayDensity() const override { return 48.0f; }
	u32 getScancodeFromKey(const Keycode &key) const override { return la_scancode_from_key(key); }
	Keycode getKeyFromScancode(const u32 scancode) const override { return la_key_from_scancode(scancode); }
	GamepadButtonLabel getGamepadButtonLabel(const GamepadButton button) const override
	{
		switch (button) {
		case GamepadButton::SOUTH: return GamepadButtonLabel::CROSS;
		case GamepadButton::EAST: return GamepadButtonLabel::CIRCLE;
		case GamepadButton::WEST: return GamepadButtonLabel::SQUARE;
		case GamepadButton::NORTH: return GamepadButtonLabel::TRIANGLE;
		default: return GamepadButtonLabel::UNKNOWN;
		}
	}

	core::dimension2d<u32> Size;
	CLuxCursor *Cursor = nullptr;
};

/* ---- for the input layer ---- */
bool la_post_event(const SEvent &ev)
{
	return the_device && the_device->postEventFromUser(ev);
}

int la_cursor_relative(void)
{
	return the_device && the_device->Cursor ? the_device->Cursor->Relative : 1;
}

int la_cursor_visible(void)
{
	return the_device && the_device->Cursor && the_device->Cursor->Visible;
}

void la_cursor_get(int *x, int *y)
{
	if (the_device && the_device->Cursor) {
		*x = the_device->Cursor->Pos.X;
		*y = the_device->Cursor->Pos.Y;
	} else {
		*x = *y = 0;
	}
}

void la_cursor_set(int x, int y)
{
	if (the_device && the_device->Cursor)
		the_device->Cursor->setPosition(x, y);
}

void la_game_size(int *w, int *h)
{
	*w = the_device ? (int)the_device->Size.Width : 0;
	*h = the_device ? (int)the_device->Size.Height : 0;
}

/*########################################################################################################################*
*--------------------------------------------------Irrlicht.cpp replacement-----------------------------------------------*
*#########################################################################################################################*/
extern "C" IrrlichtDevice *createDeviceEx(const SIrrlichtCreationParameters &params)
{
	CIrrDeviceLux *dev = new CIrrDeviceLux(params);

	if (!dev->getVideoDriver()) {
		dev->drop();
		return nullptr;
	}
	return dev;
}

extern "C" void showErrorMessageBox(IrrlichtDevice *dev, const char *title, const char *message)
{
	fprintf(stderr, LA_NAME ": [%s] %s\n", title ? title : "Irrlicht", message);
}

namespace core
{
const matrix4 IdentityMatrix(matrix4::EM4CONST_IDENTITY);
}

namespace video
{
const SMaterial IdentityMaterial;

extern "C" bool isDriverSupported(E_DRIVER_TYPE driver)
{
	return driver == EDT_NULL;
}

/* JPEG is read by la_jpeg.cpp (reduced while decoding) and never written: screenshots are PNG. */
class CNoJPGWriter : public IImageWriter
{
public:
	bool isAWriteableFileExtension(const io::path &filename) const override { return false; }
	bool writeImage(io::IWriteFile *file, IImage *image, u32 param = 0) const override { return false; }
};
IImageWriter *createImageWriterJPG() { return new CNoJPGWriter(); }
}
