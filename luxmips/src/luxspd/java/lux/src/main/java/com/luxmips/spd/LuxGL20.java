package com.luxmips.spd;

import com.badlogic.gdx.graphics.GL20;
import com.luxmips.spd.gen.LuxGL20Base;
import org.teavm.interop.Address;

import java.nio.Buffer;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.util.HashMap;

/** The part of OpenGL ES 2.0 that SPD (Noosa) and libGDX's font code use, on the software
 *  renderer in ls_gl.c. There are no real shaders: a program is recognised by its source
 *  ("kind": Noosa's texture * colorM + colorA, Noosa without lighting, SpriteBatch) and its
 *  uniforms and attributes get fixed locations. Everything else does nothing. */
public final class LuxGL20 extends LuxGL20Base {

	/* program kinds, as in ls_gl.c */
	static final int PROG_TEXTURE = 0, PROG_NOOSA = 1, PROG_NOOSA_PLAIN = 2, PROG_BATCH = 3;
	/* uniform "locations" = what ls_gl.c's sgl_uniform_* take */
	static final int U_CAMERA = 0, U_MODEL = 1, U_TEX = 2, U_COLORM = 3, U_COLORA = 4;

	private final HashMap<Integer, String> shaderSource = new HashMap<>();
	private final HashMap<Integer, Integer> programKind = new HashMap<>();
	private int nextShader = 1, nextProgram = 1;

	private static Address addr(Buffer b) {
		if (b == null) return Address.fromInt(0);
		Address a = LuxBuffers.address(b);
		if (a == null) throw new IllegalArgumentException("luxspd GL: unsupported buffer " + b.getClass().getName());
		return a;
	}

	/* ---- textures ---- */
	@Override public int glGenTexture() { return LuxNative.genTexture(); }
	@Override public void glGenTextures(int n, IntBuffer textures) {
		for (int i = 0; i < n; i++) textures.put(textures.position() + i, LuxNative.genTexture());
	}
	@Override public void glDeleteTexture(int texture) { LuxNative.deleteTexture(texture); }
	@Override public void glDeleteTextures(int n, IntBuffer textures) {
		for (int i = 0; i < n; i++) LuxNative.deleteTexture(textures.get(textures.position() + i));
	}
	@Override public void glBindTexture(int target, int texture) { LuxNative.bindTexture(texture); }
	@Override public void glTexParameterf(int target, int pname, float param) { LuxNative.texParameter(pname, (int) param); }
	@Override public void glTexParameteri(int target, int pname, int param) { LuxNative.texParameter(pname, param); }
	@Override public void glTexImage2D(int target, int level, int internalformat, int width, int height, int border,
			int format, int type, Buffer pixels) {
		if (level == 0) LuxNative.texImage(internalformat, width, height, format, type, addr(pixels));
	}
	@Override public void glTexSubImage2D(int target, int level, int xoffset, int yoffset, int width, int height,
			int format, int type, Buffer pixels) {
		if (level == 0) LuxNative.texSubImage(xoffset, yoffset, width, height, format, type, addr(pixels));
	}
	@Override public void glPixelStorei(int pname, int param) { LuxNative.pixelStore(pname, param); }

	/* ---- buffers ---- */
	@Override public int glGenBuffer() { return LuxNative.genBuffer(); }
	@Override public void glDeleteBuffer(int buffer) { LuxNative.deleteBuffer(buffer); }
	@Override public void glBindBuffer(int target, int buffer) { LuxNative.bindBuffer(target, buffer); }
	@Override public void glBufferData(int target, int size, Buffer data, int usage) {
		LuxNative.bufferData(target, size, addr(data));
	}
	@Override public void glBufferSubData(int target, int offset, int size, Buffer data) {
		LuxNative.bufferSubData(target, offset, size, addr(data));
	}

	/* ---- vertex attributes ---- */
	@Override public void glVertexAttribPointer(int indx, int size, int type, boolean normalized, int stride, Buffer ptr) {
		LuxNative.attribPointer(indx, size, type, stride, addr(ptr));
	}
	@Override public void glVertexAttribPointer(int indx, int size, int type, boolean normalized, int stride, int ptr) {
		LuxNative.attribOffset(indx, size, type, stride, ptr);
	}

