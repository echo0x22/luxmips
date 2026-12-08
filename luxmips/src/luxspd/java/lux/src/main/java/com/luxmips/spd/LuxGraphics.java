package com.luxmips.spd;

import com.badlogic.gdx.Application;
import com.badlogic.gdx.Graphics;
import com.badlogic.gdx.graphics.GL20;
import com.badlogic.gdx.graphics.glutils.GLVersion;
import com.luxmips.spd.gen.LuxGraphicsBase;

/** The game picture: a small framebuffer mode (default 640x360 RGB565) that the projector's
 *  hardware scaler stretches to 1280x720. Frame timing for the game (delta time, fps). */
public final class LuxGraphics extends LuxGraphicsBase {
	final LuxGL20 gl = new LuxGL20();
	private final GLVersion glVersion = new GLVersion(Application.ApplicationType.Desktop, "2.0 luxspd", "LuxMIPS", "luxspd");
	private int width, height;
	private long lastUs = -1, frameId, fpsStartUs;
	private float delta = 1 / 30f;
	private int fps, framesThisSecond;

	void setSize(int w, int h) { width = w; height = h; }

	/** before every frame: the time since the previous one (the system panel restarts this) */
	void tick() {
		long now = LuxNative.nowUs();
		if (lastUs < 0) { lastUs = now; fpsStartUs = now; }
		delta = (now - lastUs) / 1e6f;
		lastUs = now;
		frameId++;
		framesThisSecond++;
		if (now - fpsStartUs >= 1_000_000L) {
			fps = framesThisSecond;
			framesThisSecond = 0;
			fpsStartUs = now;
		}
	}

	/** the game was frozen (system panel): the next frame must not see the pause as a delta */
	void restartClock() { lastUs = -1; }

	@Override public GL20 getGL20() { return gl; }
	@Override public void setGL20(GL20 gl20) { }
	@Override public boolean isGL30Available() { return false; }
	@Override public boolean isGL31Available() { return false; }
	@Override public boolean isGL32Available() { return false; }
	@Override public int getWidth() { return width; }
	@Override public int getHeight() { return height; }
	@Override public int getBackBufferWidth() { return width; }
	@Override public int getBackBufferHeight() { return height; }
	@Override public float getBackBufferScale() { return 1f; }
	@Override public long getFrameId() { return frameId; }
	@Override public float getDeltaTime() { return delta; }
	@Override public float getRawDeltaTime() { return delta; }
	@Override public int getFramesPerSecond() { return fps; }
	@Override public Graphics.GraphicsType getType() { return Graphics.GraphicsType.Mock; }
	@Override public GLVersion getGLVersion() { return glVersion; }
	@Override public float getPpiX() { return 160f; }
	@Override public float getPpiY() { return 160f; }
	@Override public float getPpcX() { return 160f / 2.54f; }
	@Override public float getPpcY() { return 160f / 2.54f; }
	@Override public float getDensity() { return 1f; }
	@Override public boolean supportsDisplayModeChange() { return false; }
	@Override public Graphics.Monitor getPrimaryMonitor() { return new Monitor(0, 0, "projector") { }; }
	@Override public Graphics.Monitor getMonitor() { return getPrimaryMonitor(); }
	@Override public Graphics.Monitor[] getMonitors() { return new Graphics.Monitor[] { getPrimaryMonitor() }; }
	@Override public Graphics.DisplayMode[] getDisplayModes() { return new Graphics.DisplayMode[] { getDisplayMode() }; }
	@Override public Graphics.DisplayMode[] getDisplayModes(Graphics.Monitor monitor) { return getDisplayModes(); }
	@Override public Graphics.DisplayMode getDisplayMode() { return new DisplayMode(width, height, 60, 16) { }; }
	@Override public Graphics.DisplayMode getDisplayMode(Graphics.Monitor monitor) { return getDisplayMode(); }
	@Override public boolean setFullscreenMode(Graphics.DisplayMode displayMode) { return false; }
	@Override public boolean setWindowedMode(int width, int height) { return false; }
	@Override public Graphics.BufferFormat getBufferFormat() { return new BufferFormat(5, 6, 5, 0, 0, 0, 0, false); }
	@Override public boolean supportsExtension(String extension) { return false; }
	@Override public boolean isContinuousRendering() { return true; }
	@Override public boolean isFullscreen() { return true; }
}
