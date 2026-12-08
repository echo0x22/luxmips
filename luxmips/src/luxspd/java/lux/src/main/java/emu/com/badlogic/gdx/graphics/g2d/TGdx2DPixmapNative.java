package emu.com.badlogic.gdx.graphics.g2d;

import com.badlogic.gdx.utils.Disposable;
import com.badlogic.gdx.utils.GdxRuntimeException;
import com.luxmips.spd.LuxBuffers;
import org.teavm.interop.Address;
import org.teavm.interop.Import;
import org.teavm.interop.Structure;
import org.teavm.interop.c.Include;

import java.nio.ByteBuffer;

/** luxspd's version of gdx-teavm's native pixmap: the pixels live only in C (gdx2d), and
 *  getBuffer() is a view of that memory. (gdx-teavm's keeps a second copy in a Java array and
 *  copies the whole image both ways around every drawing call.) The software renderer shares
 *  these pixels with the texture made from them (ls_gl.c), so a picture is in memory once. */
@Include("gdx2d.h")
public class TGdx2DPixmapNative implements Disposable {
	int width;
	int height;
	int format;
	private ByteBuffer buffer;
	private GDX2D_pixmap gdx2DPixmap;

	public TGdx2DPixmapNative(byte[] encodedData, int offset, int len, int requestedFormat) {
		gdx2DPixmap = gdx2d_load(Address.ofData(encodedData).add(offset), len);
		if (gdx2DPixmap == null) throw new GdxRuntimeException("Couldn't load pixmap: " + gdx2d_get_failure_reason());
		adopt();
		if (requestedFormat != 0 && requestedFormat != format) convert(requestedFormat);
	}

	public TGdx2DPixmapNative(int width, int height, int format) throws GdxRuntimeException {
		gdx2DPixmap = gdx2d_new(width, height, format);
		if (gdx2DPixmap == null) throw new GdxRuntimeException("Couldn't allocate pixmap");
		adopt();
	}

	/** A picture the asset build stored smaller (ls_stubs.c) reports its original size: SPD cuts
	 *  frames out of it in original pixels. Its pixels (the buffer, gdx2d's drawing) stay at the
	 *  stored size; only the renderer looks at them, through fractions of the texture. */
	private void adopt() {
		int scale = ls_pix_scale(gdx2DPixmap.pixels);
		width = gdx2DPixmap.width * scale;
		height = gdx2DPixmap.height * scale;
		format = gdx2DPixmap.format;
		buffer = LuxBuffers.wrap(gdx2DPixmap.pixels, gdx2DPixmap.width * gdx2DPixmap.height * gdx2d_bytes_per_pixel(format));
	}

	private void convert(int requestedFormat) {
		GDX2D_pixmap old = gdx2DPixmap;
		int w = old.width, h = old.height;
		gdx2DPixmap = gdx2d_new(w, h, requestedFormat);
		if (gdx2DPixmap == null) throw new GdxRuntimeException("Couldn't allocate pixmap");
		gdx2d_set_blend(gdx2DPixmap, TGdx2DPixmap.GDX2D_BLEND_NONE);
		gdx2d_draw_pixmap(old, gdx2DPixmap, 0, 0, w, h, 0, 0, w, h);
		ls_pix_set_scale(gdx2DPixmap.pixels, ls_pix_scale(old.pixels));
		gdx2d_free(old);
		adopt();
	}

	@Override
	public void dispose() {
		if (gdx2DPixmap != null) {
			gdx2d_free(gdx2DPixmap);
			gdx2DPixmap = null;
		}
		buffer = null;
	}

