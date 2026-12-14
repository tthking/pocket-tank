package com.pockettank.app

import android.graphics.Bitmap

object NativeTank {
    init {
        System.loadLibrary("pockettank")
    }

    external fun nativeGetWidth(): Int
    external fun nativeGetHeight(): Int
    external fun nativeGetAudioRate(): Int

    external fun nativeInit(
        dataDir: String,
        modelPath: String,
        tokPath: String,
        soundsPath: String
    ): Boolean

    external fun nativeStepAndRender(bitmap: Bitmap, batPct: Int, charging: Boolean)
    external fun nativeTouch(action: Int, x: Int, y: Int)
    external fun nativeRenderAudio(out: ShortArray, nSamples: Int): Int

    external fun nativeSave()
    external fun nativeOnResume()
    external fun nativeFeed(normX: Float, count: Int): Boolean
    external fun nativeFeedCenter()
    external fun nativeToggleLight()
    external fun nativeToggleMilestones()
    external fun nativeToggleShop()
    external fun nativeToggleBrain(): Boolean
    external fun nativeOpenReset()
    external fun nativeIsLlmActive(): Boolean
    external fun nativeHandleBack(): Boolean
}
