package com.luxmips.spd;

import com.badlogic.gdx.Input;
import com.badlogic.gdx.InputProcessor;
import com.luxmips.spd.gen.LuxInputBase;
import com.watabou.input.ControllerHandler;
import org.teavm.interop.Address;

/** Input events from ls_input.c (remote, USB keyboard/mouse, controller, SSH terminal, test
 *  scripts) into libGDX's InputProcessor (SPD's InputHandler), its controller listeners, and
 *  the remote's own logic (LuxRemote). */
public final class LuxInput extends LuxInputBase {
	/* event types, as in luxspd.h */
	static final int EV_KEY = 1, EV_REMOTE = 2, EV_MOUSE_MOVE = 3, EV_MOUSE_BUTTON = 4, EV_WHEEL = 5,
			EV_PAD_BUTTON = 6, EV_PAD_AXIS = 7, EV_PAD_CONNECT = 8, EV_PANEL = 9, EV_QUIT = 10;

	private InputProcessor processor;
	/* A keyboard/remote key and a pad binding may hold the same libGDX key. */
	private static final int KEY_INPUT = 1, KEY_PAD = 2, KEY_OPTIONS = 4;
	private final int[] keys = new int[256];
	private final int[] ev = new int[4];
	private int mouseX, mouseY, width, height;
	private boolean mouseLeft, justTouched, cursorCatched, haveKeyboard;
	private long eventTimeNs;
	final LuxRemote remote = new LuxRemote(this);
	boolean quitRequested, panelWasOpen;
	long lastEventUs;		/* the last input event of any kind (LuxApplication: idle collections) */
	private static final int DIR_DPAD = 1, DIR_STICK = 2;
	private int padStickX, padStickY;

	void setSize(int w, int h) { width = w; height = h; mouseX = w / 2; mouseY = h / 2; }

	/** once per frame, before the game updates */
	void poll() {
		justTouched = false;
		while (LuxNative.poll(Address.ofData(ev)) != 0) {
			lastEventUs = LuxNative.nowUs();
			eventTimeNs = lastEventUs * 1000L;
			dispatch(ev[0], ev[1], ev[2], ev[3]);
		}
		if (LuxRemote.dungeon()) clearPadStickMenu();
		remote.tick();
	}

	void dispatch(int type, int code, int value, int extra) {
		switch (type) {
			case EV_KEY: keyboard(code, value, extra); break;
			case EV_REMOTE: remote.event(code, value); break;
			case EV_MOUSE_MOVE: mouseMove(code, value); break;
			case EV_MOUSE_BUTTON: mouseButton(code, value != 0); break;
			case EV_WHEEL: if (processor != null) processor.scrolled(0, -value); break;
			case EV_PAD_BUTTON: padButton(code, value != 0); break;
			case EV_PAD_AXIS: padAxis(code, value / 1000f); break;
			case EV_PAD_CONNECT:
				if (value == 0) releasePadBindings();
				LuxControllers.connected(value != 0, extra);
				break;
			case EV_PANEL: if (value == 0) { panelWasOpen = true; releaseAll(); remote.reset(); } break;
			case EV_QUIT: quitRequested = true; break;
		}
	}

	private static int padDirToRk(int code) {
		switch (code) {
			case LuxControllers.DUP: return LuxRemote.RK_UP;
			case LuxControllers.DDOWN: return LuxRemote.RK_DOWN;
			case LuxControllers.DLEFT: return LuxRemote.RK_LEFT;
			case LuxControllers.DRIGHT: return LuxRemote.RK_RIGHT;
			default: return -1;
		}
	}

	private static int rkToWalkKey(int r) {
		return r == LuxRemote.RK_UP ? Input.Keys.UP : r == LuxRemote.RK_DOWN ? Input.Keys.DOWN
				: r == LuxRemote.RK_LEFT ? Input.Keys.LEFT : Input.Keys.RIGHT;
	}

	private void clearPadStickMenu() {
		if (padStickX != 0) {
			remote.padDir(padStickX < 0 ? LuxRemote.RK_LEFT : LuxRemote.RK_RIGHT, false, DIR_STICK);
			padStickX = 0;
		}
		if (padStickY != 0) {
			remote.padDir(padStickY < 0 ? LuxRemote.RK_UP : LuxRemote.RK_DOWN, false, DIR_STICK);
			padStickY = 0;
		}
	}

