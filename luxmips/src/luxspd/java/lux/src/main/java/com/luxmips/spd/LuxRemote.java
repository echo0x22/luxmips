package com.luxmips.spd;

import com.badlogic.gdx.Input;
import com.shatteredpixel.shatteredpixeldungeon.Dungeon;
import com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene;
import com.shatteredpixel.shatteredpixeldungeon.ui.Window;
import com.watabou.input.ControllerHandler;
import com.watabou.input.PointerEvent;
import com.watabou.input.ScrollEvent;
import com.watabou.noosa.Game;
import com.watabou.noosa.Group;
import com.watabou.noosa.LuxSceneWalk;
import com.watabou.utils.PointF;

import java.util.ArrayList;

/** The VF320 infrared remote in SPD. It sends one key at a time (no chords), so in the dungeon
 *  the D-pad has two modes, switched with INPUT:
 *
 *    key          dungeon, WALK mode            POINTER mode, menus, windows
 *    up/dn/l/r    walk (held: keep walking)     move the pointer: jumps between buttons in
 *                                               menus/windows, one tile per press over the map
 *    OK           wait a turn / pick up         click (tap = SPD's touch)
 *    BACK         game menu / close             close (Esc)
 *    INPUT        WALK <-> POINTER              WALK <-> POINTER (dungeon only)
 *    PLAY         attack the nearest enemy      examine (right click) at the pointer
 *    VOL- / VOL+  zoom out / in                 scroll (lists), zoom over the map
 *    MUTE         inventory                     inventory
 *    MENU (tap)   game menu / close             close
 *    hold MENU 0.7 s, or MENU then INPUT: the LuxMIPS system panel (ls_panel.c, not here)
 *
 *  The pointer is SPD's own controller pointer (ControllerHandler): SPD draws its cursor and
 *  scrolls the map at the edges. Remote codes: RK_* of luxmips/src/luxgame.h (same numbers). */
final class LuxRemote {
	static final int RK_UP = 0, RK_DOWN = 1, RK_LEFT = 2, RK_RIGHT = 3, RK_OK = 4, RK_BACK = 5, RK_MENU = 6,
			RK_INPUT = 7, RK_PLAY = 8, RK_VOLDN = 9, RK_VOLUP = 10, RK_MUTE = 11, RK_N = 12;
	/* contexts for the legend (ls_context) */
	static final int CTX_WALK = 0, CTX_POINTER = 1, CTX_MENU = 2;

	private static final int REPEAT_DELAY_MS = 350, REPEAT_MS = 130, MENU_TAP_MS = 700;

	private final LuxInput in;
	private final boolean[] down = new boolean[RK_N];
	private final long[] since = new long[RK_N], lastRep = new long[RK_N];
	private final int[] sentKey = new int[RK_N];	/* libGDX key this remote key holds down (0 none) */
	private final int[] padDirs = new int[4];
	private boolean pointerMode, okClick, padClickHeld, usedPad;
	private int lastCtx = -1;
	private Group lastTop;

	LuxRemote(LuxInput in) { this.in = in; }

	private static long nowMs() { return LuxNative.nowUs() / 1000L; }

	void reset() {
		for (int r = 0; r < RK_N; r++) {
			if (sentKey[r] != 0) in.key(sentKey[r], false);
			sentKey[r] = 0;
			down[r] = false;
		}
		if (okClick) remoteClick(false);
		lastCtx = -1;
	}

	void padUsed() { usedPad = true; }
	void mouseUsed() { }

	/** dungeon without a window: the D-pad can walk */
	static boolean dungeon() {
		return Game.scene() instanceof GameScene && Dungeon.hero != null && !GameScene.showingWindow();
	}

	private boolean pointerNow() { return !dungeon() || pointerMode; }

	/** Gamepad D-pad / left stick in menus: snaps pointer with repeat while keeping pad legend. */
	void padDir(int r, boolean pressed, int source) {
		if (r < RK_UP || r > RK_RIGHT) return;
		int previous = padDirs[r];
		padDirs[r] = pressed ? previous | source : previous & ~source;
		if (pressed && previous == 0 && !down[r]) {
			since[r] = lastRep[r] = in.getCurrentEventTime() / 1_000_000L;
			pointerStep(r, true);
		}
	}

	void event(int r, int value) {
		if (r < 0 || r >= RK_N || value == 2) return;
		usedPad = false;
		long now = nowMs();
		if (value == 1) {
			if (down[r]) return;
			down[r] = true;
			since[r] = lastRep[r] = now;
			press(r);
		} else {
			if (!down[r]) return;
			down[r] = false;
			release(r, now - since[r]);
		}
	}

