package org.luxmips.cast;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioPlaybackCaptureConfiguration;
import android.media.AudioRecord;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaFormat;
import android.media.projection.MediaProjection;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicBoolean;

/** Encodes the shared content as H.264 1280x720 at 30 fps (2.8 Mbit/s, a key frame every second,
 * no B-frames) and captured playback audio as 48 kHz stereo PCM, and sends both through
 * Lxc2Client. stop() may be called from any thread. */
final class ProjectionEncoder {
    static final int WIDTH = 1280, HEIGHT = 720, FPS = 30;
    private static final int RATE = 48000, CHANNELS = 2;
    private final MediaProjection projection;
    private final Lxc2Client client;
    private final int density;
    private final boolean audio;
    private final AtomicBoolean stopped = new AtomicBoolean();
    private final AtomicBoolean keyRequested = new AtomicBoolean();
    private final Handler main = new Handler(Looper.getMainLooper());
    private volatile AudioRecord recorder;
    private final MediaProjection.Callback callback = new MediaProjection.Callback() {
        @Override public void onStop() { stop(); }
    };

    ProjectionEncoder(Context ctx, MediaProjection projection, Lxc2Client client, boolean audio) {
        this.projection = projection;
        this.client = client;
        this.audio = audio;
        density = ctx.getResources().getDisplayMetrics().densityDpi;
    }

    void requestKeyFrame() { keyRequested.set(true); }

    void stop() {
        if (stopped.compareAndSet(false, true)) {
            // Closing the transport also wakes a video or audio write blocked by a lost receiver.
            client.close();
            AudioRecord r = recorder;
            if (r != null) try { r.stop(); } catch (IllegalStateException ignored) { }
        }
    }