	public void clear(int color) { gdx2d_clear(gdx2DPixmap, color); }
	public void setPixel(int x, int y, int color) { gdx2d_set_pixel(gdx2DPixmap, x, y, color); }
	public int getPixel(int x, int y) { return gdx2d_get_pixel(gdx2DPixmap, x, y); }
	public void drawLine(int x, int y, int x2, int y2, int color) { gdx2d_draw_line(gdx2DPixmap, x, y, x2, y2, color); }
	public void drawRect(int x, int y, int w, int h, int color) { gdx2d_draw_rect(gdx2DPixmap, x, y, w, h, color); }
	public void drawCircle(int x, int y, int radius, int color) { gdx2d_draw_circle(gdx2DPixmap, x, y, radius, color); }
	public void fillRect(int x, int y, int w, int h, int color) { gdx2d_fill_rect(gdx2DPixmap, x, y, w, h, color); }
	public void fillCircle(int x, int y, int radius, int color) { gdx2d_fill_circle(gdx2DPixmap, x, y, radius, color); }
	public void fillTriangle(int x1, int y1, int x2, int y2, int x3, int y3, int color) {
		gdx2d_fill_triangle(gdx2DPixmap, x1, y1, x2, y2, x3, y3, color);
	}
	public void drawPixmap(TGdx2DPixmapNative src, int srcX, int srcY, int dstX, int dstY, int w, int h) {
		gdx2d_draw_pixmap(src.gdx2DPixmap, gdx2DPixmap, srcX, srcY, w, h, dstX, dstY, w, h);
	}
	public void drawPixmap(TGdx2DPixmapNative src, int srcX, int srcY, int srcWidth, int srcHeight, int dstX, int dstY,
			int dstWidth, int dstHeight) {
		gdx2d_draw_pixmap(src.gdx2DPixmap, gdx2DPixmap, srcX, srcY, srcWidth, srcHeight, dstX, dstY, dstWidth, dstHeight);
	}
	public void setBlend(int blend) { gdx2d_set_blend(gdx2DPixmap, blend); }
	public void setScale(int scale) { gdx2d_set_scale(gdx2DPixmap, scale); }
	public ByteBuffer getBuffer() { buffer.position(0); buffer.limit(buffer.capacity()); return buffer; }
	public int getHeight() { return height; }
	public int getWidth() { return width; }
	public int getFormat() { return format; }
	/* gdx-teavm's API: the pixels are always where the buffer is */
	public void copyToHeap() { }

	public static class GDX2D_pixmap extends Structure {
		public int width;
		public int height;
		public int format;
		public int blend;
		public int scale;
		public Address pixels;
	}

	@Import(name = "gdx2d_load") private static native GDX2D_pixmap gdx2d_load(Address address, int len);
	@Import(name = "ls_pix_scale") private static native int ls_pix_scale(Address pixels);
	@Import(name = "ls_pix_set_scale") private static native void ls_pix_set_scale(Address pixels, int scale);
	@Import(name = "gdx2d_new") private static native GDX2D_pixmap gdx2d_new(int width, int height, int format);
	@Import(name = "gdx2d_draw_pixmap") private static native GDX2D_pixmap gdx2d_draw_pixmap(GDX2D_pixmap src_pixmap,
			GDX2D_pixmap dst_pixmap, int src_x, int src_y, int src_width, int src_height, int dst_x, int dst_y,
			int dst_width, int dst_height);
	@Import(name = "gdx2d_free") private static native void gdx2d_free(GDX2D_pixmap pixmap);
	@Import(name = "gdx2d_bytes_per_pixel") private static native int gdx2d_bytes_per_pixel(int format);
	@Import(name = "gdx2d_get_failure_reason") private static native String gdx2d_get_failure_reason();
	@Import(name = "gdx2d_clear") private static native void gdx2d_clear(GDX2D_pixmap pixmap, int color);
	@Import(name = "gdx2d_set_pixel") private static native void gdx2d_set_pixel(GDX2D_pixmap pixmap, int x, int y, int color);
	@Import(name = "gdx2d_get_pixel") private static native int gdx2d_get_pixel(GDX2D_pixmap pixmap, int x, int y);
	@Import(name = "gdx2d_draw_line") private static native void gdx2d_draw_line(GDX2D_pixmap pixmap, int x, int y, int x2, int y2, int color);
	@Import(name = "gdx2d_draw_rect") private static native void gdx2d_draw_rect(GDX2D_pixmap pixmap, int x, int y, int width, int height, int color);
	@Import(name = "gdx2d_draw_circle") private static native void gdx2d_draw_circle(GDX2D_pixmap pixmap, int x, int y, int radius, int color);
	@Import(name = "gdx2d_fill_rect") private static native void gdx2d_fill_rect(GDX2D_pixmap pixmap, int x, int y, int width, int height, int color);
	@Import(name = "gdx2d_fill_circle") private static native void gdx2d_fill_circle(GDX2D_pixmap pixmap, int x, int y, int radius, int color);
	@Import(name = "gdx2d_fill_triangle") private static native void gdx2d_fill_triangle(GDX2D_pixmap pixmap, int x1, int y1, int x2, int y2, int x3, int y3, int color);
	@Import(name = "gdx2d_set_blend") private static native void gdx2d_set_blend(GDX2D_pixmap pixmap, int blend);
	@Import(name = "gdx2d_set_scale") private static native void gdx2d_set_scale(GDX2D_pixmap pixmap, int scale);
}