	private void hold(int r, int key) {
		if (sentKey[r] != 0) in.key(sentKey[r], false);
		sentKey[r] = key;
		in.key(key, true);
	}

	private void press(int r) {
		boolean ptr = pointerNow();
		switch (r) {
			case RK_UP: case RK_DOWN: case RK_LEFT: case RK_RIGHT:
				if (ptr) pointerStep(r, true);
				else hold(r, r == RK_UP ? Input.Keys.UP : r == RK_DOWN ? Input.Keys.DOWN : r == RK_LEFT ? Input.Keys.LEFT : Input.Keys.RIGHT);
				break;
			case RK_OK:
				if (ptr) remoteClick(true);
				else hold(r, Input.Keys.SPACE);		/* wait or pick up */
				break;
			case RK_BACK:
				if (dungeon() && pointerMode) {
					pointerMode = false;
					ControllerHandler.setControllerPointer(false);
				} else {
					in.tapKey(Input.Keys.ESCAPE);
				}
				break;
			case RK_INPUT:
				if (dungeon()) {
					pointerMode = !pointerMode;
					if (pointerMode) showPointer(true);
					else ControllerHandler.setControllerPointer(false);
				}
				break;
			case RK_PLAY:
				if (ptr) rightClick();
				else in.tapKey(Input.Keys.E);		/* examine / double-tap: search around */
				break;
			case RK_VOLDN: case RK_VOLUP:
				if (dungeon() || !scrollAtPointer(r == RK_VOLDN ? 1 : -1))
					in.tapKey(r == RK_VOLDN ? Input.Keys.MINUS : Input.Keys.EQUALS);
				break;
			case RK_MUTE: in.tapKey(Input.Keys.I); break;
			case RK_MENU: break;				/* acts on release (a hold opens the panel) */
		}
	}

	private void release(int r, long heldMs) {
		if (sentKey[r] != 0) {
			in.key(sentKey[r], false);
			sentKey[r] = 0;
		}
		if (r == RK_OK && okClick) remoteClick(false);
		if (r == RK_MENU && heldMs < MENU_TAP_MS)
			in.tapKey(dungeon() ? Input.Keys.I : Input.Keys.ESCAPE);
	}

	/** every frame: key repeat of the pointer, walking keys released when a window opens */
	void tick() {
		long now = nowMs();
		boolean ptr = pointerNow();
		for (int r = RK_UP; r <= RK_RIGHT; r++) {
			if (!down[r] && padDirs[r] == 0) continue;
			if (ptr && sentKey[r] != 0) {		/* a window opened while walking */
				in.key(sentKey[r], false);
				sentKey[r] = 0;
			}
			if (ptr && now - since[r] >= REPEAT_DELAY_MS && now - lastRep[r] >= REPEAT_MS) {
				lastRep[r] = now;
				pointerStep(r, false);
			}
		}
		int ctx = !ptr ? CTX_WALK : dungeon() ? CTX_POINTER : CTX_MENU;
		Group scene = Game.scene();
		Group top = scene != null ? LuxSceneWalk.topmost(scene, Window.class) : null;
		if (top != lastTop) {
			lastTop = top;
			if (top != null) snapFirst(top);
		}
		if (ctx != lastCtx) {
			lastCtx = ctx;
			if (ptr) {
				showPointer(false);
				if (ctx == CTX_MENU && top == null && scene != null) snapFirst(scene);
			}
		}
		LuxNative.context(ctx, usedPad ? 1 : 0);
	}

	/* ---- pointer ---- */
	private void setPointer(PointF p) {
		p.x = Math.max(0, Math.min(Game.width - 1, p.x));
		p.y = Math.max(0, Math.min(Game.height - 1, p.y));
		/* Sync PointerEvent hover immediately so clicks in the same frame hit the exact spot. */
		PointerEvent.setHoverPos(p);
		ControllerHandler.updateControllerPointer(p, true);
	}

	private void snapFirst(Group root) {
		spots.clear();
		LuxSceneWalk.hotspots(root, spots, Game.width * Game.height / 4);
		if (spots.isEmpty()) return;
		if (!ControllerHandler.controllerPointerActive())
			ControllerHandler.setControllerPointer(true);
		int[] s = spots.get(0);
		setPointer(new PointF(s[0] + s[2] / 2f, s[1] + s[3] / 2f));
	}

	void showPointer(boolean center) {
		if (!ControllerHandler.controllerPointerActive()) {
			ControllerHandler.setControllerPointer(true);
			center = true;
		}
		if (center) {
			PointF p = new PointF(Game.width / 2f, Game.height / 2f);
			if (dungeon() && Dungeon.hero != null && Dungeon.hero.sprite != null) {
				PointF c = Dungeon.hero.sprite.center();
				com.watabou.utils.Point s = Dungeon.hero.sprite.camera().cameraToScreen(c.x, c.y);
				p.set(s.x, s.y);
			}
			setPointer(p);
		}
	}

