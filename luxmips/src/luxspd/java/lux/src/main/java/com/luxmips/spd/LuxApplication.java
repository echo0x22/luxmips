package com.luxmips.spd;

import com.badlogic.gdx.Application;
import com.badlogic.gdx.ApplicationListener;
import com.badlogic.gdx.Audio;
import com.badlogic.gdx.Files;
import com.badlogic.gdx.Gdx;
import com.badlogic.gdx.Graphics;
import com.badlogic.gdx.Input;
import com.badlogic.gdx.LifecycleListener;
import com.badlogic.gdx.Net;
import com.badlogic.gdx.Preferences;
import com.badlogic.gdx.utils.Clipboard;
import com.luxmips.spd.gen.LuxApplicationBase;

import java.util.ArrayList;

/** The game loop. One frame: input -> posted runnables -> the game's update and draw (into the
 *  software renderer) -> present (convert/copy to the framebuffer, legend) -> sleep until the
 *  next frame. TeaVM's threads are green threads on this one CPU: SPD's actor thread (monsters'
 *  turns) and level generation run while this loop sleeps or waits on a monitor. */
public final class LuxApplication extends LuxApplicationBase {
	final LuxGraphics graphics = new LuxGraphics();
	final LuxInput input = new LuxInput();
	final LuxAudio audio = new LuxAudio();
	final LuxFiles files = new LuxFiles();
	private final ApplicationListener listener;
	private final ArrayList<Runnable> runnables = new ArrayList<>(), running = new ArrayList<>();
	private final ArrayList<LifecycleListener> lifecycle = new ArrayList<>();
	private boolean exitRequested;
	private int logLevel = LOG_INFO;
	private final int frameUs;
	LuxBench bench;
	/* Collections at moments when a pause does not show (LUXSPD_IDLEGC=0: off). TeaVM's collector
	 * stops the game for 40-80 ms (young) or 250 ms and more (full) on this CPU and runs when the
	 * heap is full, which while walking is every 10-15 s, in the middle of the movement. The game
	 * is turn based: the player stops all the time. So: a young collection as soon as nothing has
	 * been pressed for idleGcMs and the hero waits for a command, once more than a part of the heap
	 * has been used up again; and a full one in the first frame of a new scene (still faded out). */
	private final boolean idleGc = LuxLauncher.envInt("LUXSPD_IDLEGC", 1) != 0;
	private final int idleGcMs = LuxLauncher.envInt("LUXSPD_IDLEGC_MS", 350);
	private final int idleGcPercent = LuxLauncher.envInt("LUXSPD_IDLEGC_PERCENT", 25);
	private long heapAfterGc, lastGcUs;
	private Object gcScene;

	public LuxApplication(ApplicationListener listener) {
		this.listener = listener;
		int fps = LuxLauncher.envInt("LUXSPD_FPS", 30);
		frameUs = 1_000_000 / Math.max(1, Math.min(fps, 120));
		Gdx.app = this;
		Gdx.graphics = graphics;
		Gdx.gl = Gdx.gl20 = graphics.gl;
		Gdx.input = input;
		Gdx.audio = audio;
		Gdx.files = files;
	}

	public void run() {
		int w = LuxNative.width(), h = LuxNative.height();
		graphics.setSize(w, h);
		input.setSize(w, h);
		LuxNative.viewport(0, 0, w, h);
		listener.create();
		listener.resize(w, h);
		System.err.println("luxspd: game created, " + w + "x" + h + ", frame budget " + frameUs / 1000 + " ms");
		while (!exitRequested) {
			long start = LuxNative.nowUs();
			input.poll();
			if (input.quitRequested) break;
			if (input.panelWasOpen) {			/* frozen meanwhile: do not catch up */
				input.panelWasOpen = false;
				graphics.restartClock();
			}
			graphics.tick();
			synchronized (runnables) {
				running.addAll(runnables);
				runnables.clear();
			}
			for (int i = 0; i < running.size(); i++) running.get(i).run();
			running.clear();
			audio.update();
			/* a scene switch is due in this frame: let SPD's actor thread finish its turn first
			 * (GameScene.destroy() would wait for it; see teavm.LuxPlugin) */
			if (com.watabou.noosa.Game.switchingScene()
					&& com.watabou.noosa.Game.scene() instanceof com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene)
				((com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene) com.watabou.noosa.Game.scene()).waitForActorThread(4500, true);
			if (bench != null) bench.beforeFrame();
			if (com.watabou.noosa.Game.platform instanceof LuxPlatformSupport)
				((LuxPlatformSupport) com.watabou.noosa.Game.platform).markFontPages();
			LuxNative.benchMark(0);
			listener.render();
			LuxNative.benchMark(2);
			LuxNative.present();
			LuxNative.benchMark(3);
			if (bench != null && bench.afterFrame()) break;
			if (idleGc) collectWhenIdle();
			/* on the projector the display says when the next frame is due (ls_display.c: every
			 * second refresh of the panel); elsewhere the frame budget does */
			long left = LuxNative.idleMs();
			if (left <= 0) left = (frameUs - (LuxNative.nowUs() - start)) / 1000;
			try {
				/* always give the other green threads a moment (SPD's actor thread) */
				Thread.sleep(left > 1 ? left : 1);
			} catch (InterruptedException e) {
				break;
			}
		}
		System.err.println("luxspd: leaving (saving)");
		/* SPD's actor thread finishes its turn first (GameScene.destroy() checks; teavm.LuxPlugin) */
		if (com.watabou.noosa.Game.scene() instanceof com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene)
			((com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene) com.watabou.noosa.Game.scene()).waitForActorThread(4500, true);
		for (LifecycleListener l : lifecycle) l.pause();
		listener.pause();
		for (LifecycleListener l : lifecycle) l.dispose();
		listener.dispose();
		LuxNative.shutdown();
	}

