package com.pockettank.app

import android.content.Context
import android.content.IntentFilter
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.BatteryManager
import android.os.Bundle
import android.os.SystemClock
import android.util.TypedValue
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import java.io.File
import java.io.FileOutputStream
import kotlin.math.sqrt

class MainActivity : AppCompatActivity(), SensorEventListener {

    private lateinit var tankView: TankView
    private lateinit var loadingText: TextView
    private lateinit var toastBadge: TextView
    private lateinit var toolbarScroll: HorizontalScrollView
    private lateinit var shakeBtn: TextView
    private lateinit var brainBtn: TextView
    private lateinit var toggleBarBtn: TextView

    private var audioEngine: AudioEngine? = null
    private var sensorManager: SensorManager? = null
    private var accelerometer: Sensor? = null

    private var engineReady = false
    private var barVisible = true
    private var shakeToFeedEnabled = true
    private var lastBatPollMs = 0L
    private var cachedBattery: Pair<Int, Boolean> = 100 to false

    // Low-pass gravity estimate for clean linear shake detection
    private var hasGravity = false
    private var gx = 0f
    private var gy = 0f
    private var gz = 0f
    private var lastShakeFeedMs = 0L

    private val hideToastRunnable = Runnable {
        toastBadge.animate().alpha(0f).setDuration(250).withEndAction {
            toastBadge.visibility = View.GONE
        }.start()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        applyImmersiveMode()

        sensorManager = getSystemService(Context.SENSOR_SERVICE) as? SensorManager
        accelerometer = sensorManager?.getDefaultSensor(Sensor.TYPE_ACCELEROMETER)

        setContentView(buildContentView())

        tankView.batteryProvider = { pollBattery() }

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (engineReady && NativeTank.nativeHandleBack()) {
                    return
                }
                if (engineReady) {
                    NativeTank.nativeSave()
                }
                finish()
            }
        })

        bootstrapEngineAsync()
    }

    private fun buildContentView(): View {
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.BLACK)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }

        val stage = FrameLayout(this).apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                0,
                1f
            )
            setBackgroundColor(Color.BLACK)
        }

        tankView = TankView(this).apply {
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }
        stage.addView(tankView)

        loadingText = TextView(this).apply {
            text = "正在加载 Pocket Tank (14M 本地大模型)..."
            setTextColor(Color.parseColor("#B8E2F2"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            gravity = Gravity.CENTER
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.CENTER
            )
        }
        stage.addView(loadingText)

        toastBadge = TextView(this).apply {
            visibility = View.GONE
            alpha = 0f
            setTextColor(Color.parseColor("#E8FAFF"))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setPadding(dp(12), dp(6), dp(12), dp(6))
            background = GradientDrawable().apply {
                cornerRadius = dp(14).toFloat()
                setColor(Color.parseColor("#CC142C3D"))
                setStroke(dp(1), Color.parseColor("#47A8BD"))
            }
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP or Gravity.CENTER_HORIZONTAL
            ).apply {
                setMargins(0, dp(16), 0, 0)
            }
        }
        stage.addView(toastBadge)

        toggleBarBtn = makeChipButton("⌄") {
            barVisible = !barVisible
            toolbarScroll.visibility = if (barVisible) View.VISIBLE else View.GONE
            toggleBarBtn.text = if (barVisible) "⌄" else "⌃"
        }.apply {
            alpha = 0.7f
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.WRAP_CONTENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM or Gravity.END
            ).apply {
                setMargins(0, 0, dp(10), dp(10))
            }
        }
        stage.addView(toggleBarBtn)
        root.addView(stage)

        val barRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(10), dp(8), dp(10), dp(12))
        }

        // Primary prominent Feed button
        val feedBtn = makeChipButton(
            label = "🐟 喂鱼",
            fillColor = "#1C4D46",
            strokeColor = "#42C4A8",
            textColor = "#E6FFF9"
        ) {
            triggerFeed(fromShake = false)
        }
        barRow.addView(feedBtn)
        barRow.addView(makeSpacer())

        // Shake-to-feed toggle
        shakeBtn = makeChipButton("📳 摇一摇:开") {
            shakeToFeedEnabled = !shakeToFeedEnabled
            updateShakeButton()
            showToast(if (shakeToFeedEnabled) "摇一摇喂鱼已开启" else "摇一摇喂鱼已关闭")
        }
        updateShakeButton()
        barRow.addView(shakeBtn)
        barRow.addView(makeSpacer())

        barRow.addView(makeChipButton("💡 灯光") {
            if (engineReady) NativeTank.nativeToggleLight()
        })
        barRow.addView(makeSpacer())

        barRow.addView(makeChipButton("📖 图鉴") {
            if (engineReady) NativeTank.nativeToggleMilestones()
        })
        barRow.addView(makeSpacer())

        barRow.addView(makeChipButton("🛒 商店") {
            if (engineReady) NativeTank.nativeToggleShop()
        })
        barRow.addView(makeSpacer())

        brainBtn = makeChipButton("🧠 14M AI") {
            if (engineReady) {
                val llm = NativeTank.nativeToggleBrain()
                updateBrainButton(llm)
                showToast(if (llm) "已切换为 14M 本地大模型" else "已切换为规则大脑")
            }
        }
        barRow.addView(brainBtn)
        barRow.addView(makeSpacer())

        barRow.addView(makeChipButton("重置") {
            if (engineReady) NativeTank.nativeOpenReset()
        })

        toolbarScroll = HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            setBackgroundColor(Color.parseColor("#0A0F14"))
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT
            )
            addView(barRow)
        }
        root.addView(toolbarScroll)

        // Default toolbar visible in portrait, collapsed in landscape for fuller view
        barVisible = resources.configuration.orientation != Configuration.ORIENTATION_LANDSCAPE
        toolbarScroll.visibility = if (barVisible) View.VISIBLE else View.GONE
        toggleBarBtn.text = if (barVisible) "⌄" else "⌃"

        return root
    }

    private fun triggerFeed(fromShake: Boolean) {
        if (!engineReady) return
        val fed = NativeTank.nativeFeed(-1f, 3)
        if (fed) {
            tankView.performHapticFeedback(HapticFeedbackConstants.CONTEXT_CLICK)
            showToast(if (fromShake) "📳 摇一摇投喂成功！" else "🐟 已投喂鱼食")
        }
    }

    private fun showToast(msg: String) {
        toastBadge.removeCallbacks(hideToastRunnable)
        toastBadge.animate().cancel()
        toastBadge.text = msg
        toastBadge.visibility = View.VISIBLE
        toastBadge.alpha = 1f
        toastBadge.postDelayed(hideToastRunnable, 1200L)
    }

    private fun makeChipButton(
        label: String,
        fillColor: String = "#182530",
        strokeColor: String = "#2E4A5E",
        textColor: String = "#D9F2FF",
        onClick: () -> Unit
    ): TextView {
        val bg = GradientDrawable().apply {
            cornerRadius = dp(16).toFloat()
            setColor(Color.parseColor(fillColor))
            setStroke(dp(1), Color.parseColor(strokeColor))
        }
        return TextView(this).apply {
            text = label
            setTextColor(Color.parseColor(textColor))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setPadding(dp(14), dp(8), dp(14), dp(8))
            background = bg
            isClickable = true
            isFocusable = true
            setOnClickListener { onClick() }
        }
    }

    private fun makeSpacer(): View = View(this).apply {
        layoutParams = LinearLayout.LayoutParams(dp(8), 1)
    }

    private fun updateShakeButton() {
        shakeBtn.text = if (shakeToFeedEnabled) "📳 摇一摇:开" else "📳 摇一摇:关"
        val bg = shakeBtn.background as? GradientDrawable
        bg?.setStroke(
            dp(1),
            Color.parseColor(if (shakeToFeedEnabled) "#42A5F5" else "#2E4A5E")
        )
    }

    private fun updateBrainButton(llm: Boolean) {
        brainBtn.text = if (llm) "🧠 14M AI" else "🧠 规则"
        val bg = brainBtn.background as? GradientDrawable
        bg?.setStroke(
            dp(1),
            Color.parseColor(if (llm) "#D99B26" else "#3B9E96")
        )
    }

    private fun dp(v: Int): Int =
        TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP,
            v.toFloat(),
            resources.displayMetrics
        ).toInt()

    private fun bootstrapEngineAsync() {
        Thread({
            try {
                val dataDir = File(filesDir, "pocket-tank").apply { mkdirs() }
                val modelFile = ensureAssetCopied("model_q4.bin", File(dataDir, "model_q4.bin"))
                val tokFile = ensureAssetCopied("tokenizer.bin", File(dataDir, "tokenizer.bin"))
                val soundsFile = ensureAssetCopied("sounds.bin", File(dataDir, "sounds.bin"))

                val ok = NativeTank.nativeInit(
                    dataDir.absolutePath,
                    modelFile.absolutePath,
                    tokFile.absolutePath,
                    soundsFile.absolutePath
                )

                val w = NativeTank.nativeGetWidth()
                val h = NativeTank.nativeGetHeight()
                val rate = NativeTank.nativeGetAudioRate()
                val llmActive = NativeTank.nativeIsLlmActive()

                runOnUiThread {
                    if (isFinishing || isDestroyed) return@runOnUiThread
                    if (ok) {
                        engineReady = true
                        loadingText.visibility = View.GONE
                        updateBrainButton(llmActive)
                        tankView.markReady(w, h)
                        tankView.startLoop()
                        audioEngine = AudioEngine(rate).also { it.start() }
                    } else {
                        loadingText.text = "初始化 Pocket Tank 失败"
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    loadingText.text = "初始化异常: ${e.message}"
                }
            }
        }, "PocketTankBootstrap").start()
    }

    private fun ensureAssetCopied(assetName: String, target: File): File {
        val assetLen = try {
            assets.openFd(assetName).use { it.length }
        } catch (_: Exception) {
            -1L
        }
        if (target.exists() && (assetLen < 0L || target.length() == assetLen)) {
            return target
        }
        val tmp = File(target.parentFile, "${target.name}.tmp")
        assets.open(assetName).use { input ->
            FileOutputStream(tmp).use { output ->
                val buf = ByteArray(64 * 1024)
                while (true) {
                    val n = input.read(buf)
                    if (n <= 0) break
                    output.write(buf, 0, n)
                }
                output.flush()
            }
        }
        if (target.exists()) target.delete()
        tmp.renameTo(target)
        return target
    }

    private fun pollBattery(): Pair<Int, Boolean> {
        val now = SystemClock.uptimeMillis()
        if (now - lastBatPollMs < 3000L) return cachedBattery
        lastBatPollMs = now
        val intent = registerReceiver(null, IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED))
        if (intent != null) {
            val level = intent.getIntExtra(BatteryManager.EXTRA_LEVEL, 100)
            val scale = intent.getIntExtra(BatteryManager.EXTRA_SCALE, 100).coerceAtLeast(1)
            val pct = (level * 100) / scale
            val status = intent.getIntExtra(BatteryManager.EXTRA_STATUS, -1)
            val charging = status == BatteryManager.BATTERY_STATUS_CHARGING ||
                status == BatteryManager.BATTERY_STATUS_FULL
            cachedBattery = pct to charging
        }
        return cachedBattery
    }

    override fun onSensorChanged(event: SensorEvent) {
        if (!engineReady || !shakeToFeedEnabled) return
        if (event.sensor.type != Sensor.TYPE_ACCELEROMETER) return

        val x = event.values[0]
        val y = event.values[1]
        val z = event.values[2]

        if (!hasGravity) {
            gx = x
            gy = y
            gz = z
            hasGravity = true
            return
        }

        // Isolate gravity with a low-pass filter, then measure linear shake magnitude
        val alpha = 0.8f
        gx = alpha * gx + (1f - alpha) * x
        gy = alpha * gy + (1f - alpha) * y
        gz = alpha * gz + (1f - alpha) * z

        val lx = x - gx
        val ly = y - gy
        val lz = z - gz
        val linearAccel = sqrt(lx * lx + ly * ly + lz * lz)

        if (linearAccel > 13.5f) {
            val now = SystemClock.uptimeMillis()
            if (now - lastShakeFeedMs >= 900L) {
                lastShakeFeedMs = now
                triggerFeed(fromShake = true)
            }
        }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {
        // No-op
    }

    private fun applyImmersiveMode() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        val controller = WindowInsetsControllerCompat(window, window.decorView)
        controller.hide(WindowInsetsCompat.Type.systemBars())
        controller.systemBarsBehavior =
            WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) applyImmersiveMode()
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        applyImmersiveMode()
    }

    override fun onResume() {
        super.onResume()
        hasGravity = false
        accelerometer?.let {
            sensorManager?.registerListener(this, it, SensorManager.SENSOR_DELAY_GAME)
        }
        if (engineReady) {
            NativeTank.nativeOnResume()
            tankView.startLoop()
            audioEngine?.start()
        }
    }

    override fun onPause() {
        sensorManager?.unregisterListener(this)
        if (engineReady) {
            tankView.stopLoop()
            audioEngine?.stop()
            NativeTank.nativeSave()
        }
        super.onPause()
    }

    override fun onDestroy() {
        sensorManager?.unregisterListener(this)
        tankView.stopLoop()
        audioEngine?.stop()
        if (engineReady) {
            NativeTank.nativeSave()
        }
        super.onDestroy()
    }
}
