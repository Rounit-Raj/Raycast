package com.rounit.raycast

import android.os.SystemClock
import android.util.Log
import java.io.IOException
import java.io.InputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.concurrent.thread

const val TAG = "Raycast"

interface PacketSink {
    // data is only valid during the call (the buffer is reused); len is the payload length.
    fun onPacket(data: ByteArray, len: Int, ptsUs: Long, key: Boolean)
    fun onEnd(reason: String)
}

class PacketClient(
    private val host: String,
    private val port: Int,
    private val sink: PacketSink,
) {

    companion object {
        private const val HEADER_SIZE = 13
        private const val MAX_PAYLOAD = 4 * 1024 * 1024
    }

    @Volatile private var socket: Socket? = null
    @Volatile private var stopping = false
    private var worker: Thread? = null

    fun start() {
        stopping = false
        worker = thread(name = "raycast-net") { runClient() }
    }

    fun stop() {
        stopping = true
        try { socket?.close() } catch (_: IOException) {}
        worker?.join(1000)
        worker = null
    }

    // Returns the number of bytes read; less than len means the stream ended.
    private fun readFully(input: InputStream, buf: ByteArray, len: Int): Int {
        var off = 0
        while (off < len) {
            val n = input.read(buf, off, len - off)
            if (n < 0) break
            off += n
        }
        return off
    }

    // Index of the first byte after an Annex B start code, or -1.
    private fun startCodeEnd(p: ByteArray, len: Int): Int = when {
        len >= 4 && p[0] == 0.toByte() && p[1] == 0.toByte() &&
            p[2] == 0.toByte() && p[3] == 1.toByte() -> 4
        len >= 3 && p[0] == 0.toByte() && p[1] == 0.toByte() && p[2] == 1.toByte() -> 3
        else -> -1
    }

    private fun runClient() {
        val sock = Socket()
        socket = sock
        if (stopping) {
            sock.close()
            return
        }
        var packets = 0L
        var keyframes = 0L
        var bytes = 0L
        var lastPts = -1L
        var reason = "eof"
        val t0 = SystemClock.elapsedRealtime()
        try {
            sock.connect(InetSocketAddress(host, port), 3000)
            Log.i(TAG, "connected to $host:$port")
            val input = sock.getInputStream().buffered(256 * 1024)
            val hdr = ByteArray(HEADER_SIZE)
            val hb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN)
            var payload = ByteArray(256 * 1024)
            while (true) {
                val n = readFully(input, hdr, HEADER_SIZE)
                if (n == 0) break
                if (n < HEADER_SIZE) {
                    reason = "truncated header ($n of $HEADER_SIZE bytes)"
                    break
                }
                val len = hb.getInt(0).toLong() and 0xFFFFFFFFL
                val pts = hb.getLong(4)
                val flags = hdr[12].toInt() and 0xFF
                if (len == 0L || len > MAX_PAYLOAD) {
                    reason = "protocol error: payload_length $len"
                    break
                }
                if ((flags and 0xFE) != 0) {
                    reason = "protocol error: reserved flag bits set (flags=$flags)"
                    break
                }
                val plen = len.toInt()
                if (payload.size < plen) payload = ByteArray(plen)
                val got = readFully(input, payload, plen)
                if (got < plen) {
                    reason = "truncated payload ($got of $plen bytes)"
                    break
                }
                val nalIdx = startCodeEnd(payload, plen)
                if (nalIdx < 0 || nalIdx >= plen) {
                    reason = "protocol error: no Annex B start code"
                    break
                }
                if (pts < lastPts) {
                    reason = "protocol error: pts went backwards ($lastPts -> $pts)"
                    break
                }
                val nalType = payload[nalIdx].toInt() and 0x1F
                val key = (flags and 1) != 0
                packets++
                bytes += plen
                if (key) keyframes++
                lastPts = pts
                if (packets <= 10 || key || packets % 100 == 0L) {
                    val t = SystemClock.elapsedRealtime() - t0
                    Log.i(TAG, "pkt #$packets len=$plen pts_us=$pts key=$key first_nal=$nalType t=${t}ms")
                }
                sink.onPacket(payload, plen, pts, key)
            }
        } catch (e: IOException) {
            reason = if (stopping) "stopped" else "io error: ${e.javaClass.simpleName}: ${e.message}"
        } finally {
            try { sock.close() } catch (_: IOException) {}
            val t = SystemClock.elapsedRealtime() - t0
            Log.i(TAG, "done: packets=$packets keyframes=$keyframes payload_bytes=$bytes last_pts_us=$lastPts elapsed=${t}ms reason=$reason")
            sink.onEnd(reason)
        }
    }
}
