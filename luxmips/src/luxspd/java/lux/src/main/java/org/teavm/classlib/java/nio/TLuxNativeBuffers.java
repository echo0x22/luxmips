package org.teavm.classlib.java.nio;

import org.teavm.interop.Address;

/** luxspd: helpers inside TeaVM's java.nio (its native buffers are package-private). TeaVM
 *  knows this class as java.nio.LuxNativeBuffers (its classlib naming); program code calls it
 *  through com.luxmips.spd.LuxBuffers, whose calls teavm.LuxPlugin redirects here. */
public final class TLuxNativeBuffers {
	private TLuxNativeBuffers() { }

	/** a ByteBuffer over C memory that someone else owns (a pixmap's pixels in gdx2d), not
	 *  registered with the GC: dropping it never frees the memory */
	public static TByteBuffer wrap(Address address, int capacity) {
		TByteBufferNative b = new TByteBufferNative(null, null, 0, null, address, capacity, false);
		b.limit = capacity;
		return b;
	}

	/** address of element 0 of a direct buffer, null if not direct */
	public static Address base(TBuffer buffer) {
		return buffer instanceof org.teavm.classlib.java.nio.file.TAddressBasedBuffer
				? ((org.teavm.classlib.java.nio.file.TAddressBasedBuffer) buffer).getDataAddress() : null;
	}

	/** address of element `position` of a direct or array-backed buffer; null if neither */
	public static Address address(TBuffer buffer) {
		if (buffer instanceof TByteBufferNative) {
			TByteBufferNative b = (TByteBufferNative) buffer;
			return b.address.add(b.position);
		}
		if (buffer instanceof TFloatBufferNative) {
			TFloatBufferNative b = (TFloatBufferNative) buffer;
			return b.address.add(b.position * 4);
		}
		if (buffer instanceof TShortBufferNative) {
			TShortBufferNative b = (TShortBufferNative) buffer;
			return b.address.add(b.position * 2);
		}
		if (buffer instanceof TIntBufferNative) {
			TIntBufferNative b = (TIntBufferNative) buffer;
			return b.address.add(b.position * 4);
		}
		if (buffer instanceof TByteBuffer && ((TByteBuffer) buffer).hasArray()) {
			TByteBuffer b = (TByteBuffer) buffer;
			return Address.ofData(b.array()).add(b.arrayOffset() + b.position);
		}
		if (buffer instanceof TFloatBuffer && ((TFloatBuffer) buffer).hasArray()) {
			TFloatBuffer b = (TFloatBuffer) buffer;
			return Address.ofData(b.array()).add((b.arrayOffset() + b.position) * 4);
		}
		if (buffer instanceof TShortBuffer && ((TShortBuffer) buffer).hasArray()) {
			TShortBuffer b = (TShortBuffer) buffer;
			return Address.ofData(b.array()).add((b.arrayOffset() + b.position) * 2);
		}
		if (buffer instanceof TIntBuffer && ((TIntBuffer) buffer).hasArray()) {
			TIntBuffer b = (TIntBuffer) buffer;
			return Address.ofData(b.array()).add((b.arrayOffset() + b.position) * 4);
		}
		return null;
	}
}
