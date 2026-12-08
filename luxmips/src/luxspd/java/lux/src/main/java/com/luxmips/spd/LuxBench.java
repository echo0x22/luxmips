package com.luxmips.spd;

import com.shatteredpixel.shatteredpixeldungeon.Dungeon;
import com.shatteredpixel.shatteredpixeldungeon.GamesInProgress;
import com.shatteredpixel.shatteredpixeldungeon.actors.hero.HeroClass;
import com.shatteredpixel.shatteredpixeldungeon.levels.features.LevelTransition;
import com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene;
import com.shatteredpixel.shatteredpixeldungeon.scenes.InterlevelScene;
import com.shatteredpixel.shatteredpixeldungeon.ui.ActionIndicator;
import com.watabou.noosa.Game;
import com.watabou.utils.PathFinder;
import com.watabou.utils.Random;
import org.teavm.interop.Address;

import java.io.BufferedReader;
import java.io.FileReader;
import java.util.ArrayList;

/** LUXSPD_BENCH=<script>: drives the game and measures it (the same script language as the
 *  laptop probe, ../probe). Lines, one action at a time:
 *    wait N | newgame CLASS | continue | walk N | fight N | descend | gc | shot NAME | quit
 *    mark NAME        (prints the frame statistics since the last mark: ls_frames.c)
 *    think MS         (walk/fight: wait this long after the hero stopped before the next command,
 *                      as a player does; 0, the default, walks on at once)
 *    N is a number of frames, or seconds when written like 20s; fight = walk, but go for
 *    every enemy in sight (the hero is healed: the fight scenes must not end the game)
 *    remote KEY [MS]  (UP DOWN LEFT RIGHT OK BACK MENU INPUT PLAY VOLDN VOLUP MUTE: press, release after MS)
 *    seed N           (Random seed for the walk choices)
 *    load SLOT        (continue the saved game in SLOT as the start screen does; first SPD's own
 *                      loader reads its files: "BENCH load SLOT ok ..." or "BENCH load SLOT FAILED
 *                      ..." and quit; follow with `continue`)
 *  Every second: frames, time per frame split into update+draw (the game) and present (our
 *  copy to the framebuffer), the slowest frame, heap and RSS. At the end: totals per scene. */
final class LuxBench {
	private final LuxApplication app;
	private final ArrayList<String[]> script = new ArrayList<>();
	private int step, stepFrames;
	private long stepStartUs, readySinceUs;
	private int thinkMs;
	static long drawnUs;		/* set when the game's draw() ends (LuxLauncher) */
	private long frameStart, secStart, gameUs, presentUs, worstUs, frames, drawUs, totalDrawUs;
	private long totalFrames, totalGameUs, totalPresentUs, totalWallUs, benchStart;
	private int releaseRemote = -1;
	private long releaseAt;
	private java.util.Random rnd = new java.util.Random(20261116);

	LuxBench(LuxApplication app, String path) {
		this.app = app;
		try (BufferedReader r = new BufferedReader(new FileReader(path))) {
			String l;
			while ((l = r.readLine()) != null) {
				l = l.trim();
				if (!l.isEmpty() && !l.startsWith("#")) script.add(l.split("\\s+"));
			}
		} catch (Exception e) {
			System.err.println("luxspd: bench script " + path + ": " + e);
		}
		System.err.println("luxspd: BENCH script " + path + ", " + script.size() + " steps");
	}

	private static String sceneName() {
		return Game.scene() == null ? "-" : Game.scene().getClass().getSimpleName();
	}

	void beforeFrame() {
		frameStart = LuxNative.nowUs();
		if (benchStart == 0) benchStart = secStart = frameStart;
	}

