package com.luxmips.spd;

import com.badlogic.gdx.Gdx;
import com.badlogic.gdx.Input.Keys;
import com.badlogic.gdx.InputAdapter;
import com.badlogic.gdx.controllers.Controller;
import com.badlogic.gdx.controllers.ControllerAdapter;
import com.badlogic.gdx.controllers.ControllerListener;
import com.badlogic.gdx.controllers.ControllerManager;
import com.badlogic.gdx.controllers.Controllers;
import com.badlogic.gdx.utils.Array;
import com.luxmips.spd.gen.LuxApplicationBase;
import com.shatteredpixel.shatteredpixeldungeon.Dungeon;
import com.shatteredpixel.shatteredpixeldungeon.SPDAction;
import com.shatteredpixel.shatteredpixeldungeon.actors.hero.Hero;
import com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene;
import com.watabou.input.ControllerHandler;
import com.watabou.input.GameAction;
import com.watabou.input.InputHandler;
import com.watabou.input.KeyBindings;
import com.watabou.input.KeyEvent;
import com.watabou.input.PointerEvent;
import com.watabou.noosa.Game;

import java.util.ArrayList;
import java.util.List;

import static com.luxmips.spd.LuxInput.*;
import static com.shatteredpixel.shatteredpixeldungeon.SPDAction.*;

/** Run with gradle :lux:checkPadControls. Input ids are the PB_* wire values in luxspd.h. */
public class PadControlsTest {
	// On the JVM use gdx's manager hook to expose the same provider TeaVM substitutes in the game.
	public static class Manager implements ControllerManager {
		public Array<Controller> getControllers() { return emu.lux.com.badlogic.gdx.controllers.Controllers.getControllers(); }
		public Controller getCurrentController() { return emu.lux.com.badlogic.gdx.controllers.Controllers.getCurrent(); }
		public void addListener(ControllerListener l) { emu.lux.com.badlogic.gdx.controllers.Controllers.addListener(l); }
		public void removeListener(ControllerListener l) { emu.lux.com.badlogic.gdx.controllers.Controllers.removeListener(l); }
		public void clearListeners() { emu.lux.com.badlogic.gdx.controllers.Controllers.clearListeners(); }
		public Array<ControllerListener> getListeners() { return emu.lux.com.badlogic.gdx.controllers.Controllers.getListeners(); }
	}

	private static final LuxInput input = new LuxInput();
	private static final List<String> keys = new ArrayList<>(), touches = new ArrayList<>(), lifecycle = new ArrayList<>();

	private static final class TestGame extends Game {
		TestGame() { super(null, null); }
		void dungeon() { scene = new GameScene(); Dungeon.hero = new Hero(); }
		void menu() { scene = null; }
	}

	private static void check(boolean ok, String message) {
		if (!ok) throw new AssertionError(message);
	}

	private static void expect(List<String> actual, String... expected) {
		check(actual.equals(List.of(expected)), "expected " + List.of(expected) + ", got " + actual);
		actual.clear();
	}

	private static void connection(boolean on) { input.dispatch(EV_PAD_CONNECT, 0, on ? 1 : 0, 0); }
	private static void button(int id, boolean down) { input.dispatch(EV_PAD_BUTTON, id, down ? 1 : 0, 0); }
	private static void axis(int id, int value) { input.dispatch(EV_PAD_AXIS, id, value, 0); }

	private record Binding(int button, int key, GameAction action) {}
	private static final Binding[] bindings = {
			new Binding(0, Keys.BUTTON_A, TAG_ATTACK), new Binding(1, Keys.BUTTON_B, EXAMINE),
			new Binding(2, Keys.BUTTON_X, QUICKSLOT_SELECTOR), new Binding(3, Keys.BUTTON_Y, INVENTORY_SELECTOR),
			new Binding(4, Keys.BUTTON_L1, ZOOM_OUT), new Binding(5, Keys.BUTTON_R1, ZOOM_IN),
			new Binding(6, Keys.BUTTON_L2, RIGHT_CLICK), new Binding(7, Keys.BUTTON_R2, LEFT_CLICK),
			new Binding(8, Keys.BUTTON_START, BACK), new Binding(9, Keys.BUTTON_SELECT, JOURNAL),
			new Binding(12, Keys.BUTTON_THUMBL, WAIT_OR_PICKUP), new Binding(13, Keys.BUTTON_THUMBR, LEFT_CLICK),
			new Binding(14, Keys.DPAD_UP + 1000, TAG_ACTION), new Binding(15, Keys.DPAD_DOWN + 1000, TAG_RESUME),
			new Binding(16, Keys.DPAD_LEFT + 1000, TAG_LOOT), new Binding(17, Keys.DPAD_RIGHT + 1000, CYCLE)
	};

