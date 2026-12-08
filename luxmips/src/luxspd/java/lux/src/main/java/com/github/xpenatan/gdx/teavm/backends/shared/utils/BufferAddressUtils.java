package com.github.xpenatan.gdx.teavm.backends.shared.utils;

import com.luxmips.spd.LuxBuffers;
import org.teavm.interop.Address;

import java.nio.Buffer;
import java.nio.ByteBuffer;
import java.nio.CharBuffer;
import java.nio.DoubleBuffer;
import java.nio.FloatBuffer;
import java.nio.IntBuffer;
import java.nio.LongBuffer;
import java.nio.ShortBuffer;

/** luxspd's replacement for gdx-teavm's BufferAddressUtils (used by its FreeType and ETC1
 *  bindings): theirs casts to TeaVM's classlib types from program code, which TeaVM 0.16 keeps
 *  distinct from java.nio (ClassCastException). Same API, through LuxBuffers. */
public final class BufferAddressUtils {
	private BufferAddressUtils() { }

	public static Address of(Buffer buffer) {
		if (buffer == null) return Address.fromInt(0);
		Address a = LuxBuffers.address(buffer);
		if (a == null) throw new IllegalArgumentException("unsupported buffer " + buffer.getClass().getName());
		return a;
	}

	public static Address ofInternal(ByteBuffer b) { return of(b); }
	public static Address ofInternal(ShortBuffer b) { return of(b); }
	public static Address ofInternal(IntBuffer b) { return of(b); }
	public static Address ofInternal(LongBuffer b) { return of(b); }
	public static Address ofInternal(FloatBuffer b) { return of(b); }
	public static Address ofInternal(DoubleBuffer b) { return of(b); }
	public static Address ofInternal(CharBuffer b) { return of(b); }
}
