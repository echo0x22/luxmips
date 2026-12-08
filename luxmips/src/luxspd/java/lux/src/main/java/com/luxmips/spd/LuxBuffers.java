package com.luxmips.spd;

import org.teavm.interop.Address;

import java.nio.Buffer;
import java.nio.ByteBuffer;

/** NIO buffers <-> C memory. The bodies here never run: teavm.LuxPlugin redirects every call
 *  to java.nio.LuxNativeBuffers (org.teavm.classlib.java.nio.TLuxNativeBuffers), which can see
 *  TeaVM's package-private buffer classes. */
public final class LuxBuffers {
	private LuxBuffers() { }

	/** C address of the buffer's current position (direct or array-backed), or null */
	public static Address address(Buffer b) { throw new UnsupportedOperationException(); }

	/** C address of element 0 of a direct buffer (TeaVM's TNativeBufferUtil.getAddress), or null */
	public static Address base(Buffer b) { throw new UnsupportedOperationException(); }

	/** a ByteBuffer over capacity bytes of C memory owned elsewhere */
	public static ByteBuffer wrap(Address address, int capacity) { throw new UnsupportedOperationException(); }
}
