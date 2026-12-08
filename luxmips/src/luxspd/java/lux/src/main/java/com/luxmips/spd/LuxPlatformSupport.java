package com.luxmips.spd;

import com.badlogic.gdx.Gdx;
import com.badlogic.gdx.graphics.Pixmap;
import com.badlogic.gdx.graphics.g2d.BitmapFont;
import com.badlogic.gdx.graphics.g2d.PixmapPacker;
import com.badlogic.gdx.graphics.g2d.freetype.FreeTypeFontGenerator;
import com.watabou.utils.PlatformSupport;

import java.util.ArrayList;
import java.util.HashMap;

/** SPD's platform hooks on the projector: a fixed full-screen picture, no network, and only
 *  SPD's pixel font (Latin and Cyrillic: English and Russian work; the CJK fallback font is not
 *  installed). Text is split for layout without SPD's regular expressions (same result for
 *  these scripts). */
public final class LuxPlatformSupport extends PlatformSupport {
	private static FreeTypeFontGenerator pixelFont;

	@Override public void updateDisplaySize() { }
	@Override public void updateSystemUI() { }
	@Override public boolean supportsFullScreen() { return false; }
	@Override public boolean connectedToUnmeteredNetwork() { return false; }
	@Override public boolean supportsVibration() { return false; }
	@Override public void vibrate(int millis) { }
	@Override public boolean openURI(String uri) { return false; }

	@Override
	public void setupFontGenerators(int pageSize, boolean systemFont) {
		if (fonts != null && this.pageSize == pageSize) return;
		this.pageSize = pageSize;
		this.systemfont = false;
		resetGenerators(false);
		fonts = new HashMap<>();
		pixelFont = new FreeTypeFontGenerator(Gdx.files.internal("fonts/pixel_font.ttf"));
		fonts.put(pixelFont, new HashMap<>());
		packer = new PixmapPacker(pageSize, pageSize, Pixmap.Format.RGBA8888, 1, false);
	}

	@Override
	protected FreeTypeFontGenerator getGeneratorForString(String input) { return pixelFont; }

	/** Font pages are UI textures (ls_gl.c sgl_tex_ui): with LUXSPD_UI the frame moves to the
	 *  full-size target at its first text. Pages appear while glyphs are made, so this runs
	 *  every frame (one call per page). */
	public void markFontPages() {
		if (packer == null) return;
		com.badlogic.gdx.utils.Array<PixmapPacker.Page> pages = packer.getPages();
		for (int i = 0; i < pages.size; i++) {
			com.badlogic.gdx.graphics.Texture t = pages.get(i).getTexture();
			if (t != null) LuxNative.texUi(t.getTextureObjectHandle());
		}
	}

	/** SPD's own getFont, without kerning (the pixel font needs none), and at the size the
	 *  picture is drawn: SPD asks for its text at size * zoom (2) and draws it at half that; the
	 *  renderer draws everything at half size again (LUXSPD_SCALE=2), which would leave every
	 *  other pixel of the glyphs. So the glyphs are made at size / 2 and the font is scaled up
	 *  by 2 (same layout), and they land on the picture's pixels one to one. With LUXSPD_UI (the
	 *  default) text is drawn into the full-size UI target: renderScale() is 1 and the glyphs are
	 *  made at SPD's own size. */
	@Override
	public BitmapFont getFont(int size, String text, boolean flipped, boolean border) {
		FreeTypeFontGenerator generator = getGeneratorForString(text);
		if (generator == null) return null;
		int key = size;
		if (border) key += Short.MAX_VALUE;
		if (flipped) key = -key;
		if (!fonts.get(generator).containsKey(key)) {
			FreeTypeFontGenerator.FreeTypeFontParameter parameters = new FreeTypeFontGenerator.FreeTypeFontParameter();
			int rs = LuxNative.renderScale();
			parameters.size = Math.max(4, (size + rs / 2) / rs);
			parameters.flip = flipped;
			if (border) parameters.borderWidth = parameters.size / 10f;
			parameters.renderCount = size >= 20 ? 2 : 3;
			parameters.hinting = FreeTypeFontGenerator.Hinting.None;
			parameters.spaceX = -(int) parameters.borderWidth;
			parameters.incremental = true;
			parameters.kerning = false;
			parameters.characters = "\uFFFD";
			parameters.packer = packer;
			try {
				BitmapFont font = generator.generateFont(parameters);
				if (rs != 1) font.getData().setScale(rs);
				font.getData().missingGlyph = font.getData().getGlyph('\uFFFD');
				fonts.get(generator).put(key, font);
			} catch (Exception e) {
				com.watabou.noosa.Game.reportException(e);
				return null;
			}
		}
		return fonts.get(generator).get(key);
	}

	/** SPD's splitters, by hand: tokens around "\n", "_", "**" (and " " for multi-line text),
	 *  every CJK character on its own */
	@Override
	public String[] splitforTextBlock(String text, boolean multiline) {
		ArrayList<String> out = new ArrayList<>();
		StringBuilder cur = new StringBuilder();
		int n = text.length();
		for (int i = 0; i < n; i++) {
			char c = text.charAt(i);
			String single = null;
			if (c == '\n' || c == '_' || (multiline && c == ' ') || isCJK(c)) single = String.valueOf(c);
			else if (c == '*' && i + 1 < n && text.charAt(i + 1) == '*') { single = "**"; i++; }
			if (single != null) {
				if (cur.length() > 0) { out.add(cur.toString()); cur.setLength(0); }
				out.add(single);
			} else cur.append(c);
		}
		if (cur.length() > 0) out.add(cur.toString());
		return out.toArray(new String[0]);
	}

	private static boolean isCJK(char c) {
		return (c >= 0x3040 && c <= 0x30FF) || (c >= 0x3000 && c <= 0x303F) || (c >= 0x4E00 && c <= 0x9FFF)
				|| (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0xFF00 && c <= 0xFFEF);
	}
}
