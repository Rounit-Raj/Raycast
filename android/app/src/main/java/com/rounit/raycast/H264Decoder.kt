package com.rounit.raycast

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.SystemClock
import android.util.Log
import android.view.Surface
import java.util.concurrent.ConcurrentHashMap
import kotlin.concurrent.thread

class H264Decoder(private val surface: Surface) : PacketSink {

    companion object {
        private const val MIME = MediaFormat.MIMETYPE_VIDEO_AVC
        private const val WIDTH = 1920
        private const val HEIGHT = 1080
        private const val INPUT_TIMEOUT_US = 100_000L
        private const val OUTPUT_TIMEOUT_US = 10_000L
    }

    private lateinit var codec: MediaCodec
    private var outThread: Thread? = null
    @Volatile private var running = false

    // pts -> time the packet was queued, to measure input-to-output time
    private val queuedAtNs = ConcurrentHashMap<Long, Long>()
    @Volatile private var queued = 0L
    @Volatile private var stalls = 0L
    @Volatile private var errors = 0L

    fun start() {
        val c = MediaCodec.createDecoderByType(MIME)
        try {
            val info = c.codecInfo
            val caps = info.getCapabilitiesForType(MIME)
            Log.i(
                TAG,
                "decoder: ${c.name} hw=${info.isHardwareAccelerated} " +
                    "lowLatencyFeature=${caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)}"
            )
            val format = MediaFormat.createVideoFormat(MIME, WIDTH, HEIGHT)
            format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            c.configure(format, surface, null, 0)
            c.start()
        } catch (e: Exception) {
            c.release()
            throw e
        }
        codec = c
        running = true
        outThread = thread(name = "raycast-dec-out") { drainOutput() }
    }

    // Called on the network thread; data is copied into the codec's input buffer before returning.
    override fun onPacket(data: ByteArray, len: Int, ptsUs: Long, key: Boolean) {
        try {
            val idx = codec.dequeueInputBuffer(INPUT_TIMEOUT_US)
            if (idx < 0) {
                stalls++
                Log.w(TAG, "decoder input stall: dropped packet pts_us=$ptsUs")
                return
            }
            val buf = codec.getInputBuffer(idx)!!
            if (buf.capacity() < len) {
                errors++
                Log.e(TAG, "packet $len bytes larger than input buffer ${buf.capacity()}, dropped")
                codec.queueInputBuffer(idx, 0, 0, ptsUs, 0)
                return
            }
            buf.clear()
            buf.put(data, 0, len)
            queuedAtNs[ptsUs] = SystemClock.elapsedRealtimeNanos()
            val flags = if (key) MediaCodec.BUFFER_FLAG_KEY_FRAME else 0
            codec.queueInputBuffer(idx, 0, len, ptsUs, flags)
            queued++
        } catch (e: IllegalStateException) {
            errors++
            Log.e(TAG, "decoder input error", e)
        }
    }

    override fun onEnd(reason: String) {
        try {
            val idx = codec.dequeueInputBuffer(INPUT_TIMEOUT_US)
            if (idx >= 0) {
                codec.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
            }
        } catch (e: IllegalStateException) {
            Log.e(TAG, "decoder EOS error", e)
        }
    }

    private fun drainOutput() {
        val info = MediaCodec.BufferInfo()
        val latenciesUs = ArrayList<Long>()
        var rendered = 0L
        var missing = 0L
        val t0 = SystemClock.elapsedRealtime()
        while (running) {
            val idx = try {
                codec.dequeueOutputBuffer(info, OUTPUT_TIMEOUT_US)
            } catch (e: IllegalStateException) {
                Log.e(TAG, "decoder output error", e)
                break
            }
            val nowNs = SystemClock.elapsedRealtimeNanos()
            if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                Log.i(TAG, "decoder output format: ${codec.outputFormat}")
            } else if (idx >= 0) {
                val isFrame = info.size > 0
                codec.releaseOutputBuffer(idx, isFrame)
                if (isFrame) {
                    rendered++
                    val q = queuedAtNs.remove(info.presentationTimeUs)
                    if (q != null) latenciesUs.add((nowNs - q) / 1000) else missing++
                    if (rendered == 1L || rendered % 100 == 0L) {
                        val t = SystemClock.elapsedRealtime() - t0
                        Log.i(TAG, "frame #$rendered rendered pts_us=${info.presentationTimeUs} t=${t}ms")
                    }
                }
                if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) {
                    latenciesUs.sort()
                    val n = latenciesUs.size
                    val median = if (n > 0) latenciesUs[n / 2] else -1
                    val p95 = if (n > 0) latenciesUs[minOf(n - 1, n * 95 / 100)] else -1
                    val max = if (n > 0) latenciesUs[n - 1] else -1
                    Log.i(
                        TAG,
                        "decoder done: queued=$queued rendered=$rendered stalls=$stalls errors=$errors " +
                            "pts_lookup_missing=$missing in->out median=${median}us p95=${p95}us max=${max}us"
                    )
                    break
                }
            }
        }
    }

    fun stop() {
        running = false
        outThread?.join(1000)
        outThread = null
        try { codec.stop() } catch (e: IllegalStateException) { Log.e(TAG, "codec stop", e) }
        codec.release()
        queuedAtNs.clear()
    }
}
