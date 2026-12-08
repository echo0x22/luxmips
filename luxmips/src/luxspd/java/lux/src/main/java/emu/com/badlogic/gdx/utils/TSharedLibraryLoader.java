package emu.com.badlogic.gdx.utils;

import com.badlogic.gdx.utils.Architecture;
import com.badlogic.gdx.utils.Os;

/** libGDX's SharedLibraryLoader for luxspd: nothing is loaded (everything is linked into the
 *  program); SPD asks it for the OS: Linux (= desktop behaviour: keyboard, mouse, controllers). */
public class TSharedLibraryLoader {
	static public Os os = Os.Linux;
	static public Architecture.Bitness bitness = Architecture.Bitness._32;
	static public Architecture architecture = Architecture.x86;
	static public boolean isWindows = false, isLinux = true, isMac = false, isIos = false, isAndroid = false,
			isARM = false, is64Bit = false;

	public TSharedLibraryLoader() { }
	public TSharedLibraryLoader(String nativesJar) { }
	public String crc(java.io.InputStream input) { return "0"; }
	public String mapLibraryName(String libraryName) { return libraryName; }
	public void load(String libraryName) { }
	static public synchronized void setLoaded(String libraryName) { }
	static public synchronized boolean isLoaded(String libraryName) { return true; }
}