	private void padButton(int code, boolean down) {
		remote.padUsed();
		int dir = padDirToRk(code);
		if (!down) {
			if (dir >= 0) {
				remote.padDir(dir, false, DIR_DPAD);
				key(rkToWalkKey(dir), false, KEY_PAD);
			}
			if (code == LuxControllers.CROSS) remote.padClick(false);
			if (code == LuxControllers.CIRCLE || code == LuxControllers.OPTIONS)
				key(Input.Keys.ESCAPE, false, code == LuxControllers.OPTIONS ? KEY_OPTIONS : KEY_PAD);
			LuxControllers.button(code, false);
			return;
		}
		if (!LuxRemote.dungeon()) {
			if (dir >= 0) { remote.padDir(dir, true, DIR_DPAD); return; }
			if (code == LuxControllers.CROSS) { remote.padClick(true); return; }
			if (code == LuxControllers.CIRCLE || code == LuxControllers.OPTIONS) {
				key(Input.Keys.ESCAPE, true, code == LuxControllers.OPTIONS ? KEY_OPTIONS : KEY_PAD);
				return;
			}
			if (code == LuxControllers.SQUARE) { remote.rightClick(); return; }
			LuxControllers.button(code, true);
			return;
		}
		/* In dungeon: if the user aimed the pointer (over HUD, docked Inventory, or map),
		 * Cross clicks directly at the pointer and Circle cancels/hides the pointer. */
		if (ControllerHandler.controllerPointerActive()) {
			if (code == LuxControllers.CROSS) { remote.padClick(true); return; }
			if (code == LuxControllers.SQUARE) { remote.rightClick(); return; }
			if (code == LuxControllers.CIRCLE) {
				ControllerHandler.setControllerPointer(false);
				return;
			}
		}
		if (dir >= 0) {
			ControllerHandler.setControllerPointer(false);
			key(rkToWalkKey(dir), true, KEY_PAD);
			return;
		}
		LuxControllers.button(code, true);
	}

	private void padAxis(int code, float v) {
		remote.padUsed();
		LuxControllers.axis(code, v);
		if (LuxRemote.dungeon()) {
			if ((code == LuxControllers.AXIS_LX || code == LuxControllers.AXIS_LY) && Math.abs(v) > 0.35f)
				ControllerHandler.setControllerPointer(false);
			return;
		}
		if (code == LuxControllers.AXIS_LX) {
			int nd = v < -0.55f ? -1 : v > 0.55f ? 1 : (v > -0.30f && v < 0.30f) ? 0 : padStickX;
			if (nd != padStickX) {
				if (padStickX != 0) remote.padDir(padStickX < 0 ? LuxRemote.RK_LEFT : LuxRemote.RK_RIGHT, false, DIR_STICK);
				padStickX = nd;
				if (nd != 0) remote.padDir(nd < 0 ? LuxRemote.RK_LEFT : LuxRemote.RK_RIGHT, true, DIR_STICK);
			}
		} else if (code == LuxControllers.AXIS_LY) {
			int nd = v < -0.55f ? -1 : v > 0.55f ? 1 : (v > -0.30f && v < 0.30f) ? 0 : padStickY;
			if (nd != padStickY) {
				if (padStickY != 0) remote.padDir(padStickY < 0 ? LuxRemote.RK_UP : LuxRemote.RK_DOWN, false, DIR_STICK);
				padStickY = nd;
				if (nd != 0) remote.padDir(nd < 0 ? LuxRemote.RK_UP : LuxRemote.RK_DOWN, true, DIR_STICK);
			}
		}
	}

	private void releasePadBindings() {
		for (int d = 0; d < 4; d++) {
			remote.padDir(d, false, DIR_DPAD | DIR_STICK);
			key(rkToWalkKey(d), false, KEY_PAD);
		}
		padStickX = padStickY = 0;
		key(Input.Keys.ESCAPE, false, KEY_PAD | KEY_OPTIONS);
		remote.padClick(false);
	}