	/** returns true when the script says quit */
	boolean afterFrame() {
		long now = LuxNative.nowUs();
		long total = now - frameStart;
		frames++;
		totalFrames++;
		totalWallUs = now - benchStart;
		/* ls_present is the last part of the frame; LuxNative.benchMark brackets it in C */
		long present = lastPresentUs();
		presentUs += present;
		gameUs += total - present;
		if (drawnUs > frameStart) { drawUs += drawnUs - frameStart; totalDrawUs += drawnUs - frameStart; }
		totalPresentUs += present;
		totalGameUs += total - present;
		worstUs = Math.max(worstUs, total);
		if (now - secStart >= 1_000_000L) {
			Runtime rt = Runtime.getRuntime();
			System.err.println("luxspd: BENCH " + pad(sceneName(), 16) + " fps " + frames
					+ " | game " + ms(gameUs / frames) + " (draw " + ms(drawUs / frames) + ") present " + ms(presentUs / frames)
					+ " worst " + ms(worstUs) + " ms | heap " + (rt.totalMemory() - rt.freeMemory()) / 1024 + "/"
					+ rt.totalMemory() / 1024 + " KiB, C " + LuxNative.cHeapKb() + " KiB, RSS " + LuxNative.rssKb() + " KiB");
			LuxNative.glReport((int) frames);
			frames = gameUs = presentUs = worstUs = drawUs = 0;
			secStart = now;
		}
		if (releaseRemote >= 0 && now >= releaseAt) {
			app.input.remote.event(releaseRemote, 0);
			releaseRemote = -1;
		}
		return runScript();
	}

	private static long lastPresentUs() { return LuxNative.lastPresentUs(); }

	private static String ms(long us) { return String.valueOf(us / 1000) + "." + (us / 100 % 10); }
	private static String pad(String s, int n) { StringBuilder b = new StringBuilder(s); while (b.length() < n) b.append(' '); return b.toString(); }