	private static void expectClicks(GameAction action) {
		if (action == LEFT_CLICK || action == RIGHT_CLICK) {
			int b = action == LEFT_CLICK ? PointerEvent.LEFT : PointerEvent.RIGHT;
			expect(touches, "+" + b, "-" + b);
		} else expect(touches);
	}

	private static void mapping(Controller pad) {
		for (Binding b : bindings) {
			check(ControllerHandler.buttonToKey(pad, b.button) == b.key, "buttonToKey " + b);
			check(SPDAction.getControllerDefaults().get(b.key) == b.action, "default " + b);
			LuxControllers.button(b.button, true);
			check(pad.getButton(b.button), "pressed " + b);
			LuxControllers.button(b.button, true);
			LuxControllers.button(b.button, false);
			LuxControllers.button(b.button, false);
			check(!pad.getButton(b.button), "released " + b);
			KeyEvent.processKeyEvents();
			expect(keys, "+" + b.key, "-" + b.key);
			expectClicks(b.action);
		}
		check(ControllerHandler.buttonToKey(pad, 10) == Keys.UNKNOWN, "PS is handled in C");
		check(ControllerHandler.buttonToKey(pad, 11) == Keys.UNKNOWN, "Touch is handled in C");
		check(pad.getAxisCount() == 4, "only the four stick axes reach Java");
	}

	private static void dungeon(TestGame game, Controller pad) {
		game.dungeon();
		check(LuxRemote.dungeon(), "dungeon routing");
		int[] arrows = {Keys.UP, Keys.DOWN, Keys.LEFT, Keys.RIGHT};
		for (Binding b : bindings) {
			button(b.button, true);
			button(b.button, false);
			KeyEvent.processKeyEvents();
			int key = b.button >= 14 ? arrows[b.button - 14] : b.key;
			expect(keys, "+" + key, "-" + key);
			expectClicks(b.action);
		}
		ControllerHandler.setControllerPointer(true);
		button(0, true); button(0, false);
		expectClicks(LEFT_CLICK);
		button(2, true); button(2, false);
		expectClicks(RIGHT_CLICK);
		button(1, true); button(1, false);
		check(!ControllerHandler.controllerPointerActive(), "Circle dismisses the dungeon pointer");
		KeyEvent.processKeyEvents();
		expect(keys);
		axis(0, 250); axis(1, -500); axis(2, 750); axis(3, -1000);
		check(ControllerHandler.leftStickPosition.x == .25f && ControllerHandler.leftStickPosition.y == -.5f
				&& ControllerHandler.rightStickPosition.x == .75f && ControllerHandler.rightStickPosition.y == -1, "stick order/sign");
		input.dispatch(EV_KEY, 103, 1, 0); // keyboard Up and pad Up share a key
		button(14, true);
		button(17, true);
		button(7, true);
		connection(false);
		connection(false);
		check(input.isKeyPressed(Keys.UP) && !input.isKeyPressed(Keys.RIGHT), "unplug releases only pad walking keys");
		input.dispatch(EV_KEY, 103, 0, 0);
		KeyEvent.processKeyEvents();
		expect(keys, "+" + Keys.UP, "+" + Keys.RIGHT, "+" + Keys.BUTTON_R2,
				"-" + Keys.RIGHT, "-" + Keys.BUTTON_R2, "-" + Keys.UP);
		expectClicks(LEFT_CLICK);
		for (int a = 0; a < 4; a++) check(pad.getAxis(a) == 0, "unplug clears axis " + a);
		check(ControllerHandler.leftStickPosition.x == 0 && ControllerHandler.leftStickPosition.y == 0
				&& ControllerHandler.rightStickPosition.x == 0 && ControllerHandler.rightStickPosition.y == 0, "SPD sticks still held");
		check(!pad.getButton(7), "unplug clears R2");
		expect(lifecycle, "connect", "disconnect");

		// Axis-only and idle unplug also leave the registry empty and allow the next real plug.
		connection(true);
		axis(3, 500);
		connection(false);
		connection(true);
		connection(false);
		expect(lifecycle, "connect", "disconnect", "connect", "disconnect");
	}

