package com.watabou.noosa;

import com.watabou.utils.Point;

import java.util.ArrayList;

/** luxspd (not part of SPD): lives in Noosa's package to read Group.members, so the remote's
 *  pointer can jump between the clickable areas on screen (buttons of the topmost window, or of
 *  the scene when no window is open). Rectangles are in screen pixels: x, y, w, h. */
public final class LuxSceneWalk {
	private LuxSceneWalk() { }

	/** clickable areas of g (recursively), skipping inactive or invisible groups and areas that
	 *  cover more than maxArea pixels (full-screen input blockers of windows) */
	public static void hotspots(Group g, ArrayList<int[]> out, int maxArea) {
		hotspotsCam(g, out, maxArea, false);
	}

	/** clickable HUD areas of GameScene (everything drawn on UI cameras, skipping Camera.main map) */
	public static void hudHotspots(Group g, ArrayList<int[]> out, int maxArea) {
		hotspotsCam(g, out, maxArea, true);
	}

	private static void hotspotsCam(Group g, ArrayList<int[]> out, int maxArea, boolean hudOnly) {
		if (g == null || !g.exists || !g.active) return;
		if (!g.visible && !(g instanceof Scene)) return;
		ArrayList<Gizmo> m = g.members;
		for (int i = 0; i < m.size(); i++) {
			Gizmo c = m.get(i);
			if (c == null || !c.exists || !c.active) continue;
			if (c instanceof PointerArea) {
				PointerArea a = (PointerArea) c;
				Visual t = a.target != null ? a.target : a;
				if (t != a && !t.visible) continue;
				Camera cam = t.camera();
				if (cam == null) continue;
				if (hudOnly && cam == Camera.main) continue;
				Point p0 = cam.cameraToScreen(t.x, t.y);
				Point p1 = cam.cameraToScreen(t.x + t.width(), t.y + t.height());
				int w = p1.x - p0.x, h = p1.y - p0.y;
				if (w <= 1 || h <= 1 || w * h > maxArea) continue;
				out.add(new int[] { p0.x, p0.y, w, h });
			} else if (c instanceof Group) {
				hotspotsCam((Group) c, out, maxArea, hudOnly);
			}
		}
	}

	/** the last direct child of the scene that is an instance of cls (the topmost window) */
	public static Group topmost(Group scene, Class<?> cls) {
		if (scene == null) return null;
		ArrayList<Gizmo> m = scene.members;
		for (int i = m.size() - 1; i >= 0; i--) {
			Gizmo c = m.get(i);
			if (c != null && c.exists && c.active && cls.isInstance(c)) return (Group) c;
		}
		return null;
	}
}
