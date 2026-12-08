package emu.lux.com.badlogic.gdx.controllers;

import com.badlogic.gdx.controllers.Controller;
import com.badlogic.gdx.controllers.ControllerListener;
import com.badlogic.gdx.utils.Array;
import com.luxmips.spd.LuxControllers;

/** gdx-controllers' Controllers for luxspd (TeaVM substitutes it for the original, see
 *  LuxSubstitutionPolicy): the one USB controller that ls_input.c reads through evdev. */
public class Controllers {
	public static String preferredManager;

	public static Array<Controller> getControllers() {
		Array<Controller> a = new Array<>();
		Controller current = getCurrent();
		if (current != null) a.add(current);
		return a;
	}

	public static Controller getCurrent() { return LuxControllers.current(); }
	public static void addListener(ControllerListener l) { LuxControllers.listeners().add(l); }
	public static void removeListener(ControllerListener l) { LuxControllers.listeners().removeValue(l, true); }
	public static void clearListeners() { LuxControllers.listeners().clear(); }
	public static Array<ControllerListener> getListeners() { return LuxControllers.listeners(); }
}