	private void collectWhenIdle() {
		Runtime rt = Runtime.getRuntime();
		long now = LuxNative.nowUs(), used = rt.totalMemory() - rt.freeMemory();
		Object scene = com.watabou.noosa.Game.scene();
		if (used < heapAfterGc) heapAfterGc = used;		/* the collector ran by itself */
		if (scene != gcScene && !com.watabou.noosa.Game.switchingScene()) {
			gcScene = scene;
			System.gc();
		} else if (now - lastGcUs > 2_000_000L && now - input.lastEventUs > idleGcMs * 1000L
				&& used - heapAfterGc > rt.totalMemory() * idleGcPercent / 100
				&& (!(scene instanceof com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene)
					|| (com.shatteredpixel.shatteredpixeldungeon.Dungeon.hero != null
						&& com.shatteredpixel.shatteredpixeldungeon.Dungeon.hero.ready))) {
			LuxNative.gcYoung();
		} else {
			return;
		}
		lastGcUs = LuxNative.nowUs();
		heapAfterGc = rt.totalMemory() - rt.freeMemory();
	}

	@Override public ApplicationListener getApplicationListener() { return listener; }
	@Override public Graphics getGraphics() { return graphics; }
	@Override public Audio getAudio() { return audio; }
	@Override public Input getInput() { return input; }
	@Override public Files getFiles() { return files; }
	@Override public Net getNet() { return null; }
	@Override public Application.ApplicationType getType() { return Application.ApplicationType.Desktop; }
	@Override public int getVersion() { return 0; }
	@Override public long getJavaHeap() { return Runtime.getRuntime().totalMemory() - Runtime.getRuntime().freeMemory(); }
	@Override public long getNativeHeap() { return LuxNative.cHeapKb() * 1024L; }
	@Override public Preferences getPreferences(String name) {
		return new LuxPreferences(files.absolute(LuxLauncher.dataDir + name));
	}
	@Override public Clipboard getClipboard() {
		return new Clipboard() {
			String s = "";
			@Override public boolean hasContents() { return !s.isEmpty(); }
			@Override public String getContents() { return s; }
			@Override public void setContents(String c) { s = c == null ? "" : c; }
		};
	}
	@Override public void postRunnable(Runnable r) { synchronized (runnables) { runnables.add(r); } }
	@Override public void exit() { exitRequested = true; }
	@Override public void addLifecycleListener(LifecycleListener l) { lifecycle.add(l); }
	@Override public void removeLifecycleListener(LifecycleListener l) { lifecycle.remove(l); }
	@Override public void setLogLevel(int level) { logLevel = level; }
	@Override public int getLogLevel() { return logLevel; }
	@Override public void log(String tag, String message) { if (logLevel >= LOG_INFO) System.err.println("[" + tag + "] " + message); }
	@Override public void log(String tag, String message, Throwable t) { log(tag, message); t.printStackTrace(); }
	@Override public void error(String tag, String message) { if (logLevel >= LOG_ERROR) System.err.println("[" + tag + "] ERROR " + message); }
	@Override public void error(String tag, String message, Throwable t) { error(tag, message); t.printStackTrace(); }
	@Override public void debug(String tag, String message) { if (logLevel >= LOG_DEBUG) System.err.println("[" + tag + "] " + message); }
	@Override public void debug(String tag, String message, Throwable t) { debug(tag, message); }
}
