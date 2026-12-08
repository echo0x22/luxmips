package com.luxmips.spd;

import org.teavm.interop.Address;
import org.teavm.interop.Import;
import org.teavm.interop.c.Include;

/** The C side of the LuxMIPS backend (../../ls_*.c), called directly from the TeaVM-generated C.
 *  Strings go over as NUL-terminated UTF-8 byte arrays (cstr). Addresses of Java arrays are only
 *  used during the call (the GC moves objects). */
@Include("luxspd.h")
public final class LuxNative {
	private LuxNative() { }

	public static byte[] cstr(String s) {
		byte[] b = s.getBytes(java.nio.charset.StandardCharsets.UTF_8);
		byte[] z = new byte[b.length + 1];
		System.arraycopy(b, 0, z, 0, b.length);
		return z;
	}

	/* ---- display, input, system panel (ls_display.c, ls_input.c, ls_panel.c) ---- */
	/** opens the framebuffer (or the stand-in) and the input devices; returns 0 or an error */
	@Import(name = "ls_init") public static native int init();
	@Import(name = "ls_width") public static native int width();
	@Import(name = "ls_height") public static native int height();
	/** the picture is drawn this many times smaller than the game lays it out (1 or 2) */
	@Import(name = "ls_render_scale") public static native int renderScale();
	/** shows the frame just rendered; returns LS_* flags (quit requested, panel was open...) */
	@Import(name = "ls_present") public static native int present();
	/** next input event into ev[0..3] (type, code, value, extra); 0 when none is left */
	@Import(name = "ls_poll") public static native int poll(Address ev);
	/** what the game shows now, for the legend/hint: 0 game, 1 window/menu, 2 title/other */
	@Import(name = "ls_context") public static native void context(int what, int pointer);
	@Import(name = "ls_status") public static native void status(Address text);
	@Import(name = "ls_shutdown") public static native void shutdown();
	/** the display/input/sound restored, then exit(code) */
	@Import(name = "ls_exit") public static native void exit(int code);
	@Import(name = "ls_now_us") public static native long nowUs();
	@Import(name = "ls_sleep_us") public static native void sleepUs(int us);
	@Import(name = "ls_rss_kb") public static native int rssKb();
	@Import(name = "ls_c_heap_kb") public static native int cHeapKb();
	@Import(name = "ls_getenv_int") public static native int getenvInt(Address name, int dflt);
	/** environment variable into buf (NUL-terminated); returns its length or -1 when unset */
	@Import(name = "ls_getenv_buf") public static native int getenvBuf(Address name, Address buf, int cap);
	@Import(name = "ls_shot") public static native void shot(Address name);
	@Import(name = "ls_urandom") public static native void urandom(Address buf, int n);
	/** timing points of a frame: 0 game starts, 1 game done, 2 presented (also QEMU icount marks) */
	@Import(name = "ls_bench_mark") public static native void benchMark(int what);
	/** how long the last ls_present took (us) */
	@Import(name = "ls_last_present_us") public static native int lastPresentUs();
	/** TeaVM's collector, young generation (System.gc() is always a full collection) */
	@Import(name = "teavm_gc_collect") public static native void gcYoung();
	/** frame pacing by the panel's refresh: ms the loop may sleep before the next frame (0: unpaced) */
	@Import(name = "ls_idle_ms") public static native int idleMs();
	/** frame-time statistics since the last call to stderr, labelled name (ls_frames.c) */
	@Import(name = "ls_frame_section") public static native void frameSection(Address name);
	/** renderer statistics per frame to stderr (benchmark) */
	@Import(name = "ls_gl_report") public static native void glReport(int frames);

