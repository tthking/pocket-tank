package com.pockettank.app

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import android.os.Process
import java.util.concurrent.atomic.AtomicBoolean

class AudioEngine(private val sampleRate: Int) {
    private val running = AtomicBoolean(false)
    private var worker: Thread? = null

    fun start() {
        if (!running.compareAndSet(false, true)) return
        worker = Thread({
            Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO)
            val minBufBytes = AudioTrack.getMinBufferSize(
                sampleRate,
                AudioFormat.CHANNEL_OUT_MONO,
                AudioFormat.ENCODING_PCM_16BIT
            ).coerceAtLeast(2048)

            val track = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_GAME)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(sampleRate)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                        .build()
                )
                .setBufferSizeInBytes(minBufBytes)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()

            val chunkSamples = 256
            val pcm = ShortArray(chunkSamples)
            var playing = false
            var silentChunks = 0

            try {
                while (running.get()) {
                    val live = NativeTank.nativeRenderAudio(pcm, chunkSamples)
                    if (live > 0) {
                        silentChunks = 0
                        if (!playing) {
                            track.play()
                            playing = true
                        }
                        track.write(pcm, 0, chunkSamples)
                    } else if (playing) {
                        // Drain a few silent frames so fade-out finishes cleanly
                        track.write(pcm, 0, chunkSamples)
                        silentChunks++
                        if (silentChunks > 8) {
                            track.pause()
                            track.flush()
                            playing = false
                        }
                    } else {
                        try {
                            Thread.sleep(15)
                        } catch (_: InterruptedException) {
                            break
                        }
                    }
                }
            } finally {
                try {
                    if (playing) track.stop()
                } catch (_: IllegalStateException) {
                }
                track.release()
            }
        }, "PocketTankAudio").apply {
            isDaemon = true
            start()
        }
    }

    fun stop() {
        if (!running.compareAndSet(true, false)) return
        worker?.interrupt()
        try {
            worker?.join(300)
        } catch (_: InterruptedException) {
        }
        worker = null
    }
}