	private boolean runScript() {
		if (step >= script.size()) return false;
		String[] s = script.get(step);
		if (stepFrames++ == 0) stepStartUs = LuxNative.nowUs();
		boolean done = true;
		switch (s[0]) {
			case "wait":
				done = due(s[1]);
				break;
			case "think":
				thinkMs = Integer.parseInt(s[1]);
				break;
			case "mark":
				LuxNative.frameSection(Address.ofData(LuxNative.cstr(s[1])));
				break;
			case "seed":
				rnd = new java.util.Random(Long.parseLong(s[1]));
				break;
			case "newgame":
				/* as HeroSelectScene: the global badges and journal first (or the journal saved at
				 * the end holds only what this run saw) */
				com.shatteredpixel.shatteredpixeldungeon.Badges.loadGlobal();
				com.shatteredpixel.shatteredpixeldungeon.journal.Journal.loadGlobal();
				GamesInProgress.selectedClass = HeroClass.valueOf(s[1]);
				GamesInProgress.curSlot = GamesInProgress.firstEmpty();
				Dungeon.hero = null;
				Dungeon.daily = Dungeon.dailyReplay = false;
				ActionIndicator.clearAction();
				InterlevelScene.mode = InterlevelScene.Mode.DESCEND;
				Game.switchScene(InterlevelScene.class);
				System.err.println("luxspd: BENCH newgame " + s[1]);
				break;
			case "load":
				if (!load(Integer.parseInt(s[1]))) return true;
				break;
			case "continue":
				done = Game.scene() instanceof GameScene;
				if (!done && Game.scene() instanceof InterlevelScene && stepFrames % 15 == 0) {
					/* the story text's Continue button: the lowest clickable area on screen */
					java.util.ArrayList<int[]> spots = new java.util.ArrayList<>();
					com.watabou.noosa.LuxSceneWalk.hotspots(Game.scene(), spots, Game.width * Game.height / 3);
					int[] best = null;
					for (int[] sp : spots) if (best == null || sp[1] > best[1]) best = sp;
					if (best != null) {
						com.watabou.input.ControllerHandler.setControllerPointer(true);
						com.watabou.input.ControllerHandler.updateControllerPointer(
								new com.watabou.utils.PointF(best[0] + best[2] / 2f, best[1] + best[3] / 2f), true);
						Game.inputHandler.emulateTouch(com.watabou.input.ControllerHandler.CONTROLLER_POINTER_ID,
								com.watabou.input.PointerEvent.LEFT, true);
						Game.inputHandler.emulateTouch(com.watabou.input.ControllerHandler.CONTROLLER_POINTER_ID,
								com.watabou.input.PointerEvent.LEFT, false);
					}
				}
				break;
			case "walk":
			case "fight":
				done = due(s[1]);
				if (!(Game.scene() instanceof GameScene) || Dungeon.hero == null || !Dungeon.hero.ready) readySinceUs = 0;
				else if (readySinceUs == 0) readySinceUs = LuxNative.nowUs();
				if (thinkMs > 0 && (readySinceUs == 0 || LuxNative.nowUs() - readySinceUs < thinkMs * 1000L)) break;
				if (s[0].equals("fight") && Game.scene() instanceof GameScene && Dungeon.hero != null && Dungeon.hero.isAlive()) {
					Dungeon.hero.HP = Dungeon.hero.HT;
					if (Dungeon.hero.ready && !GameScene.showingWindow() && stepFrames % 6 == 0) {
						com.shatteredpixel.shatteredpixeldungeon.actors.mobs.Mob near = null;
						for (com.shatteredpixel.shatteredpixeldungeon.actors.mobs.Mob m : Dungeon.level.mobs)
							if (m.isAlive() && m.alignment == com.shatteredpixel.shatteredpixeldungeon.actors.Char.Alignment.ENEMY
									&& Dungeon.level.heroFOV[m.pos]
									&& (near == null || Dungeon.level.distance(m.pos, Dungeon.hero.pos) < Dungeon.level.distance(near.pos, Dungeon.hero.pos)))
								near = m;
						if (near != null) { app.input.lastEventUs = LuxNative.nowUs(); GameScene.handleCell(near.pos); break; }
					}
				}
				if (Game.scene() instanceof GameScene && Dungeon.hero != null && Dungeon.hero.ready
						&& !GameScene.showingWindow() && stepFrames % 10 == 0) {
					int len = Dungeon.level.length();
					for (int tries = 0; tries < 50; tries++) {
						int c = rnd.nextInt(len);
						if (c != Dungeon.hero.pos && Dungeon.level.passable[c]
								&& (Dungeon.level.visited[c] || Dungeon.level.mapped[c])) {
							PathFinder.Path p = Dungeon.findPath(Dungeon.hero, c, Dungeon.level.passable, Dungeon.level.visited, true);
							if (p != null) { app.input.lastEventUs = LuxNative.nowUs(); GameScene.handleCell(c); break; }
						}
					}
				}
				if (GameScene.showingWindow() && stepFrames % 30 == 0) app.input.tapKey(com.badlogic.gdx.Input.Keys.ESCAPE);
				break;
			case "descend":
				done = false;
				/* a window left open (a remote key that arrived in another state: BACK with nothing
				 * to close opens the game menu) would keep this step waiting for ever */
				if (GameScene.showingWindow() && stepFrames % 30 == 0) app.input.tapKey(com.badlogic.gdx.Input.Keys.ESCAPE);
				if (Game.scene() instanceof GameScene && Dungeon.hero != null && Dungeon.hero.ready && !GameScene.showingWindow()) {
					System.err.println("luxspd: BENCH descend from depth " + Dungeon.depth);
					done = Dungeon.level.activateTransition(Dungeon.hero, Dungeon.level.getTransition(LevelTransition.Type.REGULAR_EXIT));
				}
				break;
			case "gc":
				long gc0 = LuxNative.nowUs();
				System.gc();
				long gcUs = LuxNative.nowUs() - gc0;
				Runtime rt = Runtime.getRuntime();
				System.err.println("luxspd: BENCH gc (" + gcUs / 1000 + " ms): heap " + (rt.totalMemory() - rt.freeMemory()) / 1024 + " KiB of "
						+ rt.totalMemory() / 1024 + " KiB, C heap " + LuxNative.cHeapKb() + " KiB, RSS " + LuxNative.rssKb()
						+ " KiB (" + sceneName() + ", depth " + Dungeon.depth + ")");
				break;
			case "shot":
				LuxNative.shot(Address.ofData(LuxNative.cstr(s[1])));
				break;
			case "remote": {
				int r = remoteCode(s[1]);
				if (r >= 0) {
					app.input.remote.event(r, 1);
					releaseRemote = r;
					releaseAt = LuxNative.nowUs() + (s.length > 2 ? Integer.parseInt(s[2]) : 80) * 1000L;
				}
				break;
			}
			case "quit":
				System.err.println("luxspd: BENCH total " + totalFrames + " frames in " + totalWallUs / 1000 + " ms: "
						+ (totalFrames * 1_000_000L / Math.max(1, totalWallUs)) + " fps, game " + ms(totalGameUs / Math.max(1, totalFrames))
						+ " ms (draw " + ms(totalDrawUs / Math.max(1, totalFrames)) + ") + present "
						+ ms(totalPresentUs / Math.max(1, totalFrames)) + " ms per frame");
				return true;
		}
		if (done) { step++; stepFrames = 0; }
		return false;
	}