	/* ---- software GL (ls_gl.c) ---- */
	@Import(name = "sgl_gen_texture") public static native int genTexture();
	@Import(name = "sgl_delete_texture") public static native void deleteTexture(int id);
	@Import(name = "sgl_bind_texture") public static native void bindTexture(int id);
	@Import(name = "sgl_tex_parameter") public static native void texParameter(int pname, int value);
	@Import(name = "sgl_tex_image") public static native void texImage(int ifmt, int w, int h, int fmt, int type, Address pixels);
	@Import(name = "sgl_tex_sub_image") public static native void texSubImage(int x, int y, int w, int h, int fmt, int type, Address pixels);
	@Import(name = "sgl_pixel_store") public static native void pixelStore(int pname, int value);
	@Import(name = "sgl_gen_buffer") public static native int genBuffer();
	@Import(name = "sgl_delete_buffer") public static native void deleteBuffer(int id);
	@Import(name = "sgl_bind_buffer") public static native void bindBuffer(int target, int id);
	@Import(name = "sgl_buffer_data") public static native void bufferData(int target, int size, Address data);
	@Import(name = "sgl_buffer_sub_data") public static native void bufferSubData(int target, int offset, int size, Address data);
	@Import(name = "sgl_attrib_pointer") public static native void attribPointer(int index, int size, int type, int stride, Address ptr);
	@Import(name = "sgl_attrib_offset") public static native void attribOffset(int index, int size, int type, int stride, int offset);
	@Import(name = "sgl_use_program") public static native void useProgram(int kind);
	@Import(name = "sgl_uniform_matrix") public static native void uniformMatrix(int which, Address m16);
	/** the camera matrix just set is not the world's (Camera.main): HUD, log, windows (ls_gl.c) */
	@Import(name = "sgl_camera_ui") public static native void cameraUi(int ui);
	/** this texture holds glyphs: its first draw in a frame moves the frame to the UI target */
	@Import(name = "sgl_tex_ui") public static native void texUi(int id);
	@Import(name = "sgl_uniform4") public static native void uniform4(int which, float x, float y, float z, float w);
	@Import(name = "sgl_enable") public static native void enable(int cap, int on);
	@Import(name = "sgl_blend_func") public static native void blendFunc(int src, int dst);
	@Import(name = "sgl_scissor") public static native void scissor(int x, int y, int w, int h);
	@Import(name = "sgl_viewport") public static native void viewport(int x, int y, int w, int h);
	@Import(name = "sgl_clear_color") public static native void clearColor(float r, float g, float b, float a);
	@Import(name = "sgl_clear") public static native void clear(int mask);
	@Import(name = "sgl_draw_elements") public static native void drawElements(int mode, int count, int type, Address indices);
	@Import(name = "sgl_draw_elements_offset") public static native void drawElementsOffset(int mode, int count, int type, int offset);
	@Import(name = "sgl_draw_arrays") public static native void drawArrays(int mode, int first, int count);
	@Import(name = "sgl_read_pixels") public static native void readPixels(int x, int y, int w, int h, Address out);

	/* ---- sound (ls_audio.c) ---- */
	/** loads a sound effect (decoded once into memory); returns its id or -1 */
	@Import(name = "ls_snd_load") public static native int sndLoad(Address path);
	@Import(name = "ls_snd_free") public static native void sndFree(int id);
	/** plays it: volume/pitch 0..65536 (1.0 = 65536... see ls_audio.c), pan -256..256; returns a voice handle */
	@Import(name = "ls_snd_play") public static native int sndPlay(int id, int volume, int pitch, int pan, int loop);
	@Import(name = "ls_snd_stop") public static native void sndStop(int id, int voice);
	@Import(name = "ls_snd_set") public static native void sndSet(int voice, int what, int value);
	/** music: a stream decoded while playing */
	@Import(name = "ls_mus_open") public static native int musOpen(Address path);
	@Import(name = "ls_mus_close") public static native void musClose(int id);
	/** op: 0 play, 1 pause, 2 stop, 3 volume (0..65536), 4 looping, 5 seek (ms) */
	@Import(name = "ls_mus_ctl") public static native void musCtl(int id, int op, int arg);
	/** what: 0 playing?, 1 position ms, 2 finished since last asked */
	@Import(name = "ls_mus_get") public static native int musGet(int id, int what);
}