	void padClick(boolean d) {
		if (padClickHeld == d) return;
		padClickHeld = d;
		if (!okClick) click(d);
	}

	private void remoteClick(boolean d) {
		if (okClick == d) return;
		okClick = d;
		if (!padClickHeld) click(d);
	}

	private void click(boolean d) {
		showPointer(false);
		PointerEvent.setHoverPos(ControllerHandler.getControllerPointerPos());
		Game.inputHandler.emulateTouch(ControllerHandler.CONTROLLER_POINTER_ID, PointerEvent.LEFT, d);
	}

	void rightClick() {
		showPointer(false);
		PointerEvent.setHoverPos(ControllerHandler.getControllerPointerPos());
		Game.inputHandler.emulateTouch(ControllerHandler.CONTROLLER_POINTER_ID, PointerEvent.RIGHT, true);
		Game.inputHandler.emulateTouch(ControllerHandler.CONTROLLER_POINTER_ID, PointerEvent.RIGHT, false);
	}

	private boolean scrollAtPointer(int amount) {
		if (!ControllerHandler.controllerPointerActive()) return false;
		ScrollEvent.addScrollEvent(new ScrollEvent(ControllerHandler.getControllerPointerPos(), amount));
		return true;
	}

	/** one D-pad step: in menus/windows snaps between buttons; in dungeon POINTER mode snaps
	 *  to HUD buttons (Book/Journal, Hero, Inventory, Search, Quickslots) when on/reaching HUD,
	 *  otherwise steps one tile over the map */
	void pointerStep(int r, boolean first) {
		showPointer(false);
		PointF p = ControllerHandler.getControllerPointerPos();
		int dx = r == RK_LEFT ? -1 : r == RK_RIGHT ? 1 : 0, dy = r == RK_UP ? -1 : r == RK_DOWN ? 1 : 0;
		if (dungeon()) {
			boolean onHud = isOverHud(p);
			if (onHud && snapHud(p, dx, dy)) {
				setPointer(p);
				return;
			}
			float step = 16 * (com.watabou.noosa.Camera.main != null ? com.watabou.noosa.Camera.main.zoom : 2);
			float nx = p.x + dx * step, ny = p.y + dy * step;
			if (!onHud && (ny < 44 || ny > Game.height - 48 || nx > Game.width - 140 || nx < 36)) {
				if (snapHud(p, dx, dy)) {
					setPointer(p);
					return;
				}
			}
			p.x = nx;
			p.y = ny;
		} else if (!snap(p, dx, dy)) {
			p.x += dx * 12;
			p.y += dy * 12;
		}
		setPointer(p);
	}

	private final ArrayList<int[]> spots = new ArrayList<>();

	private boolean isOverHud(PointF p) {
		spots.clear();
		LuxSceneWalk.hudHotspots(Game.scene(), spots, Game.width * Game.height / 4);
		for (int[] s : spots)
			if (p.x >= s[0] - 4 && p.x <= s[0] + s[2] + 4 && p.y >= s[1] - 4 && p.y <= s[1] + s[3] + 4)
				return true;
		return false;
	}

	private boolean snapHud(PointF p, int dx, int dy) {
		spots.clear();
		LuxSceneWalk.hudHotspots(Game.scene(), spots, Game.width * Game.height / 4);
		return snapInList(p, dx, dy);
	}

	private boolean snap(PointF p, int dx, int dy) {
		spots.clear();
		Group scene = Game.scene();
		Group top = LuxSceneWalk.topmost(scene, Window.class);
		LuxSceneWalk.hotspots(top != null ? top : scene, spots, Game.width * Game.height / 4);
		return snapInList(p, dx, dy);
	}

	private boolean snapInList(PointF p, int dx, int dy) {
		float best = Float.MAX_VALUE, bx = 0, by = 0;
		for (int[] s : spots) {
			float cx = s[0] + s[2] / 2f, cy = s[1] + s[3] / 2f;
			float along = (cx - p.x) * dx + (cy - p.y) * dy;
			float across = Math.abs((cx - p.x) * dy) + Math.abs((cy - p.y) * dx);
			/* inside the area we stand on, or behind us: not a target */
			if (along <= 3 || (p.x >= s[0] && p.x < s[0] + s[2] && p.y >= s[1] && p.y < s[1] + s[3] && along < Math.max(s[2], s[3]) / 2f))
				continue;
			float score = along + 2.5f * across;
			if (score < best) { best = score; bx = cx; by = cy; }
		}
		if (best == Float.MAX_VALUE) return false;
		p.set(bx, by);
		return true;
	}
}