	void releaseAll() {
		releasePadBindings();
		for (int k = 0; k < keys.length; k++)
			if (keys[k] != 0) key(k, false);
		if (mouseLeft) mouseButton(0, false);
		LuxControllers.releaseAll();
	}

	/* ---- keyboard (Linux key codes from ls_input.c) ---- */
	private void keyboard(int linuxCode, int value, int ch) {
		haveKeyboard = true;
		int k = gdxKey(linuxCode);
		if (value != 2 && k != Input.Keys.UNKNOWN) key(k, value != 0);
		if (value != 0 && ch != 0 && processor != null) processor.keyTyped((char) ch);
	}

	/** a libGDX key goes down/up (also used by the remote) */
	void key(int k, boolean down) {
		key(k, down, KEY_INPUT);
	}

	private void key(int k, boolean down, int source) {
		if (k <= 0 || k >= keys.length) return;
		int previous = keys[k];
		keys[k] = down ? previous | source : previous & ~source;
		if ((previous == 0) == (keys[k] == 0)) return;
		if (processor == null) return;
		if (down) processor.keyDown(k); else processor.keyUp(k);
	}

	void tapKey(int k) { key(k, true); key(k, false); }

	/* ---- mouse ---- */
	private void mouseMove(int dx, int dy) {
		mouseX = Math.max(0, Math.min(width - 1, mouseX + dx));
		mouseY = Math.max(0, Math.min(height - 1, mouseY + dy));
		remote.mouseUsed();
		if (processor == null) return;
		if (mouseLeft) processor.touchDragged(mouseX, mouseY, 0);
		else processor.mouseMoved(mouseX, mouseY);
	}

	private void mouseButton(int b, boolean down) {
		if (b == 0) { mouseLeft = down; if (down) justTouched = true; }
		remote.mouseUsed();
		if (processor == null) return;
		int button = b == 0 ? Input.Buttons.LEFT : b == 1 ? Input.Buttons.RIGHT : Input.Buttons.MIDDLE;
		if (down) processor.touchDown(mouseX, mouseY, 0, button);
		else processor.touchUp(mouseX, mouseY, 0, button);
	}

