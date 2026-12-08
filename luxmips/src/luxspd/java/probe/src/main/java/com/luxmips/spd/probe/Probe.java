/*
 * Laptop measuring harness for the SPD port: runs the unmodified game on libGDX's LWJGL3
 * backend (desktop JVM, OpenGL), drives it with a small script and prints per-second
 * statistics: GL draw calls, quads (vertices / 4), texture binds, render CPU time, Java heap.
 *
 *   gradle :probe:run -Pargs="640x360 script.txt" -Pjvm="-Xmx32m"
 *
 * Script lines (one action at a time, the next starts when the previous is done):
 *   wait N          N frames
 *   newgame CLASS   WARRIOR/MAGE/ROGUE/HUNTRESS/DUELIST/CLERIC, starts depth 1 (as HeroSelectScene)
 *   walk N          N frames: whenever the hero is ready, tap a random reachable explored cell
 *   descend         InterlevelScene DESCEND (next depth, as taking the stairs)
 *   continue        wait for the region story text of InterlevelScene and press its Continue
 *   gc              System.gc() and print the live heap
 *   quit
 * Saves go to build/run/probe-data (never to the real SPD directory).
 */
package com.luxmips.spd.probe;

import com.badlogic.gdx.Files;
import com.badlogic.gdx.Gdx;
import com.badlogic.gdx.backends.lwjgl3.Lwjgl3Application;
import com.badlogic.gdx.backends.lwjgl3.Lwjgl3ApplicationConfiguration;
import com.badlogic.gdx.backends.lwjgl3.Lwjgl3FileHandle;
import com.badlogic.gdx.backends.lwjgl3.Lwjgl3Preferences;
import com.badlogic.gdx.graphics.profiling.GLProfiler;
import com.shatteredpixel.shatteredpixeldungeon.Dungeon;
import com.shatteredpixel.shatteredpixeldungeon.GamesInProgress;
import com.shatteredpixel.shatteredpixeldungeon.SPDSettings;
import com.shatteredpixel.shatteredpixeldungeon.ShatteredPixelDungeon;
import com.shatteredpixel.shatteredpixeldungeon.actors.hero.HeroClass;
import com.shatteredpixel.shatteredpixeldungeon.desktop.DesktopPlatformSupport;
import com.shatteredpixel.shatteredpixeldungeon.scenes.GameScene;
import com.shatteredpixel.shatteredpixeldungeon.scenes.InterlevelScene;
import com.shatteredpixel.shatteredpixeldungeon.ui.ActionIndicator;
import com.watabou.noosa.Game;
import com.watabou.utils.FileUtils;
import com.watabou.utils.PathFinder;
import com.watabou.utils.Random;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

public class Probe {

	static List<String[]> script = new ArrayList<>();
	static int step = 0, stepFrames = 0;

	public static void main(String[] args) throws Exception {
		int w = 640, h = 360;
		if (args.length > 0) {
			String[] p = args[0].split("x");
			w = Integer.parseInt(p[0]); h = Integer.parseInt(p[1]);
		}
		if (args.length > 1) {
			for (String l : java.nio.file.Files.readAllLines(new File(args[1]).toPath(), StandardCharsets.UTF_8)) {
				l = l.trim();
				if (!l.isEmpty() && !l.startsWith("#")) script.add(l.split("\\s+"));
			}
		}
		Game.version = System.getProperty("Specification-Version", "4.0.2");
		Game.versionCode = Integer.parseInt(System.getProperty("Implementation-Version", "922"));

		String basePath = new File("probe-data").getAbsolutePath() + "/";
		Lwjgl3ApplicationConfiguration config = new Lwjgl3ApplicationConfiguration();
		config.setTitle("SPD probe");
		config.setPreferencesConfig(basePath, Files.FileType.Absolute);
		SPDSettings.set(new Lwjgl3Preferences(new Lwjgl3FileHandle(basePath + SPDSettings.DEFAULT_PREFS_FILE, Files.FileType.Absolute)));
		FileUtils.setDefaultFileProperties(Files.FileType.Absolute, basePath);
		config.setWindowedMode(w, h);
		config.setResizable(false);
		config.useVsync(false);
		config.setForegroundFPS(60);

		new Lwjgl3Application(new ShatteredPixelDungeon(new DesktopPlatformSupport()) {
			GLProfiler prof;
			long secStart = System.nanoTime();
			int frames, maxCalls, maxQuads, sumCalls, sumQuads, sumBinds, maxBinds, sumSwitch;
			long sumRenderNs, maxRenderNs;
			long peakUsed;

			@Override
			public void create() {
				super.create();
				prof = new GLProfiler(Gdx.graphics);
				prof.enable();
			}

			@Override
			public void render() {
				long t0 = System.nanoTime();
				super.render();
				long dt = System.nanoTime() - t0;
				int calls = prof.getDrawCalls();
				int quads = (int) (prof.getVertexCount().total / 4);
				int binds = prof.getTextureBindings();
				sumSwitch += prof.getShaderSwitches();
				prof.reset();
				frames++;
				sumCalls += calls; maxCalls = Math.max(maxCalls, calls);
				sumQuads += quads; maxQuads = Math.max(maxQuads, quads);
				sumBinds += binds; maxBinds = Math.max(maxBinds, binds);
				sumRenderNs += dt; maxRenderNs = Math.max(maxRenderNs, dt);
				Runtime rt = Runtime.getRuntime();
				long used = rt.totalMemory() - rt.freeMemory();
				peakUsed = Math.max(peakUsed, used);
				long now = System.nanoTime();
				if (now - secStart >= 1_000_000_000L) {
					System.out.printf("PROBE %-16s fps %2d | draws avg %4d max %4d | quads avg %5d max %5d | binds avg %3d max %3d | cpu avg %5.2f max %6.2f ms | heap %5.1f MB (peak %5.1f, total %5.1f)%n",
							scene == null ? "-" : scene.getClass().getSimpleName(), frames,
							sumCalls / frames, maxCalls, sumQuads / frames, maxQuads, sumBinds / frames, maxBinds,
							sumRenderNs / frames / 1e6, maxRenderNs / 1e6, used / 1048576.0, peakUsed / 1048576.0, rt.totalMemory() / 1048576.0);
					frames = sumCalls = maxCalls = sumQuads = maxQuads = sumBinds = maxBinds = sumSwitch = 0;
					sumRenderNs = maxRenderNs = 0;
					secStart = now;
				}
				runScript();
			}
		}, config);
	}

