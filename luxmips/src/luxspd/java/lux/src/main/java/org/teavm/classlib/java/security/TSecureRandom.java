package org.teavm.classlib.java.security;

import com.luxmips.spd.LuxNative;
import org.teavm.classlib.java.util.TRandom;
import org.teavm.interop.Address;

/** luxspd: shadows TeaVM's java.security.SecureRandom (JavaScript-only there) with bytes from
 *  /dev/urandom (ls_urandom). SPD uses it for MissileWeapon set ids. */
public class TSecureRandom extends TRandom {
	public TSecureRandom() { }
	public TSecureRandom(byte[] seed) { }

	public static TSecureRandom getInstance(String algorithm) throws TNoSuchAlgorithmException {
		return new TSecureRandom();
	}

	public String getAlgorithm() { return "NativePRNG"; }
	public void setSeed(byte[] seed) { }
	public void reseed() { }

	@Override
	protected int next(int bits) {
		byte[] b = new byte[4];
		nextBytes(b);
		int val = (b[0] & 0xFF) << 24 | (b[1] & 0xFF) << 16 | (b[2] & 0xFF) << 8 | (b[3] & 0xFF);
		return val >>> (32 - bits);
	}

	@Override
	public void nextBytes(byte[] bytes) {
		if (bytes.length > 0) LuxNative.urandom(Address.ofData(bytes), bytes.length);
	}

	@Override
	public int nextInt() { return next(32); }

	@Override
	public double nextDouble() { return (((long) next(26) << 27) + next(27)) / (double) (1L << 53); }

	public static byte[] getSeed(int numBytes) { return new TSecureRandom().generateSeed(numBytes); }

	public byte[] generateSeed(int numBytes) {
		byte[] bytes = new byte[numBytes];
		nextBytes(bytes);
		return bytes;
	}
}