	static int gdxKey(int c) {
		// Linux input-event-codes.h -> com.badlogic.gdx.Input.Keys
		if (c >= 2 && c <= 10) return Input.Keys.NUM_1 + (c - 2);
		switch (c) {
			case 11: return Input.Keys.NUM_0;
			case 1: return Input.Keys.ESCAPE;
			case 12: return Input.Keys.MINUS;
			case 13: return Input.Keys.EQUALS;
			case 14: return Input.Keys.BACKSPACE;
			case 15: return Input.Keys.TAB;
			case 16: return Input.Keys.Q; case 17: return Input.Keys.W; case 18: return Input.Keys.E;
			case 19: return Input.Keys.R; case 20: return Input.Keys.T; case 21: return Input.Keys.Y;
			case 22: return Input.Keys.U; case 23: return Input.Keys.I; case 24: return Input.Keys.O;
			case 25: return Input.Keys.P;
			case 26: return Input.Keys.LEFT_BRACKET; case 27: return Input.Keys.RIGHT_BRACKET;
			case 28: return Input.Keys.ENTER;
			case 29: return Input.Keys.CONTROL_LEFT;
			case 30: return Input.Keys.A; case 31: return Input.Keys.S; case 32: return Input.Keys.D;
			case 33: return Input.Keys.F; case 34: return Input.Keys.G; case 35: return Input.Keys.H;
			case 36: return Input.Keys.J; case 37: return Input.Keys.K; case 38: return Input.Keys.L;
			case 39: return Input.Keys.SEMICOLON; case 40: return Input.Keys.APOSTROPHE; case 41: return Input.Keys.GRAVE;
			case 42: return Input.Keys.SHIFT_LEFT; case 43: return Input.Keys.BACKSLASH;
			case 44: return Input.Keys.Z; case 45: return Input.Keys.X; case 46: return Input.Keys.C;
			case 47: return Input.Keys.V; case 48: return Input.Keys.B; case 49: return Input.Keys.N;
			case 50: return Input.Keys.M; case 51: return Input.Keys.COMMA; case 52: return Input.Keys.PERIOD;
			case 53: return Input.Keys.SLASH; case 54: return Input.Keys.SHIFT_RIGHT;
			case 55: return Input.Keys.NUMPAD_MULTIPLY; case 56: return Input.Keys.ALT_LEFT; case 57: return Input.Keys.SPACE;
			case 59: return Input.Keys.F1; case 60: return Input.Keys.F2; case 61: return Input.Keys.F3;
			case 62: return Input.Keys.F4; case 63: return Input.Keys.F5; case 64: return Input.Keys.F6;
			case 65: return Input.Keys.F7; case 66: return Input.Keys.F8; case 67: return Input.Keys.F9;
			case 68: return Input.Keys.F10; case 87: return Input.Keys.F11; case 88: return Input.Keys.F12;
			case 71: return Input.Keys.NUMPAD_7; case 72: return Input.Keys.NUMPAD_8; case 73: return Input.Keys.NUMPAD_9;
			case 74: return Input.Keys.NUMPAD_SUBTRACT; case 75: return Input.Keys.NUMPAD_4; case 76: return Input.Keys.NUMPAD_5;
			case 77: return Input.Keys.NUMPAD_6; case 78: return Input.Keys.NUMPAD_ADD; case 79: return Input.Keys.NUMPAD_1;
			case 80: return Input.Keys.NUMPAD_2; case 81: return Input.Keys.NUMPAD_3; case 82: return Input.Keys.NUMPAD_0;
			case 83: return Input.Keys.NUMPAD_DOT; case 96: return Input.Keys.NUMPAD_ENTER;
			case 97: return Input.Keys.CONTROL_RIGHT; case 98: return Input.Keys.NUMPAD_DIVIDE; case 100: return Input.Keys.ALT_RIGHT;
			case 102: return Input.Keys.HOME; case 103: return Input.Keys.UP; case 104: return Input.Keys.PAGE_UP;
			case 105: return Input.Keys.LEFT; case 106: return Input.Keys.RIGHT; case 107: return Input.Keys.END;
			case 108: return Input.Keys.DOWN; case 109: return Input.Keys.PAGE_DOWN; case 110: return Input.Keys.INSERT;
			case 111: return Input.Keys.FORWARD_DEL;
			default: return Input.Keys.UNKNOWN;
		}
	}

	/* ---- libGDX Input ---- */
	int pointerX() { return mouseX; }
	int pointerY() { return mouseY; }
	@Override public void setInputProcessor(InputProcessor p) { processor = p; }
	@Override public InputProcessor getInputProcessor() { return processor; }
	@Override public boolean isKeyPressed(int key) {
		if (key == Input.Keys.ANY_KEY) { for (int held : keys) if (held != 0) return true; return false; }
		return key > 0 && key < keys.length && keys[key] != 0;
	}
	@Override public boolean isKeyJustPressed(int key) { return false; }
	@Override public int getX() { return mouseX; }
	@Override public int getY() { return mouseY; }
	@Override public int getX(int p) { return mouseX; }
	@Override public int getY(int p) { return mouseY; }
	@Override public boolean isTouched() { return mouseLeft; }
	@Override public boolean isTouched(int p) { return p == 0 && mouseLeft; }
	@Override public boolean justTouched() { return justTouched; }
	@Override public boolean isButtonPressed(int button) { return button == Input.Buttons.LEFT && mouseLeft; }
	@Override public boolean isButtonJustPressed(int button) { return button == Input.Buttons.LEFT && justTouched; }
	@Override public int getMaxPointers() { return 1; }
	@Override public long getCurrentEventTime() { return eventTimeNs; }
	@Override public void setCursorCatched(boolean catched) { cursorCatched = catched; }
	@Override public boolean isCursorCatched() { return cursorCatched; }
	@Override public void setCursorPosition(int x, int y) { mouseX = x; mouseY = y; }
	@Override public boolean isPeripheralAvailable(Input.Peripheral peripheral) {
		return peripheral == Input.Peripheral.HardwareKeyboard && haveKeyboard;
	}
}
