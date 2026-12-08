// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.cast;

import java.io.Closeable;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.GeneralSecurityException;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.security.spec.X509EncodedKeySpec;
import java.util.Arrays;
import java.util.List;
import java.util.Set;
import javax.crypto.Cipher;
import javax.crypto.KeyAgreement;
import javax.crypto.Mac;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/** Android API 33+ sender for lxproto.h. Construct one client per cast.
 * All methods that use the network are blocking and belong on workers.
 * close() may run on another thread, including during connection or writes. */
public final class Lxc2Client implements Closeable {
    public static final int PORT = 7330;
    private static final int MAX_RECORD = 2 << 20;
    private static final SecureRandom RANDOM = new SecureRandom();
    // RFC 8410 SubjectPublicKeyInfo for a 32-byte X25519 public key.
    private static final byte[] SPKI = {48,42,48,5,6,3,43,101,110,3,33,0};
    private static final String[] ERRORS = {"OK", "Unpaired", "Receiver busy",
            "Too many attempts or recently refused", "Version mismatch", "Pairing expired",
            "Incorrect PIN", "Pairing refused or timed out", "Pairing disabled"};

    public interface PairStore {
        byte[] load(String receiverIdHex);
        void save(String receiverIdHex, byte[] pairKey);
    }
    public interface PinPrompt { String request(String receiverName) throws IOException; }
    public interface Events {
        default void onIdr() {}
        default void onStats(String text) {}
        default void onShown(long ptsUs) {}
        default void onClosed(String reason) {}
    }
    public static final class Receiver {
        public final String host, id, name;
        public final int port;
        Receiver(String host, int port, String id, String name) {
            this.host=host;
            this.port=port;
            this.id=id;
            this.name=name;
        }
    }

    private final byte[] cid, name;
    private final PairStore store;
    private final Events events;
    private final Object writes = new Object();
    private volatile boolean closed, active;
    private boolean started;
    private volatile Socket socket;
    private DataInputStream input;
    private DataOutputStream output;
    private Cipher tx, rx;
    private SecretKeySpec txKey, rxKey;
    private long txCounter, rxCounter;
    private int seq;
    private volatile long writingSince;
    private int pcmFrameBytes;

    public Lxc2Client(byte[] clientId16, String deviceName, PairStore store, Events events) {
        if (clientId16 == null || clientId16.length != 16 || store == null || deviceName == null)
            throw new IllegalArgumentException("Expected a client ID (16 bytes), name and private pair store");
        this.cid = clientId16.clone();
        this.name = deviceName.getBytes(StandardCharsets.UTF_8);
        if (name.length == 0 || name.length > 64) throw new IllegalArgumentException("Name must be 1–64 UTF-8 bytes");
        this.store = store;
        this.events = events == null ? new Events() {} : events;
    }

    public static List<Receiver> discover(int timeoutMs) throws IOException {
        return Lxc2Discovery.find(null, timeoutMs);
    }
    static List<Receiver> discover(Set<InetAddress> targets, int timeoutMs) throws IOException {
        return Lxc2Discovery.find(targets, timeoutMs);
    }

    /** Start with a saved receiver identity when available. The prompt runs only for new pairing.
     * The application owns the UI prompt and must release it if the session is cancelled. */
    public void connect(String host, int port, PinPrompt prompt) throws IOException {
        connect(host, port, null, prompt);
    }
    /** Require the handshake to return the receiver selected in the discovery list. */
    public void connect(Receiver receiver, PinPrompt prompt) throws IOException {
        connect(receiver.host, receiver.port, receiver.id, prompt);
    }
    private void connect(String host, int port, String expectedId, PinPrompt prompt) throws IOException {
        synchronized (this) {
            if (started || closed) throw new IOException("This cast session has already been used");
            started = true;
        }
        try {
            // A session hello tells us the cryptographic receiver ID even after DHCP changes.
            if (!handshake(host, port, false, expectedId, prompt) && !handshake(host, port, true, expectedId, prompt))
                throw new IOException("Pairing failed");
            socket.setSoTimeout(12000);  // a healthy receiver emits encrypted stats every second
            synchronized (this) {
                if (closed) throw new IOException("Cast cancelled");
                active = true;
            }
            daemon("LuxCast feedback", this::readFeedback);
            daemon("LuxCast heartbeat", this::heartbeat);
            daemon("LuxCast write timeout", this::watchWrites);
        } catch (GeneralSecurityException e) {
            close();
            throw new IOException("LXC2 authentication or cipher unavailable", e);
        } catch (RuntimeException | IOException e) {
            close();
            throw e;
        }
    }