	/** `load SLOT`: what the start screen does (global badges and journal, GamesInProgress.check),
	 *  then SPD's own restore of the game and its level (Dungeon.loadGame/loadLevel, as
	 *  InterlevelScene.restore(): every stored object is created again by class name), then the
	 *  real continue. false (and the reason on stderr) when the game cannot be loaded. */
	private static boolean load(int slot) {
		String what = GamesInProgress.gameFile(slot);
		try {
			com.shatteredpixel.shatteredpixeldungeon.Badges.loadGlobal();
			com.shatteredpixel.shatteredpixeldungeon.journal.Journal.loadGlobal();
			GamesInProgress.Info info = GamesInProgress.check(slot);
			if (info == null) throw new java.io.IOException("the start screen shows no game in this slot");
			Dungeon.loadGame(slot);
			what = GamesInProgress.depthFile(slot, Dungeon.depth, Dungeon.branch);
			com.shatteredpixel.shatteredpixeldungeon.levels.Level level = Dungeon.loadLevel(slot);
			System.err.println("luxspd: BENCH load " + slot + " ok: depth " + Dungeon.depth + " (" + level.getClass().getSimpleName()
					+ "), hero level " + info.level + ", " + com.watabou.utils.FileUtils.fileLength(GamesInProgress.gameFile(slot))
					+ " + " + com.watabou.utils.FileUtils.fileLength(what) + " bytes");
		} catch (Exception e) {
			System.err.println("luxspd: BENCH load " + slot + " FAILED: " + what + ": " + e
					+ (e.getCause() != null ? " (" + e.getCause() + ")" : ""));
			return false;
		}
		GamesInProgress.curSlot = slot;
		Dungeon.hero = null;
		Dungeon.daily = Dungeon.dailyReplay = false;
		ActionIndicator.clearAction();
		InterlevelScene.mode = InterlevelScene.Mode.CONTINUE;
		Game.switchScene(InterlevelScene.class);
		return true;
	}

	/** a step's length: frames, or seconds when the argument ends in s */
	private boolean due(String arg) {
		if (arg.endsWith("s"))
			return LuxNative.nowUs() - stepStartUs >= Long.parseLong(arg.substring(0, arg.length() - 1)) * 1_000_000L;
		return stepFrames >= Integer.parseInt(arg);
	}

	private static int remoteCode(String n) {
		String[] names = { "UP", "DOWN", "LEFT", "RIGHT", "OK", "BACK", "MENU", "INPUT", "PLAY", "VOLDN", "VOLUP", "MUTE" };
		for (int i = 0; i < names.length; i++) if (names[i].equals(n)) return i;
		return -1;
	}
}