	/* ---- "shaders" ---- */
	@Override public int glCreateShader(int type) { return nextShader++; }
	@Override public void glShaderSource(int shader, String string) { shaderSource.put(shader, string); }
	@Override public void glGetShaderiv(int shader, int pname, IntBuffer params) { params.put(params.position(), 1); }
	@Override public String glGetShaderInfoLog(int shader) { return ""; }
	@Override public int glCreateProgram() { int p = nextProgram++; programKind.put(p, PROG_TEXTURE); return p; }
	@Override public void glAttachShader(int program, int shader) {
		String s = shaderSource.get(shader);
		if (s == null) return;
		int kind = programKind.getOrDefault(program, PROG_TEXTURE);
		if (s.contains("uColorM")) kind = PROG_NOOSA;
		else if (s.contains("a_color") || s.contains("v_color")) kind = Math.max(kind, PROG_BATCH);
		else if (s.contains("aXYZW") && kind == PROG_TEXTURE) kind = PROG_NOOSA_PLAIN;
		programKind.put(program, kind);
	}
	@Override public void glGetProgramiv(int program, int pname, IntBuffer params) {
		int v = 1;
		if (pname == GL20.GL_ACTIVE_UNIFORMS || pname == GL20.GL_ACTIVE_ATTRIBUTES) v = 0;
		params.put(params.position(), v);
	}
	@Override public String glGetProgramInfoLog(int program) { return ""; }
	@Override public void glUseProgram(int program) { LuxNative.useProgram(programKind.getOrDefault(program, PROG_TEXTURE)); }
	@Override public int glGetUniformLocation(int program, String name) {
		switch (name) {
			case "uCamera": case "u_projTrans": case "u_projectionViewMatrix": return U_CAMERA;
			case "uModel": return U_MODEL;
			case "uTex": case "u_texture": return U_TEX;
			case "uColorM": return U_COLORM;
			case "uColorA": return U_COLORA;
			default: return -1;
		}
	}
	@Override public int glGetAttribLocation(int program, String name) {
		switch (name) {
			case "aXYZW": case "a_position": return 0;
			case "aUV": case "a_texCoord0": return 1;
			case "a_color": return 2;
			default: return -1;
		}
	}
	@Override public void glUniformMatrix4fv(int location, int count, boolean transpose, float[] value, int offset) {
		if (location < 0) return;
		LuxNative.uniformMatrix(location, Address.ofData(value).add(offset * 4));
		/* noosa passes the camera's own matrix array (NoosaScript.camera) */
		if (location == U_CAMERA) {
			com.watabou.noosa.Camera main = com.watabou.noosa.Camera.main;
			LuxNative.cameraUi(main != null && value != main.matrix ? 1 : 0);
		}
	}
	@Override public void glUniformMatrix4fv(int location, int count, boolean transpose, FloatBuffer value) {
		if (location >= 0) LuxNative.uniformMatrix(location, addr(value));
	}
	@Override public void glUniform4f(int location, float x, float y, float z, float w) {
		if (location >= 0) LuxNative.uniform4(location, x, y, z, w);
	}

	/* ---- state, drawing ---- */
	@Override public void glEnable(int cap) { LuxNative.enable(cap, 1); }
	@Override public void glDisable(int cap) { LuxNative.enable(cap, 0); }
	@Override public void glBlendFunc(int sfactor, int dfactor) { LuxNative.blendFunc(sfactor, dfactor); }
	@Override public void glBlendFuncSeparate(int srcRGB, int dstRGB, int srcAlpha, int dstAlpha) { LuxNative.blendFunc(srcRGB, dstRGB); }
	@Override public void glScissor(int x, int y, int width, int height) { LuxNative.scissor(x, y, width, height); }
	@Override public void glViewport(int x, int y, int width, int height) { LuxNative.viewport(x, y, width, height); }
	@Override public void glClearColor(float red, float green, float blue, float alpha) { LuxNative.clearColor(red, green, blue, alpha); }
	@Override public void glClear(int mask) { LuxNative.clear(mask); }
	@Override public void glDrawElements(int mode, int count, int type, Buffer indices) {
		LuxNative.drawElements(mode, count, type, addr(indices));
	}
	@Override public void glDrawElements(int mode, int count, int type, int indices) {
		LuxNative.drawElementsOffset(mode, count, type, indices);
	}
	@Override public void glDrawArrays(int mode, int first, int count) { LuxNative.drawArrays(mode, first, count); }
	@Override public void glReadPixels(int x, int y, int width, int height, int format, int type, Buffer pixels) {
		LuxNative.readPixels(x, y, width, height, addr(pixels));
	}

	/* ---- queries ---- */
	@Override public void glGetIntegerv(int pname, IntBuffer params) {
		int v = 0;
		if (pname == GL20.GL_MAX_TEXTURE_SIZE) v = 4096;
		else if (pname == GL20.GL_MAX_TEXTURE_IMAGE_UNITS || pname == GL20.GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS) v = 1;
		else if (pname == GL20.GL_MAX_VERTEX_ATTRIBS) v = 8;
		params.put(params.position(), v);
	}
	@Override public String glGetString(int name) {
		switch (name) {
			case GL20.GL_VENDOR: return "LuxMIPS";
			case GL20.GL_RENDERER: return "luxspd software renderer";
			case GL20.GL_VERSION: return "OpenGL ES 2.0 luxspd";
			case GL20.GL_SHADING_LANGUAGE_VERSION: return "OpenGL ES GLSL ES 1.00";
			default: return "";
		}
	}
	@Override public int glCheckFramebufferStatus(int target) { return GL20.GL_FRAMEBUFFER_COMPLETE; }
	@Override public boolean glIsEnabled(int cap) { return false; }
}
