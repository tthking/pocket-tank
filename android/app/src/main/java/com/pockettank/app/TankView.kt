package com.pockettank.app

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.util.AttributeSet
import android.view.Choreographer
import android.view.MotionEvent
import android.view.View
import kotlin.math.floor
import kotlin.math.min

class TankView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null
) : View(context, attrs) {

    private var tankW = 448
    private var tankH = 368
    private var frameBitmap: Bitmap? = null
    private val srcRect = Rect()
    private val dstRect = RectF()

    private val bitmapPaint = Paint().apply {
        isFilterBitmap = false
        isDither = false
        isAntiAlias = false
    }
    private val borderPaint = Paint().apply {
        style = Paint.Style.STROKE
        strokeWidth = 2f
        color = Color.argb(90, 90, 150, 180)
        isAntiAlias = true
    }

    @Volatile
    private var ready = false
    private var active = false
    private var trackingPointerId = MotionEvent.INVALID_POINTER_ID

    var batteryProvider: (() -> Pair<Int, Boolean>)? = null

    private val frameCallback = object : Choreographer.FrameCallback {
        override fun doFrame(frameTimeNanos: Long) {
            if (!active) return
            if (ready) {
                val bmp = frameBitmap
                if (bmp != null) {
                    val (pct, charging) = batteryProvider?.invoke() ?: (100 to false)
                    NativeTank.nativeStepAndRender(bmp, pct, charging)
                    invalidate()
                }
            }
            Choreographer.getInstance().postFrameCallback(this)
        }
    }

    fun markReady(w: Int, h: Int) {
        tankW = w
        tankH = h
        if (frameBitmap == null || frameBitmap?.width != w || frameBitmap?.height != h) {
            frameBitmap = Bitmap.createBitmap(w, h, Bitmap.Config.RGB_565)
            srcRect.set(0, 0, w, h)
        }
        updateDestRect()
        ready = true
        invalidate()
    }

    fun startLoop() {
        if (active) return
        active = true
        Choreographer.getInstance().postFrameCallback(frameCallback)
    }

    fun stopLoop() {
        if (!active) return
        active = false
        Choreographer.getInstance().removeFrameCallback(frameCallback)
    }

    override fun onSizeChanged(w: Int, h: Int, oldw: Int, oldh: Int) {
        super.onSizeChanged(w, h, oldw, oldh)
        updateDestRect()
    }

    private fun updateDestRect() {
        val vw = width.toFloat()
        val vh = height.toFloat()
        if (vw <= 0f || vh <= 0f || tankW <= 0 || tankH <= 0) return

        val scale = min(vw / tankW.toFloat(), vh / tankH.toFloat())
        val drawW = tankW * scale
        val drawH = tankH * scale
        val left = (vw - drawW) * 0.5f
        val top = (vh - drawH) * 0.5f
        dstRect.set(left, top, left + drawW, top + drawH)
    }

    override fun onDraw(canvas: Canvas) {
        canvas.drawColor(Color.BLACK)
        val bmp = frameBitmap
        if (ready && bmp != null && !dstRect.isEmpty) {
            canvas.drawBitmap(bmp, srcRect, dstRect, bitmapPaint)
            canvas.drawRect(dstRect, borderPaint)
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        if (!ready || dstRect.isEmpty) return false

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val idx = event.actionIndex
                val sx = event.getX(idx)
                val sy = event.getY(idx)
                if (!dstRect.contains(sx, sy)) return false
                trackingPointerId = event.getPointerId(idx)
                val (tx, ty) = mapToTank(sx, sy)
                NativeTank.nativeTouch(0, tx, ty)
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                val idx = event.findPointerIndex(trackingPointerId)
                if (idx < 0) return false
                val (tx, ty) = mapToTank(event.getX(idx), event.getY(idx))
                NativeTank.nativeTouch(2, tx, ty)
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                val idx = event.actionIndex
                if (event.getPointerId(idx) != trackingPointerId) return true
                val (tx, ty) = mapToTank(event.getX(idx), event.getY(idx))
                trackingPointerId = MotionEvent.INVALID_POINTER_ID
                NativeTank.nativeTouch(1, tx, ty)
                return true
            }
            MotionEvent.ACTION_CANCEL -> {
                if (trackingPointerId != MotionEvent.INVALID_POINTER_ID) {
                    trackingPointerId = MotionEvent.INVALID_POINTER_ID
                    NativeTank.nativeTouch(3, 0, 0)
                }
                return true
            }
        }
        return super.onTouchEvent(event)
    }

    private fun mapToTank(sx: Float, sy: Float): Pair<Int, Int> {
        val nx = (sx - dstRect.left) / dstRect.width()
        val ny = (sy - dstRect.top) / dstRect.height()
        val tx = floor(nx * tankW).toInt().coerceIn(0, tankW - 1)
        val ty = floor(ny * tankH).toInt().coerceIn(0, tankH - 1)
        return tx to ty
    }
}
