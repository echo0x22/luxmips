package com.luxmips.spd;

import com.badlogic.gdx.Files;
import com.shatteredpixel.shatteredpixeldungeon.SPDSettings;
import com.shatteredpixel.shatteredpixeldungeon.ShatteredPixelDungeon;
import com.watabou.noosa.Game;
import com.watabou.utils.FileUtils;
import org.teavm.interop.Address;

import java.io.File;

/** luxspd: Shattered Pixel Dungeon v4.0.3 on LuxMIPS. Started by the `luxspd` launcher script
 *  in /usr/share/games/luxspd (assets/ is there). Saves, settings, rankings and badges go to
 *  LUXSPD_DATA (default /root/.local/share/luxspd/). LUXSPD_BENCH=script runs LuxBench. */
public final class LuxLauncher {
	static String dataDir = "/root/.local/share/luxspd/";

	public static String env(String name) {
		byte[] buf = new byte[1024];
		int n = LuxNative.getenvBuf(Address.ofData(LuxNative.cstr(name)), Address.ofData(buf), buf.length);
		return n < 0 ? null : new String(buf, 0, n, java.nio.charset.StandardCharsets.UTF_8);
	}

	public static int envInt(String name, int dflt) {
		return LuxNative.getenvInt(Address.ofData(LuxNative.cstr(name)), dflt);
	}

	public static void main(String[] args) {
		String d = env("LUXSPD_DATA");
		if (d != null && !d.isEmpty()) dataDir = d.endsWith("/") ? d : d + "/";
		new File(dataDir).mkdirs();
		Thread.setDefaultUncaughtExceptionHandler((t, e) -> {
			System.err.println("luxspd: uncaught exception in " + t.getName() + ":");
			e.printStackTrace();
			LuxNative.shutdown();
			LuxNative.exit(1);
		});
		Game.version = "4.0.3";
		Game.versionCode = 932;
		if (LuxNative.init() != 0) {
			System.err.println("luxspd: no display");
			LuxNative.exit(1);
		}
		FileUtils.setDefaultFileProperties(Files.FileType.Absolute, dataDir);
		SPDSettings.set(new LuxPreferences(new LuxFiles().absolute(dataDir + SPDSettings.DEFAULT_PREFS_FILE)));
		LuxApplication app = new LuxApplication(new ShatteredPixelDungeon(new LuxPlatformSupport()) {
			/* Game.render() = draw() then step() (update): mark the boundary for the benchmark */
			@Override
			protected void draw() {
				super.draw();
				LuxBench.drawnUs = LuxNative.nowUs();
				LuxNative.benchMark(1);
			}
		});
		String bench = env("LUXSPD_BENCH");
		if (bench != null && !bench.isEmpty()) app.bench = new LuxBench(app, bench);
		try {
			app.run();
		} catch (Throwable e) {
			System.err.println("luxspd: crashed: " + e);
			for (Throwable c = e; c != null; c = c.getCause()) {
				if (c != e) System.err.println("caused by: " + c);
				for (StackTraceElement el : c.getStackTrace()) System.err.println("\tat " + el);
			}
			LuxNative.exit(1);
		}
		LuxNative.exit(0);
	}
}
