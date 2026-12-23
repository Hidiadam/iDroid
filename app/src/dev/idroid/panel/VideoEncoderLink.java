// SPDX-License-Identifier: GPL-3.0-or-later

package dev.idroid.panel;

import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.net.LocalSocket;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;

import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.util.Arrays;
import java.util.concurrent.Semaphore;

/**
 * Camera socket modes 8 (AVC, camera recordings) and 9 (HEVC, the screen that iOS sends to an
 * AirPlay receiver). One NV12 frame in, one access unit out, all integers big-endian.
 */
final class VideoEncoderLink {
    private static final String TAG = "iDroidEncoder";
    private static final int NV12 = MediaCodecInfo.CodecCapabilities.COLOR_FormatYUV420SemiPlanar;
    private final MediaCodec codec;
    private final MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
    private final int width, height, stride, slice;
    private final byte[] pixels;
    private byte[] encoded = new byte[65536];
    private final Semaphore queued = new Semaphore(0);
    private final boolean screen;
    private final int rate;

    static void serve(LocalSocket socket, boolean screen) throws IOException {
        if (Build.VERSION.SDK_INT < 29) return;
        DataInputStream in = new DataInputStream(new LocalSocketInput(socket.getInputStream()));
        DataOutputStream out = new DataOutputStream(socket.getOutputStream());
        if (screen) {
            // iOS opens its encoder before it has settled the rates, and sends them with the first
            // frame, if that session gets one. Without an encoder here it is told so at once.
            if (!hasHardware(MediaFormat.MIMETYPE_VIDEO_HEVC)) return;
            out.writeInt(1);
            socket.setSoTimeout(0);
        }
        int w;
        try { w = in.readInt(); }
        catch (EOFException e) { return; }  // a session that had no frame
        int h = in.readInt();
        if (w <= 0 || h <= 0 || w > 4096 || h > 4096 || ((w | h) & 1) != 0) return;
        int rate = screen ? in.readInt() : 30, bits = screen ? in.readInt() : w * h * 9;
        if (rate <= 0 || rate > 240 || bits <= 0) return;
        String mime = screen ? MediaFormat.MIMETYPE_VIDEO_HEVC : MediaFormat.MIMETYPE_VIDEO_AVC;
        MediaFormat format = MediaFormat.createVideoFormat(mime, w, h);
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT, NV12);
        format.setInteger(MediaFormat.KEY_FRAME_RATE, rate);
        format.setInteger(MediaFormat.KEY_BIT_RATE, bits);
        // iOS asks for the key frames of its stream itself, when the receiver has lost one.
        format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, screen ? -1 : 1);
        format.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0);
        format.setInteger(MediaFormat.KEY_LATENCY, 0);
        format.setInteger(MediaFormat.KEY_PRIORITY, 0);
        format.setInteger(MediaFormat.KEY_COLOR_STANDARD, screen
                ? MediaFormat.COLOR_STANDARD_BT709 : MediaFormat.COLOR_STANDARD_BT601_NTSC);
        format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED);
        format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO);
        MediaCodec codec = null;
        try {
            for (MediaCodecInfo entry : new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos()) {
                if (!isHardware(entry, mime)) continue;
                MediaCodecInfo.CodecCapabilities caps = entry.getCapabilitiesForType(mime);
                if (!caps.isFormatSupported(format)) continue;
                // The screen goes out as it is encoded: a moving picture is not to burst past the rate.
                if (screen && caps.getEncoderCapabilities().isBitrateModeSupported(
                        MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR))
                    format.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR);
                codec = MediaCodec.createByCodecName(entry.getName());
                codec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
                codec.start();
                new VideoEncoderLink(codec, w, h, rate, screen).record(socket, in, out);
                return;
            }
        } catch (RuntimeException e) {
            Log.w(TAG, "Hardware " + mime + " unavailable", e);
        } finally {
            if (codec != null) codec.release();
        }
    }

    // A hardware encoder of mime that takes NV12; the size and the rates are checked on the
    // first frame, which brings them.
    private static boolean isHardware(MediaCodecInfo entry, String mime) {
        if (!entry.isEncoder() || entry.isAlias() || !entry.isHardwareAccelerated() || entry.isSoftwareOnly()
                || !Arrays.asList(entry.getSupportedTypes()).contains(mime))
            return false;
        int[] formats = entry.getCapabilitiesForType(mime).colorFormats;
        return Arrays.stream(formats).anyMatch(c -> c == NV12);
    }

    private static boolean hasHardware(String mime) {
        return Arrays.stream(new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos())
                .anyMatch(entry -> isHardware(entry, mime));
    }

    private VideoEncoderLink(MediaCodec codec, int w, int h, int rate, boolean screen) throws IOException {
        this.codec = codec;
        this.rate = rate;
        this.screen = screen;
        width = w;
        height = h;
        MediaFormat layout = codec.getInputFormat();
        stride = layout.getInteger(MediaFormat.KEY_STRIDE, width);
        int rows = layout.getInteger(MediaFormat.KEY_SLICE_HEIGHT, height);
        slice = rows == 0 ? height : rows;
        if (stride < width || slice < height) throw new IOException("Invalid NV12 layout");
        pixels = new byte[w * h * 3 / 2];
    }

    private void record(LocalSocket socket, DataInputStream in, DataOutputStream out) throws IOException {
        // Admit only a codec that actually returns a frame without looking ahead.
        // The guest can still select its software encoder until it receives SPS/PPS.
        Arrays.fill(pixels, 0, width * height, (byte) 16);
        Arrays.fill(pixels, width * height, pixels.length, (byte) 128);
        submit(0);
        receive(0);
        MediaFormat output = codec.getOutputFormat();
        byte[][] sets = screen ? parameterSets(output.getByteBuffer("csd-0"), 32, 33, 34)
                : AvcProtocol.encoderParameterSets(output.getByteBuffer("csd-0"), output.getByteBuffer("csd-1"));
        for (byte[] set : sets) out.writeInt(set.length);
        for (byte[] set : sets) out.write(set);
        // CameraLink bounds the handshake. A paused session can be idle for longer.
        socket.setSoTimeout(0);
        Log.i(TAG, codec.getName() + " ready " + width + "x" + height);
        // Let the next input reach MediaCodec while the previous frame is encoding.
        Thread writer = new Thread(() -> drain(socket, out), "video-encoder");
        writer.start();
        try {
            int frames = 0;
            int request;
            while ((request = in.read()) >= 0) {
                int bits = screen ? in.readInt() : 0;  // a new rate, or 0 for the one it has
                Bundle change = new Bundle();
                if (frames == 0 || request != 0) change.putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0);
                if (bits > 0) change.putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, bits);
                if (!change.isEmpty()) codec.setParameters(change);
                in.readFully(pixels);
                submit(++frames * 1000000L / rate);  // the codec shares its bits out by these
                queued.release();
            }
        } finally {
            // The guest waits for every reply before closing the stream.
            writer.interrupt();
            try { writer.join(); }
            catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        }
    }

    private void drain(LocalSocket socket, DataOutputStream out) {
        int frames = 0;
        try {
            while (true) {
                queued.acquire();
                receive(++frames * 1000000L / rate);
                boolean key = (info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0;
                if (frames == 1 && !key) throw new IOException("The stream needs an IDR");
                out.writeInt(key ? info.size : -info.size);
                out.write(encoded, 0, info.size);
            }
        } catch (InterruptedException done) {
            Thread.currentThread().interrupt();
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "Output failed", e);
            try { socket.shutdownInput(); } catch (IOException ignored) {}
        } finally {
            Log.i(TAG, codec.getName() + " encoded " + frames + " frames");
        }
    }

    private void submit(long pts) throws IOException {
        int index = codec.dequeueInputBuffer(500000);
        if (index < 0) throw new IOException("Input stalled");
        ByteBuffer buffer = codec.getInputBuffer(index);
        if (stride == width && slice == height) {
            buffer.put(pixels);
        } else {
            for (int y = 0; y < height * 3 / 2; y++) {
                buffer.position((y < height ? y : slice + y - height) * stride);
                buffer.put(pixels, y * width, width);
            }
        }
        codec.queueInputBuffer(index, 0, buffer.position(), pts, 0);
    }

    private void receive(long pts) throws IOException {
        for (;;) {
            int index = codec.dequeueOutputBuffer(info, 500000);
            if (index == MediaCodec.INFO_TRY_AGAIN_LATER) throw new IOException("Output stalled");
            if (index < 0) continue;
            try {
                if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) continue;
                if (info.size <= 0 || info.presentationTimeUs != pts) throw new IOException("Delayed output");
                if (info.size > encoded.length) encoded = new byte[info.size];
                codec.getOutputBuffer(index).get(encoded, 0, info.size);
                return;
            } finally {
                codec.releaseOutputBuffer(index, false);
            }
        }
    }

    /** HEVC's VPS, SPS and PPS, which MediaCodec gives as one Annex B buffer. */
    private static byte[][] parameterSets(ByteBuffer data, int... types) throws IOException {
        if (data == null) throw new IOException("No HEVC parameter sets");
        byte[] all = new byte[data.remaining()];
        data.get(all);
        byte[][] sets = new byte[types.length][];
        for (int at = startCode(all, 0); at < all.length; ) {
            int begin = at + 3, end = startCode(all, begin);
            at = end;
            // A four-byte start code's first zero is not the previous unit's.
            while (end > begin && all[end - 1] == 0) --end;
            if (end == begin) continue;
            int type = all[begin] >> 1 & 63;
            for (int i = 0; i < types.length; i++)
                if (type == types[i] && sets[i] == null) sets[i] = Arrays.copyOfRange(all, begin, end);
        }
        for (byte[] set : sets) if (set == null) throw new IOException("Incomplete HEVC parameter sets");
        return sets;
    }

    private static int startCode(byte[] bytes, int from) {
        for (int i = from; i + 3 <= bytes.length; i++)
            if (bytes[i] == 0 && bytes[i + 1] == 0 && bytes[i + 2] == 1) return i;
        return bytes.length;
    }
}
