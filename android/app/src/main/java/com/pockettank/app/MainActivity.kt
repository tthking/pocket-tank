package com.pockettank.app

import android.content.Intent
import android.content.IntentFilter
import android.content.res.Configuration
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.BatteryManager
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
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

class MainActivity : AppCompatActivity() {

    private lateinit var tankView: TankView
    private lateinit var loadingText: TextView
    private lateinit var toolbarScroll: HorizontalScrollView
    private lateinit var brainBtn: TextView
    private lateinit var toggleBarBtn: TextView

    private var audioEngine: AudioEngine? = null
    private var engineReady = false
    private var barVisible = true
    private var lastBatPollMs = 0L
    private var cachedBattery: Pair<Int, Boolean> = 100 to false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        applyImmersiveMode()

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
            text = "Loading Pocket Tank (14M LLM)..."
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

        toggleBarBtn = makeChipButton("⋯") {
            barVisible = !barVisible
            toolbarScroll.visibility = if (barVisible) View.VISIBLE else View.GONE
            toggleBarBtn.text = if (barVisible) "⌄" else "⌃"
        }.apply {
            alpha = 0.65f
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
            setPadding(dp(10), dp(8), dp(10), dp(10))
        }

        barRow.addView(makeChipButton("Feed") {
            if (engineReady) NativeTank.nativeFeedCenter()
        })
        barRow.addView(makeSpacer())
        barRow.addView(makeChipButton("Light") {
            if (engineReady) NativeTank.nativeToggleLight()
        })
        barRow.addView(makeSpacer())
        barRow.addView(makeChipButton("Tank") {
            if (engineReady) NativeTank.nativeToggleMilestones()
        })
        barRow.addView(makeSpacer())
        barRow.addView(makeChipButton("Shop") {
            if (engineReady) NativeTank.nativeToggleShop()
        })
        barRow.addView(makeSpacer())
        brainBtn = makeChipButton("Brain: LLM") {
            if (engineReady) {
                val llm = NativeTank.nativeToggleBrain()
                updateBrainButton(llm)
            }
        }
        barRow.addView(brainBtn)
        barRow.addView(makeSpacer())
        barRow.addView(makeChipButton("Reset") {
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

    private fun makeChipButton(label: String, onClick: () -> Unit): TextView {
        val bg = GradientDrawable().apply {
            cornerRadius = dp(16).toFloat()
            setColor(Color.parseColor("#182530"))
            setStroke(dp(1), Color.parseColor("#2E4A5E"))
        }
        return TextView(this).apply {
            text = label
            setTextColor(Color.parseColor("#D9F2FF"))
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

    private fun updateBrainButton(llm: Boolean) {
        brainBtn.text = if (llm) "Brain: 14M LLM" else "Brain: Rules"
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
                        loadingText.text = "Failed to initialize Pocket Tank"
                    }
                }
            } catch (e: Exception) {
                runOnUiThread {
                    loadingText.text = "Init error: ${e.message}"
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
        val now = android.os.SystemClock.uptimeMillis()
        if (now - lastBatPollMs < 3000L) return cachedBattery
        lastBatPollMs = now
        val intent = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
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
        if (engineReady) {
            NativeTank.nativeOnResume()
            tankView.startLoop()
            audioEngine?.start()
        }
    }

    override fun onPause() {
        if (engineReady) {
            tankView.stopLoop()
            audioEngine?.stop()
            NativeTank.nativeSave()
        }
        super.onPause()
    }

    override fun onDestroy() {
        tankView.stopLoop()
        audioEngine?.stop()
        if (engineReady) {
            NativeTank.nativeSave()
        }
        super.onDestroy()
    }
}