    void run() throws IOException {
        MediaCodec codec = null;
        Surface surface = null;
        VirtualDisplay display = null;
        Thread audioThread = null;
        projection.registerCallback(callback, main);
        try {
            if (stopped.get()) return;
            MediaFormat format = MediaFormat.createVideoFormat("video/avc", WIDTH, HEIGHT);
            format.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
            format.setInteger(MediaFormat.KEY_BIT_RATE, 2800000);
            format.setInteger(MediaFormat.KEY_FRAME_RATE, FPS);
            format.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, FPS);
            format.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 250000);
            format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1);
            format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
            codec = MediaCodec.createEncoderByType("video/avc");
            codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            surface = codec.createInputSurface();
            codec.start();
            client.configureVideo(WIDTH, HEIGHT, FPS);
            display = projection.createVirtualDisplay("LuxMIPS", WIDTH, HEIGHT, density,
                    DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, surface, null, main);
            if (display == null) throw new IOException("Android could not create the shared display");
            if (audio) {
                audioThread = new Thread(this::captureAudio, "luxcast-playback-audio");
                audioThread.start();
            }
            encode(codec);
        } finally {
            stop();
            if (audioThread != null) try { audioThread.join(1500); }
            catch (InterruptedException e) { Thread.currentThread().interrupt(); }
            if (display != null) display.release();
            if (codec != null) {
                try { codec.stop(); } catch (IllegalStateException ignored) { }
                codec.release();
            }
            if (surface != null) surface.release();
            projection.unregisterCallback(callback);
            projection.stop();
        }
    }

    private void encode(MediaCodec codec) throws IOException {
        byte[] config = new byte[0];
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        Long timestampOffset = null;
        while (!stopped.get()) {
            if (keyRequested.getAndSet(false)) {
                Bundle request = new Bundle();
                request.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
                codec.setParameters(request);
            }
            int idx = codec.dequeueOutputBuffer(info, 30000);
            if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                MediaFormat f = codec.getOutputFormat();
                ByteArrayOutputStream csd = new ByteArrayOutputStream();
                for (String key : new String[]{"csd-0", "csd-1"}) {
                    ByteBuffer b = f.getByteBuffer(key);
                    if (b != null) append(csd, annexB(copy(b.duplicate())));
                }
                config = csd.toByteArray();
            } else if (idx >= 0) {
                try {
                    ByteBuffer b = codec.getOutputBuffer(idx);
                    if (b != null && info.size > 0) {
                        b.position(info.offset).limit(info.offset + info.size);
                        byte[] frame = annexB(copy(b));
                        if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            if (config.length == 0) config = frame;
                        } else {
                            boolean key = (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
                            if (key && config.length > 0) {
                                byte[] both = Arrays.copyOf(config, config.length + frame.length);
                                System.arraycopy(frame, 0, both, config.length, frame.length);
                                frame = both;
                            }
                            // Audio is stamped with System.nanoTime(). Keep encoder timestamps that
                            // already use that clock; otherwise shift them onto it once.
                            long now = System.nanoTime() / 1000;
                            if (timestampOffset == null) timestampOffset =
                                    Math.abs(now - info.presentationTimeUs) < 5000000 ? 0L : now - info.presentationTimeUs;
                            client.sendVideo(frame, key, timestampOffset + info.presentationTimeUs);
                        }
                    }
                    if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) return;
                } finally { codec.releaseOutputBuffer(idx, false); }
            }
        }
    }

    private static byte[] copy(ByteBuffer buffer) {
        byte[] out = new byte[buffer.remaining()];
        buffer.get(out);
        return out;
    }

    private static void append(ByteArrayOutputStream out, byte[] bytes) {
        out.write(bytes, 0, bytes.length);
    }

    // Android AVC codecs normally return Annex B. Also accept length-prefixed access units.
    static byte[] annexB(byte[] data) throws IOException {
        if (data.length >= 3 && data[0] == 0 && data[1] == 0 &&
                (data[2] == 1 || (data[2] == 0 && data.length >= 4 && data[3] == 1))) return data;
        int offset = 0;
        while (offset + 4 <= data.length) {
            int length = ByteBuffer.wrap(data, offset, 4).getInt();
            if (length <= 0 || length > data.length - offset - 4) throw new IOException("Invalid AVC access unit");
            data[offset] = data[offset + 1] = data[offset + 2] = 0;
            data[offset + 3] = 1;
            offset += 4 + length;
        }
        if (offset != data.length || offset == 0) throw new IOException("Truncated AVC access unit");
        return data;
    }

    private void captureAudio() {
        AudioRecord r = null;
        try {
            int channels = AudioFormat.CHANNEL_IN_STEREO;
            int min = AudioRecord.getMinBufferSize(RATE, channels, AudioFormat.ENCODING_PCM_16BIT);
            if (min <= 0) return;
            AudioPlaybackCaptureConfiguration capture = new AudioPlaybackCaptureConfiguration.Builder(projection)
                    .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                    .addMatchingUsage(AudioAttributes.USAGE_GAME)
                    .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN).build();
            AudioFormat format = new AudioFormat.Builder().setSampleRate(RATE).setChannelMask(channels)
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build();
            r = new AudioRecord.Builder().setAudioFormat(format).setBufferSizeInBytes(Math.max(min * 2, 15360))
                    .setAudioPlaybackCaptureConfig(capture).build();
            recorder = r;
            if (stopped.get()) return;
            r.startRecording();
            client.configurePcm(RATE, CHANNELS);
            byte[] packet = new byte[3840]; // 20 milliseconds of stereo S16LE.
            long start = 0, samples = 0;
            boolean receivedAudio = false;
            while (!stopped.get()) {
                int n = r.read(packet, 0, packet.length, AudioRecord.READ_BLOCKING);
                if (n <= 0 || (n % 4) != 0) return;
                if (samples == 0) start = System.nanoTime() / 1000 - (n / 4) * 1000000L / RATE;
                client.sendPcm(packet, n, start + samples * 1000000L / RATE);
                if (!receivedAudio) {
                    for (int i = 0; i + 1 < n; i += 2) {
                        int amplitude = (short)((packet[i] & 255) | (packet[i + 1] << 8));
                        if (Math.abs(amplitude) > 128) {
                            android.util.Log.i("LuxCast", "Sent non-silent playback audio");
                            receivedAudio = true;
                            break;
                        }
                    }
                }
                samples += n / 4;
            }
        } catch (IOException e) { stop(); }
        catch (RuntimeException e) { android.util.Log.i("LuxCast", "Playback audio unavailable"); }
        finally {
            recorder = null;
            if (r != null) {
                try { r.stop(); } catch (IllegalStateException ignored) { }
                r.release();
            }
        }
    }
}