	static void runScript() {
		if (step >= script.size()) return;
		String[] s = script.get(step);
		stepFrames++;
		boolean done = true;
		switch (s[0]) {
			case "wait":
				done = stepFrames >= Integer.parseInt(s[1]);
				break;
			case "newgame":
				GamesInProgress.selectedClass = HeroClass.valueOf(s[1]);
				GamesInProgress.curSlot = GamesInProgress.firstEmpty();
				Dungeon.hero = null;
				Dungeon.daily = Dungeon.dailyReplay = false;
				ActionIndicator.clearAction();
				InterlevelScene.mode = InterlevelScene.Mode.DESCEND;
				Game.switchScene(InterlevelScene.class);
				System.out.println("PROBE newgame " + s[1]);
				break;
			case "walk":
				done = stepFrames >= Integer.parseInt(s[1]);
				if (Game.scene() instanceof GameScene && Dungeon.hero != null && Dungeon.hero.ready
						&& !GameScene.showingWindow() && stepFrames % 10 == 0) {
					int len = Dungeon.level.length();
					for (int tries = 0; tries < 50; tries++) {
						int c = Random.Int(len);
						if (c != Dungeon.hero.pos && Dungeon.level.passable[c]
								&& (Dungeon.level.visited[c] || Dungeon.level.mapped[c])) {
							PathFinder.Path p = Dungeon.findPath(Dungeon.hero, c, Dungeon.level.passable, Dungeon.level.visited, true);
							if (p != null) { GameScene.handleCell(c); break; }
						}
					}
				}
				break;
			case "descend":
				if (Game.scene() instanceof GameScene && Dungeon.hero.ready) {
					System.out.println("PROBE descend from depth " + Dungeon.depth);
					Dungeon.level.activateTransition(Dungeon.hero, Dungeon.level.getTransition(
							com.shatteredpixel.shatteredpixeldungeon.levels.features.LevelTransition.Type.REGULAR_EXIT));
				} else done = false;
				break;
			case "continue":
				done = false;
				if (Game.scene() instanceof GameScene) { done = true; break; }
				if (Game.scene() instanceof InterlevelScene) {
					java.util.List<com.watabou.noosa.Gizmo> members;
					try {
						java.lang.reflect.Field f = com.watabou.noosa.Group.class.getDeclaredField("members");
						f.setAccessible(true);
						members = new ArrayList<>((java.util.List<com.watabou.noosa.Gizmo>) f.get(Game.scene()));
					} catch (Exception e) { throw new RuntimeException(e); }
					for (com.watabou.noosa.Gizmo g : members) {
						if (g instanceof com.shatteredpixel.shatteredpixeldungeon.ui.StyledButton && g.visible) {
							try {
								java.lang.reflect.Method m = com.shatteredpixel.shatteredpixeldungeon.ui.Button.class.getDeclaredMethod("onClick");
								m.setAccessible(true);
								if (((com.shatteredpixel.shatteredpixeldungeon.ui.StyledButton) g).alpha() >= 1f) {
									m.invoke(g); done = true;
									System.out.println("PROBE continue pressed");
								}
							} catch (Exception e) { throw new RuntimeException(e); }
						}
					}
				}
				break;
			case "gc":
				System.gc(); System.gc();
				Runtime rt = Runtime.getRuntime();
				System.out.printf("PROBE gc: live heap %.1f MB (scene %s, depth %d)%n",
						(rt.totalMemory() - rt.freeMemory()) / 1048576.0,
						Game.scene() == null ? "-" : Game.scene().getClass().getSimpleName(), Dungeon.depth);
				break;
			case "quit":
				Gdx.app.exit();
				break;
		}
		if (done) { step++; stepFrames = 0; }
	}
}
