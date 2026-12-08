package com.luxmips.spd;

import com.badlogic.gdx.controllers.Controller;
import com.badlogic.gdx.controllers.ControllerListener;
import com.badlogic.gdx.controllers.ControllerMapping;
import com.badlogic.gdx.controllers.ControllerPowerLevel;
import com.badlogic.gdx.utils.Array;

/** The USB game controller (DualSense etc. on hid-generic, codes from luxpad's map) as one
 *  gdx-controllers Controller. ls_input.c sends logical buttons (luxspd.h PB_*) and axes
 *  (-1..1); SPD's own controller support (ControllerHandler) does the rest: left stick walks,
 *  right stick moves its pointer, R2 clicks, and so on. PS (system panel) and the touchpad
 *  (legend) never get here. */
public final class LuxControllers {
	/* logical buttons = luxspd.h PB_* */
	public static final int CROSS = 0, CIRCLE = 1, SQUARE = 2, TRIANGLE = 3, L1 = 4, R1 = 5, L2 = 6, R2 = 7,
			OPTIONS = 8, CREATE = 9, L3 = 12, R3 = 13, DUP = 14, DDOWN = 15, DLEFT = 16, DRIGHT = 17, NBUTTON = 18;
	public static final int AXIS_LX = 0, AXIS_LY = 1, AXIS_RX = 2, AXIS_RY = 3, NAXIS = 4;

	private static final Array<ControllerListener> listeners = new Array<>();
	private static final Pad pad = new Pad();

	private LuxControllers() { }

	/* Keep this state outside emu.lux: TeaVM remaps classes in that package when substituting
	 * Controllers, while LuxInput references its provider directly. Both must use this pad. */
	public static Controller current() { return pad.connected ? pad : null; }
	public static Array<ControllerListener> listeners() { return listeners; }

	public static void connected(boolean on, int id) {
		if (on == pad.connected) return;
		// Send neutral input while listeners can still query the departing controller.
		if (!on) releaseAll();
		pad.connected = on;
		for (int i = 0; i < listeners.size; i++) {
			if (on) listeners.get(i).connected(pad); else listeners.get(i).disconnected(pad);
		}
	}

	public static void button(int b, boolean down) {
		if (b < 0 || b >= NBUTTON || pad.buttons[b] == down) return;
		if (!pad.connected) connected(true, 0);
		pad.buttons[b] = down;
		for (int i = 0; i < listeners.size; i++) {
			if (down) listeners.get(i).buttonDown(pad, b); else listeners.get(i).buttonUp(pad, b);
		}
	}

	public static void axis(int a, float v) {
		if (a < 0 || a >= NAXIS || pad.axes[a] == v) return;
		if (!pad.connected) connected(true, 0);
		pad.axes[a] = v;
		for (int i = 0; i < listeners.size; i++) listeners.get(i).axisMoved(pad, a, v);
	}

	public static void releaseAll() {
		for (int b = 0; b < NBUTTON; b++) if (pad.buttons[b]) button(b, false);
		for (int a = 0; a < NAXIS; a++) if (pad.axes[a] != 0) axis(a, 0);
	}

	static final class Mapping extends ControllerMapping {
		Mapping() {
			super(AXIS_LX, AXIS_LY, AXIS_RX, AXIS_RY, CROSS, CIRCLE, SQUARE, TRIANGLE, CREATE, OPTIONS,
					L1, L2, R1, R2, L3, R3, DUP, DDOWN, DLEFT, DRIGHT);
		}
	}

	static final class Pad implements Controller {
		boolean connected;
		final boolean[] buttons = new boolean[NBUTTON];
		final float[] axes = new float[NAXIS];
		private final ControllerMapping mapping = new Mapping();
		@Override public boolean getButton(int b) { return b >= 0 && b < NBUTTON && buttons[b]; }
		@Override public float getAxis(int a) { return a >= 0 && a < NAXIS ? axes[a] : 0; }
		@Override public String getName() { return "PS5 Controller (luxspd)"; }
		@Override public String getUniqueId() { return "luxspd-pad-0"; }
		@Override public int getMinButtonIndex() { return 0; }
		@Override public int getMaxButtonIndex() { return NBUTTON - 1; }
		@Override public int getAxisCount() { return NAXIS; }
		@Override public boolean isConnected() { return connected; }
		@Override public boolean canVibrate() { return false; }
		@Override public boolean isVibrating() { return false; }
		@Override public void startVibration(int duration, float strength) { }
		@Override public void cancelVibration() { }
		@Override public boolean supportsPlayerIndex() { return false; }
		@Override public int getPlayerIndex() { return PLAYER_IDX_UNSET; }
		@Override public void setPlayerIndex(int index) { }
		@Override public ControllerMapping getMapping() { return mapping; }
		@Override public ControllerPowerLevel getPowerLevel() { return ControllerPowerLevel.POWER_UNKNOWN; }
		@Override public void addListener(ControllerListener listener) { }
		@Override public void removeListener(ControllerListener listener) { }
	}
}
