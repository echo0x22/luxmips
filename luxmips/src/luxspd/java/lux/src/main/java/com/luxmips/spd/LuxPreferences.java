package com.luxmips.spd;

import com.badlogic.gdx.Preferences;
import com.badlogic.gdx.files.FileHandle;

import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;

/** SPD's settings file: one "key=value" per line (values escaped), written on flush(). */
public final class LuxPreferences implements Preferences {
	private final TreeMap<String, String> values = new TreeMap<>();
	private final FileHandle file;

	public LuxPreferences(FileHandle file) {
		this.file = file;
		if (!file.exists()) return;
		try {
			for (String line : file.readString("UTF-8").split("\n")) {
				int eq = line.indexOf('=');
				if (eq > 0) values.put(unescape(line.substring(0, eq)), unescape(line.substring(eq + 1)));
			}
		} catch (Exception e) {
			System.err.println("luxspd: cannot read " + file.path() + ": " + e);
		}
	}

	private static String escape(String s) {
		return s.replace("\\", "\\\\").replace("\n", "\\n").replace("=", "\\e");
	}

	private static String unescape(String s) {
		StringBuilder b = new StringBuilder(s.length());
		for (int i = 0; i < s.length(); i++) {
			char c = s.charAt(i);
			if (c == '\\' && i + 1 < s.length()) {
				char n = s.charAt(++i);
				b.append(n == 'n' ? '\n' : n == 'e' ? '=' : n);
			} else b.append(c);
		}
		return b.toString();
	}

	@Override public Preferences putBoolean(String key, boolean val) { values.put(key, Boolean.toString(val)); return this; }
	@Override public Preferences putInteger(String key, int val) { values.put(key, Integer.toString(val)); return this; }
	@Override public Preferences putLong(String key, long val) { values.put(key, Long.toString(val)); return this; }
	@Override public Preferences putFloat(String key, float val) { values.put(key, Float.toString(val)); return this; }
	@Override public Preferences putString(String key, String val) { values.put(key, val); return this; }
	@Override public Preferences put(Map<String, ?> vals) {
		for (Map.Entry<String, ?> e : vals.entrySet()) values.put(e.getKey(), String.valueOf(e.getValue()));
		return this;
	}
	@Override public boolean getBoolean(String key) { return getBoolean(key, false); }
	@Override public int getInteger(String key) { return getInteger(key, 0); }
	@Override public long getLong(String key) { return getLong(key, 0); }
	@Override public float getFloat(String key) { return getFloat(key, 0); }
	@Override public String getString(String key) { return getString(key, ""); }
	@Override public boolean getBoolean(String key, boolean def) { String v = values.get(key); return v == null ? def : Boolean.parseBoolean(v); }
	@Override public int getInteger(String key, int def) {
		try { String v = values.get(key); return v == null ? def : Integer.parseInt(v); } catch (NumberFormatException e) { return def; }
	}
	@Override public long getLong(String key, long def) {
		try { String v = values.get(key); return v == null ? def : Long.parseLong(v); } catch (NumberFormatException e) { return def; }
	}
	@Override public float getFloat(String key, float def) {
		try { String v = values.get(key); return v == null ? def : Float.parseFloat(v); } catch (NumberFormatException e) { return def; }
	}
	@Override public String getString(String key, String def) { String v = values.get(key); return v == null ? def : v; }
	@Override public Map<String, ?> get() { return new HashMap<>(values); }
	@Override public boolean contains(String key) { return values.containsKey(key); }
	@Override public void clear() { values.clear(); }
	@Override public void remove(String key) { values.remove(key); }
	@Override public void flush() {
		StringBuilder b = new StringBuilder();
		for (Map.Entry<String, String> e : values.entrySet())
			b.append(escape(e.getKey())).append('=').append(escape(e.getValue())).append('\n');
		try {
			file.parent().mkdirs();
			file.writeString(b.toString(), false, "UTF-8");
		} catch (Exception e) {
			System.err.println("luxspd: cannot write " + file.path() + ": " + e);
		}
	}
}