    private boolean handshake(String host, int port, boolean pair, String expectedId, PinPrompt prompt)
            throws IOException, GeneralSecurityException {
        Socket next = new Socket();
        synchronized (this) {
            if (closed) { next.close(); throw new IOException("Cast cancelled"); }
            socket = next;
        }
        boolean success = false;
        try {
            next.connect(new InetSocketAddress(host, port), 8000);
            next.setTcpNoDelay(true);
            next.setSoTimeout(10000);
            input = new DataInputStream(next.getInputStream());
            output = new DataOutputStream(next.getOutputStream());
            byte[] cn = new byte[16];
            RANDOM.nextBytes(cn);
            output.write(ByteBuffer.allocate(40 + name.length).put(ascii("LXC2")).put((byte)1)
                    .put((byte)(pair ? 1 : 0)).put((byte)2).put(cid).put(cn).put((byte)name.length).put(name).array());
            if (!MessageDigest.isEqual(read(4), ascii("LXS2")) || input.readUnsignedByte() != 1)
                throw new IOException("Incompatible LuxCast receiver");
            int status = input.readUnsignedByte();
            byte[] sid = read(16), sn = read(16);
            int n = input.readUnsignedByte();
            if (n>64) throw new IOException("Invalid receiver name");
            String receiverName = new String(read(n), StandardCharsets.UTF_8);
            String id = hex(sid);
            if (expectedId != null && !expectedId.equals(id)) throw new IOException("Selected receiver identity changed");
            if (!pair && status == 1) return false;
            checkStatus(status);
            byte[] key;
            if (pair) {
                String pin = prompt == null ? null : prompt.request(receiverName);
                if (pin == null || !pin.matches("[0-9]{6}")) throw new IOException("Pairing requires the six-digit projector PIN");
                key = pair(pin, sid, cn, sn);
                store.save(id, key.clone());
            } else {
                key = store.load(id);
                if (key == null) return false;
                if (key.length != 32) throw new IOException("Invalid saved pairing");
                output.write(mac(key, "LXC2 auth c", cid, sid, cn, sn));
                status = input.readUnsignedByte();
                if (status == 5) return false;
                checkStatus(status);
                proof(mac(key, "LXC2 auth s", cid, sid, cn, sn));
            }
            tx = cipher();
            rx = cipher();
            txKey = new SecretKeySpec(mac(key,"LXC2 key c2s",cn,sn),"ChaCha20");
            rxKey = new SecretKeySpec(mac(key,"LXC2 key s2c",cn,sn),"ChaCha20");
            success = true;
            return true;
        } finally {
            if (!success) next.close();
        }
    }

    private byte[] pair(String pin, byte[] sid, byte[] cn, byte[] sn) throws IOException, GeneralSecurityException {
        byte[] digits = ascii(pin);
        KeyPair keys = KeyPairGenerator.getInstance("XDH").generateKeyPair();
        byte[] encoded = keys.getPublic().getEncoded();
        if (encoded.length != SPKI.length + 32 || !Arrays.equals(SPKI, Arrays.copyOf(encoded, SPKI.length)))
            throw new IOException("XDH provider did not produce an X25519 public key");
        byte[] xc = Arrays.copyOfRange(encoded,SPKI.length,encoded.length);
        output.write(xor(xc, mask("c",digits,sid,cn,sn)));
        byte[] xs = xor(read(32), mask("s",digits,sid,cn,sn));
        byte[] remote = ByteBuffer.allocate(encoded.length).put(SPKI).put(xs).array();
        KeyAgreement agreement = KeyAgreement.getInstance("XDH");
        agreement.init(keys.getPrivate());
        agreement.doPhase(KeyFactory.getInstance("XDH").generatePublic(new X509EncodedKeySpec(remote)),true);
        byte[] z = agreement.generateSecret();
        if (MessageDigest.isEqual(z, new byte[32])) throw new IOException("Invalid pairing public key");
        byte[] k = mac(z, "LXC2 pair", cid, sid, cn, sn, xc, xs, digits);
        Arrays.fill(z,(byte)0);
        output.write(mac(k,"LXC2 confirm c",cn,sn));
        checkStatus(input.readUnsignedByte());
        proof(mac(k,"LXC2 confirm s",cn,sn));
        return k;
    }

