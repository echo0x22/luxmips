package com.luxmips.spd;

import com.badlogic.gdx.Files;
import com.badlogic.gdx.files.FileHandle;
import com.badlogic.gdx.utils.GdxRuntimeException;

import java.io.File;

/** Internal files (SPD's assets) are read from ./assets: the launcher starts the game in
 *  /usr/share/games/luxspd. Saves and settings use absolute paths (/root/.local/share/luxspd). */
public final class LuxFiles implements Files {
	@Override public FileHandle getFileHandle(String path, FileType type) { return new LuxFileHandle(path, type); }
	@Override public FileHandle classpath(String path) { return new LuxFileHandle(path, FileType.Classpath); }
	@Override public FileHandle internal(String path) { return new LuxFileHandle(path, FileType.Internal); }
	@Override public FileHandle external(String path) { return new LuxFileHandle(path, FileType.External); }
	@Override public FileHandle absolute(String path) { return new LuxFileHandle(path, FileType.Absolute); }
	@Override public FileHandle local(String path) { return new LuxFileHandle(path, FileType.Local); }
	@Override public String getExternalStoragePath() { return LuxLauncher.dataDir; }
	@Override public boolean isExternalStorageAvailable() { return true; }
	@Override public String getLocalStoragePath() { return new File("").getAbsolutePath() + "/"; }
	@Override public boolean isLocalStorageAvailable() { return true; }

	static final class LuxFileHandle extends FileHandle {
		LuxFileHandle(String fileName, FileType type) { super(fileName, type); }
		LuxFileHandle(File file, FileType type) { super(file, type); }
		@Override public FileHandle child(String name) {
			if (file.getPath().isEmpty()) return new LuxFileHandle(new File(name), type);
			return new LuxFileHandle(new File(file, name), type);
		}
		@Override public FileHandle sibling(String name) {
			if (file.getPath().isEmpty()) throw new GdxRuntimeException("Cannot get the sibling of the root.");
			return new LuxFileHandle(new File(file.getParent(), name), type);
		}
		@Override public FileHandle parent() {
			File parent = file.getParentFile();
			if (parent == null) parent = type == FileType.Absolute ? new File("/") : new File("");
			return new LuxFileHandle(parent, type);
		}
		@Override public File file() {
			if (type == FileType.External) return new File(LuxLauncher.dataDir, file.getPath());
			if (type == FileType.Internal || type == FileType.Classpath) return new File("assets", file.getPath());
			return file;
		}
	}
}
