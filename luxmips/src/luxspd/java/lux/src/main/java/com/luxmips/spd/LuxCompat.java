package com.luxmips.spd;

/** Replacements for JDK methods that TeaVM's C target does not have; calls are redirected here
 *  at compile time by teavm.LuxPlugin. */
public final class LuxCompat {
	private LuxCompat() { }

	/** one CPU for Linux (the 24KE coprocessor is not a Linux CPU) */
	public static int availableProcessors(Runtime r) { return 1; }

	public static void exit(int code) { LuxNative.exit(code); }

	/** GameScene.destroy()'s wait for the actor thread (see teavm.LuxPlugin): LuxApplication
	 *  already waited before the scene switch, so here it is only checked */
	public static boolean actorThreadIdle(com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene s, int ms, boolean interrupt) {
		return !com.shatteredpixel.shatteredpixeldungeon.actors.Actor.processing();
	}

	/** green threads have no priorities */
	public static void setPriority(Thread t, int priority) { }
}