	private static void menu(TestGame game) {
		game.menu();
		connection(true);
		button(1, true); button(8, true); button(1, false);
		check(input.isKeyPressed(Keys.ESCAPE), "Options still holds Esc after Circle released");
		button(0, true);
		button(17, true);
		float x = ControllerHandler.getControllerPointerPos().x;
		axis(0, 1000); button(17, false); button(17, true);
		check(ControllerHandler.getControllerPointerPos().x == x, "held stick still owns right");
		connection(false);
		check(!input.isKeyPressed(Keys.ESCAPE), "unplug releases menu back");
		KeyEvent.processKeyEvents();
		expect(keys, "+" + Keys.ESCAPE, "-" + Keys.ESCAPE);
		expectClicks(LEFT_CLICK);
		connection(true);
		button(17, true);
		check(ControllerHandler.getControllerPointerPos().x > x, "fresh D-pad press after unplug");
		button(17, false);
		button(2, true); button(2, false);
		expectClicks(RIGHT_CLICK);
		connection(false);
		expect(lifecycle, "connect", "disconnect", "connect", "disconnect");
	}

	public static void main(String[] args) {
		Gdx.app = new LuxApplicationBase() { @Override public ApplicationType getType() { return ApplicationType.Desktop; } };
		Gdx.input = input;
		Controllers.preferredManager = Manager.class.getName();
		TestGame game = new TestGame();
		Game.width = 640;
		Game.height = 360;
		Game.inputHandler = new InputHandler(input);
		Game.inputHandler.addInputProcessor(new InputAdapter() {
			@Override public boolean touchDown(int x, int y, int id, int b) { return touch(id, b, "+"); }
			@Override public boolean touchUp(int x, int y, int id, int b) { return touch(id, b, "-"); }
			private boolean touch(int id, int b, String edge) {
				check(id == ControllerHandler.CONTROLLER_POINTER_ID, "controller pointer id " + id);
				touches.add(edge + b);
				return false;
			}
		});
		KeyBindings.setAllBindings(SPDAction.getDefaults());
		KeyBindings.setAllControllerBindings(SPDAction.getControllerDefaults());
		KeyBindings.bindingKey = true; // observe click key codes as well as the emulated pointer events
		KeyEvent.addKeyListener(k -> keys.add((k.pressed ? "+" : "-") + k.code));
		Controllers.addListener(new ControllerHandler());
		Controllers.addListener(new ControllerAdapter() {
			@Override public void connected(Controller pad) {
				lifecycle.add("connect");
				check(pad.isConnected() && Controllers.getCurrent() == pad && Controllers.getControllers().size == 1, "connected registry");
			}
			@Override public boolean buttonUp(Controller pad, int b) {
				check(pad == Controllers.getCurrent() && pad.isConnected() && !pad.getButton(b), "button release " + b);
				return false;
			}
			@Override public boolean axisMoved(Controller pad, int axis, float value) {
				check(pad == Controllers.getCurrent() && pad.isConnected() && pad.getAxis(axis) == value, "axis event " + axis);
				return false;
			}
			@Override public void disconnected(Controller pad) {
				lifecycle.add("disconnect");
				check(!pad.isConnected() && !ControllerHandler.isControllerConnected() && Controllers.getControllers().size == 0,
						"disconnected registry " + lifecycle);
			}
		});
		connection(true);
		connection(true);
		Controller pad = Controllers.getCurrent();
		mapping(pad);
		dungeon(game, pad);
		menu(game);
		System.out.println("PASS: 16 mapped button pairs, 2 reserved ids, 4 axes, SPD default actions, dungeon/menu routing, held/idle unplug and replug");
	}
}