    private void proof(byte[] expected) throws IOException {
        if (!MessageDigest.isEqual(expected, read(32))) throw new IOException("Receiver authentication failed");
    }
    private byte[] mask(String direction, byte[] digits, byte[] sid, byte[] cn, byte[] sn) throws GeneralSecurityException {
        MessageDigest d = MessageDigest.getInstance("SHA-256");
        for (byte[] part : new byte[][]{ascii("LXC2 mask "+direction),digits,cid,sid,cn,sn}) d.update(part);
        byte[] m = d.digest();
        m[31] &= 0x7f;
        return m;
    }
    private static byte[] xor(byte[] key, byte[] mask) {
        byte[] out = new byte[32];
        for (int i=0;i<32;i++) out[i] = (byte)(key[i]^mask[i]);
        return out;
    }
    private static void checkStatus(int status) throws IOException {
        if (status != 0) throw new IOException(status<ERRORS.length ? ERRORS[status] : "Receiver error "+status);
    }
    private static byte[] ascii(String value) { return value.getBytes(StandardCharsets.US_ASCII); }
    private static String hex(byte[] value) {
        char[] digits = "0123456789abcdef".toCharArray();
        StringBuilder result = new StringBuilder(value.length*2);
        for (byte b : value) result.append(digits[(b&255)>>>4]).append(digits[b&15]);
        return result.toString();
    }
    private static byte[] mac(byte[] key,String label,byte[]... parts) throws GeneralSecurityException {
        Mac mac=Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key,"HmacSHA256"));
        mac.update(ascii(label));
        for(byte[] part : parts) mac.update(part);
        return mac.doFinal();
    }
    private static Cipher cipher() throws GeneralSecurityException {
        // Conscrypt names the AEAD differently from SunJCE.
        try { return Cipher.getInstance("ChaCha20/Poly1305/NoPadding"); }
        catch (GeneralSecurityException e) { return Cipher.getInstance("ChaCha20-Poly1305"); }
    }
    private byte[] read(int n) throws IOException {
        byte[] data=new byte[n]; input.readFully(data); return data;
    }
    private static byte[] crypt(Cipher cipher,int mode,SecretKeySpec key,long counter,byte[] header,byte[] data)
            throws GeneralSecurityException {
        cipher.init(mode,key,new IvParameterSpec(ByteBuffer.allocate(12).putInt(0).putLong(counter).array()));
        cipher.updateAAD(header);
        return cipher.doFinal(data);
    }

    public void configureVideo(int width,int height,int fps) throws IOException {
        if (width<=0 || width>1920 || height<=0 || height>1080 || fps<1 || fps>60)
            throw new IllegalArgumentException("Unsupported H.264 geometry");
        send(ByteBuffer.allocate(8).put((byte)1).put((byte)1).putShort((short)width)
                .putShort((short)height).putShort((short)fps).array());
    }
    public void configurePcm(int rate,int channels) throws IOException {
        if (rate!=48000 || (channels!=1 && channels!=2)) throw new IllegalArgumentException("Expected 48 kHz mono/stereo PCM");
        synchronized(writes) {
            send(ByteBuffer.allocate(8).put((byte)3).put((byte)1).putInt(rate).put((byte)channels).put((byte)0).array());
            pcmFrameBytes=channels*2;
        }
    }
    /** An access unit in Annex-B order. Include the encoder SPS/PPS with each IDR. */
    public void sendVideo(byte[] annexB,boolean key,long ptsUs) throws IOException {
        if (annexB.length<4 || annexB.length>MAX_RECORD || annexB[0]!=0 || annexB[1]!=0 ||
                (annexB[2]!=1 && (annexB[2]!=0 || annexB[3]!=1)))
            throw new IllegalArgumentException("Expected an H.264 Annex-B access unit");
        synchronized(writes) {
            send(ByteBuffer.allocate(14+annexB.length).put((byte)2).putInt(++seq).putLong(ptsUs)
                    .put((byte)(key ? 1 : 0)).put(annexB).array());
        }
    }
    public void sendPcm(byte[] pcm,int n,long ptsUs) throws IOException {
        synchronized(writes) {
            if (pcmFrameBytes==0 || n<=0 || n>pcm.length || n>MAX_RECORD || n%pcmFrameBytes!=0)
                throw new IllegalArgumentException("Incomplete PCM audio frames");
            send(ByteBuffer.allocate(9+n).put((byte)4).putLong(ptsUs).put(pcm,0,n).array());
        }
    }
    private void send(byte[] data) throws IOException {
        synchronized(writes) {
            if (!active || closed) throw new IOException("Cast session is closed");
            try {
                writingSince=System.nanoTime();
                byte[] header=ByteBuffer.allocate(4).putInt(data.length+16).array();
                byte[] encrypted=crypt(tx,Cipher.ENCRYPT_MODE,txKey,txCounter++,header,data);
                output.write(header);
                output.write(encrypted);
            } catch (GeneralSecurityException | IOException e) {
                end("Cast write failed");
                throw new IOException("Cast write failed",e);
            } finally { writingSince=0; }
        }
    }
    private void readFeedback() {
        String reason="Receiver closed";
        try {
            while (!closed) {
                byte[] header = read(4);
                int n=ByteBuffer.wrap(header).getInt();
                if(n<17 || n>MAX_RECORD+64) throw new IOException("Invalid receiver record size");
                byte[] plain=crypt(rx,Cipher.DECRYPT_MODE,rxKey,rxCounter++,header,read(n));
                switch(plain[0]&255) {
                    case 0x83:
                        if(plain.length!=17) throw new IOException("Invalid presentation receipt");
                        events.onShown(ByteBuffer.wrap(plain,1,8).getLong());
                        break;
                    case 0x84: events.onIdr(); break;
                    case 0x85: events.onStats(new String(plain,1,plain.length-1,StandardCharsets.UTF_8)); break;
                    case 0x86:
                        reason = plain.length>=2 && plain[1]==2 ? "Another sender took over" : "Stopped by receiver";
                        return;
                    default: break; // ACK and PONG do not require replies.
                }
            }
        } catch (EOFException ignored) {
            // orderly remote close
        } catch (IOException | GeneralSecurityException | RuntimeException e) {
            reason="Receiver feedback failed: "+e.getClass().getSimpleName();
        } finally { end(reason); }
    }
    private void heartbeat() {
        try {
            while(!closed) {
                Thread.sleep(1000);
                if (!closed) send(ByteBuffer.allocate(9).put((byte)5).putLong(System.nanoTime()/1000).array());
            }
        } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
          catch (IOException ignored) { /* send already ends the connection */ }
    }
    private void watchWrites() {
        try {
            while(!closed) {
                Thread.sleep(500);
                long since=writingSince;
                if(since!=0 && System.nanoTime()-since>5000000000L) end("Receiver write timeout");
            }
        } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
    }
    private static void daemon(String name,Runnable task) {
        Thread thread=new Thread(task,name);
        thread.setDaemon(true);
        thread.start();
    }
    private void end(String reason) {
        boolean notify;
        synchronized(this) {
            if (closed) return;
            closed=true;
            notify=active;
            active=false;
        }
        Socket s=socket;
        if(s!=null) try { s.close(); } catch(IOException ignored) {}
        if(notify) events.onClosed(reason);
    }
    @Override public void close() { end("Cast ended"); }
}
