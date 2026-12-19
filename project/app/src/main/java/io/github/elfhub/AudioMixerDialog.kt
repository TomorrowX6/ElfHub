package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.content.Context
import android.graphics.Color
import android.view.ContextThemeWrapper
import android.view.Gravity
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.SeekBar
import android.widget.TextView

/**
 * Per-game user audio mixer state for AI6WIN & AI5WIN.
 * Native buses map directly to: 0 = Master, 1 = BGM, 2 = SE, 3 = Voice (gain 0.0f..1.0f).
 */
data class AudioMixerConfig(
    val masterPct: Int = AudioMixerDialog.DEFAULT_PCT,
    val bgmPct: Int = AudioMixerDialog.DEFAULT_PCT,
    val sePct: Int = AudioMixerDialog.DEFAULT_PCT,
    val voicePct: Int = AudioMixerDialog.DEFAULT_PCT,
    val muteMask: Int = 0
) {
    fun clamped(): AudioMixerConfig = AudioMixerConfig(
        masterPct = masterPct.coerceIn(AudioMixerDialog.MIN_PCT, AudioMixerDialog.MAX_PCT),
        bgmPct = bgmPct.coerceIn(AudioMixerDialog.MIN_PCT, AudioMixerDialog.MAX_PCT),
        sePct = sePct.coerceIn(AudioMixerDialog.MIN_PCT, AudioMixerDialog.MAX_PCT),
        voicePct = voicePct.coerceIn(AudioMixerDialog.MIN_PCT, AudioMixerDialog.MAX_PCT),
        muteMask = muteMask and AudioMixerDialog.MUTE_ALL_MASK
    )

    fun isMuted(flag: Int): Boolean = (muteMask and flag) != 0

    fun isDefault(): Boolean {
        val c = clamped()
        return c.masterPct == AudioMixerDialog.DEFAULT_PCT &&
            c.bgmPct == AudioMixerDialog.DEFAULT_PCT &&
            c.sePct == AudioMixerDialog.DEFAULT_PCT &&
            c.voicePct == AudioMixerDialog.DEFAULT_PCT &&
            c.muteMask == 0
    }

    fun pctForBus(bus: Int): Int {
        val c = clamped()
        return when (bus) {
            AudioMixerDialog.BUS_MASTER -> c.masterPct
            AudioMixerDialog.BUS_BGM -> c.bgmPct
            AudioMixerDialog.BUS_SE -> c.sePct
            AudioMixerDialog.BUS_VOICE -> c.voicePct
            else -> AudioMixerDialog.DEFAULT_PCT
        }
    }

    fun linearGainForBus(bus: Int): Float =
        (pctForBus(bus).toFloat() / 100f).coerceIn(0f, 1f)

    fun isBusMuted(bus: Int): Boolean = when (bus) {
        AudioMixerDialog.BUS_MASTER -> isMuted(AudioMixerDialog.MUTE_MASTER)
        AudioMixerDialog.BUS_BGM -> isMuted(AudioMixerDialog.MUTE_BGM)
        AudioMixerDialog.BUS_SE -> isMuted(AudioMixerDialog.MUTE_SE)
        AudioMixerDialog.BUS_VOICE -> isMuted(AudioMixerDialog.MUTE_VOICE)
        else -> false
    }
}

object AudioMixerDialog {
    const val BUS_MASTER = 0
    const val BUS_BGM = 1
    const val BUS_SE = 2
    const val BUS_VOICE = 3

    const val MUTE_MASTER = 1 shl BUS_MASTER
    const val MUTE_BGM = 1 shl BUS_BGM
    const val MUTE_SE = 1 shl BUS_SE
    const val MUTE_VOICE = 1 shl BUS_VOICE
    const val MUTE_ALL_MASK = MUTE_MASTER or MUTE_BGM or MUTE_SE or MUTE_VOICE

    const val MIN_PCT = 0
    const val MAX_PCT = 100
    const val DEFAULT_PCT = 100

    private const val PREFS_NAME = "elfhub_audio_mixer"
    private const val QUANTUM = 5

    @JvmStatic
    fun normalizeGameKey(gameId: String?): String {
        val trimmed = gameId?.trim().orEmpty()
        if (trimmed.isEmpty()) return "default"
        return trimmed.replace(Regex("[^A-Za-z0-9._-]"), "_").lowercase()
    }

    private fun keyPrefix(gameId: String?): String = "game_${normalizeGameKey(gameId)}_"

    @JvmStatic
    fun load(context: Context, gameId: String?): AudioMixerConfig {
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val p = keyPrefix(gameId)
        return AudioMixerConfig(
            masterPct = prefs.getInt("${p}master", DEFAULT_PCT),
            bgmPct = prefs.getInt("${p}bgm", DEFAULT_PCT),
            sePct = prefs.getInt("${p}se", DEFAULT_PCT),
            voicePct = prefs.getInt("${p}voice", DEFAULT_PCT),
            muteMask = prefs.getInt("${p}mute", 0)
        ).clamped()
    }

    @JvmStatic
    fun save(context: Context, gameId: String?, config: AudioMixerConfig): AudioMixerConfig {
        val c = config.clamped()
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val p = keyPrefix(gameId)
        prefs.edit()
            .putInt("${p}master", c.masterPct)
            .putInt("${p}bgm", c.bgmPct)
            .putInt("${p}se", c.sePct)
            .putInt("${p}voice", c.voicePct)
            .putInt("${p}mute", c.muteMask)
            .apply()
        return c
    }

    @JvmStatic
    fun reset(context: Context, gameId: String?): AudioMixerConfig {
        val defaults = AudioMixerConfig()
        val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        val p = keyPrefix(gameId)
        prefs.edit()
            .remove("${p}master")
            .remove("${p}bgm")
            .remove("${p}se")
            .remove("${p}voice")
            .remove("${p}mute")
            .apply()
        return defaults
    }

    @JvmStatic
    fun applyToEngine(config: AudioMixerConfig) {
        ElfEngineBridge.applyAudioMixerSafe(config)
    }

    @JvmStatic
    fun loadAndApply(context: Context, gameId: String?): AudioMixerConfig {
        val cfg = load(context, gameId)
        applyToEngine(cfg)
        return cfg
    }

    private data class ChannelSpec(
        val label: String,
        val muteFlag: Int,
        val getPct: () -> Int,
        val setPct: (Int) -> Unit
    )

    fun show(
        activity: Activity,
        accentColor: Int,
        initialConfig: AudioMixerConfig,
        isLiveSession: Boolean = true,
        showDialog: (AlertDialog.Builder, () -> Unit) -> AlertDialog? = { builder, onDismiss ->
            builder.create().apply {
                setOnDismissListener { onDismiss() }
                show()
                UiKit.tintAlertDialog(this, accentColor)
            }
        },
        onLivePreview: ((AudioMixerConfig) -> Unit)? = { applyToEngine(it) },
        onSave: (AudioMixerConfig, Boolean) -> Unit
    ): AlertDialog? {
        if (activity.isFinishing || activity.isDestroyed) return null

        val uiCtx = ContextThemeWrapper(
            AppSettings.wrapThemeContext(activity),
            AppSettings.resolveThemeRes(activity)
        )
        fun dp(v: Int): Int = UiKit.dpInt(uiCtx, v)
        fun tr(zh: String, ja: String, en: String): String = GamepadBridge.tr(activity, zh, ja, en)

        val initial = initialConfig.clamped()
        var current = initial
        var lastPreviewed = initial
        var confirmed = false
        var syncingViews = false

        fun previewIfLive(cfg: AudioMixerConfig) {
            if (onLivePreview != null && cfg != lastPreviewed) {
                lastPreviewed = cfg
                onLivePreview(cfg)
            }
        }

        val channels = listOf(
            ChannelSpec(
                label = tr("主音量", "マスター音量", "Master"),
                muteFlag = MUTE_MASTER,
                getPct = { current.masterPct },
                setPct = { v -> current = current.copy(masterPct = v).clamped() }
            ),
            ChannelSpec(
                label = tr("背景音乐 (BGM)", "BGM", "BGM"),
                muteFlag = MUTE_BGM,
                getPct = { current.bgmPct },
                setPct = { v -> current = current.copy(bgmPct = v).clamped() }
            ),
            ChannelSpec(
                label = tr("音效 (SE)", "効果音 (SE)", "SE"),
                muteFlag = MUTE_SE,
                getPct = { current.sePct },
                setPct = { v -> current = current.copy(sePct = v).clamped() }
            ),
            ChannelSpec(
                label = tr("角色语音", "キャラクター音声", "Voice"),
                muteFlag = MUTE_VOICE,
                getPct = { current.voicePct },
                setPct = { v -> current = current.copy(voicePct = v).clamped() }
            )
        )

        val scroll = ScrollView(uiCtx)
        val container = LinearLayout(uiCtx).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(22), dp(6), dp(22), dp(8))
            clipToPadding = false
        }

        val descTv = TextView(uiCtx).apply {
            text = if (isLiveSession) {
                tr(
                    "仅对当前游戏生效 · 拖动滑块或切换静音实时生效，不修改游戏自带音量设置",
                    "このゲームのみ適用 · スライダーや消音はリアルタイム反映（ゲーム設定は変更しません）",
                    "Per-game live mixer · Changes apply immediately without altering in-game settings"
                )
            } else {
                tr(
                    "仅对当前游戏生效 · 下次启动或回到游戏时自动应用，不修改游戏自带音量设置",
                    "このゲームのみ適用 · 次回起動・復帰時に自動反映（ゲーム設定は変更しません）",
                    "Per-game audio mixer · Applied automatically on game launch without altering in-game settings"
                )
            }
            setTextAppearance(R.style.TextAppearance_Launcher_Caption)
            textSize = 13f
            setLineSpacing(dp(2).toFloat(), 1f)
            setPadding(0, 0, 0, dp(12))
        }
        container.addView(descTv)

        val mutedColor = Color.parseColor("#C62828")
        val rowRefreshers = mutableListOf<() -> Unit>()

        for ((idx, ch) in channels.withIndex()) {
            val rowWrap = LinearLayout(uiCtx).apply {
                orientation = LinearLayout.VERTICAL
                background = UiKit.accentCard(uiCtx, accentColor, R.dimen.ui_radius_card, clickable = false)
                setPadding(dp(14), dp(10), dp(14), dp(8))
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    if (idx > 0) topMargin = dp(10)
                }
            }

            val topRow = LinearLayout(uiCtx).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            }

            val nameTv = TextView(uiCtx).apply {
                text = ch.label
                setTextAppearance(R.style.TextAppearance_Launcher_CardTitle)
                textSize = 14f
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
            }

            val pctTv = TextView(uiCtx).apply {
                setTextAppearance(R.style.TextAppearance_Launcher_Caption)
                textSize = 13f
                setPadding(dp(8), 0, dp(10), 0)
            }

            val muteBtn = Button(uiCtx, null, 0, R.style.Widget_Launcher_Button_Small).apply {
                minWidth = dp(64)
                minimumWidth = dp(64)
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            }

            val seekBar = SeekBar(uiCtx).apply {
                max = MAX_PCT / QUANTUM
                UiKit.tintSeekBar(this, accentColor)
                setPadding(dp(6), dp(10), dp(6), dp(6))
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    marginStart = -dp(6)
                    marginEnd = -dp(6)
                }
            }

            fun refreshRow(syncBar: Boolean) {
                val pct = ch.getPct()
                val muted = current.isMuted(ch.muteFlag)
                pctTv.text = if (muted) {
                    tr("已静音", "消音", "Muted")
                } else {
                    "$pct%"
                }
                muteBtn.text = if (muted) {
                    tr("已静音", "消音中", "Muted")
                } else {
                    tr("静音", "消音", "Mute")
                }
                if (muted) {
                    muteBtn.background = UiKit.accentButtonBackground(uiCtx, mutedColor, 10f)
                    muteBtn.setTextColor(UiKit.contrastOn(mutedColor))
                } else {
                    UiKit.styleTonalAccentButton(muteBtn, accentColor)
                }
                seekBar.alpha = if (muted) 0.45f else 1.0f
                if (syncBar) {
                    syncingViews = true
                    seekBar.progress = (pct / QUANTUM).coerceIn(0, seekBar.max)
                    syncingViews = false
                }
            }

            muteBtn.setOnClickListener {
                val nextMask = current.muteMask xor ch.muteFlag
                current = current.copy(muteMask = nextMask).clamped()
                refreshRow(syncBar = false)
                previewIfLive(current)
            }

            seekBar.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: SeekBar?, progress: Int, fromUser: Boolean) {
                    if (syncingViews || !fromUser) return
                    val pct = (progress * QUANTUM).coerceIn(MIN_PCT, MAX_PCT)
                    ch.setPct(pct)
                    if (pct > 0 && current.isMuted(ch.muteFlag)) {
                        current = current.copy(muteMask = current.muteMask and ch.muteFlag.inv()).clamped()
                    }
                    refreshRow(syncBar = false)
                    previewIfLive(current)
                }

                override fun onStartTrackingTouch(bar: SeekBar?) {}
                override fun onStopTrackingTouch(bar: SeekBar?) {
                    previewIfLive(current)
                }
            })

            rowRefreshers.add { refreshRow(syncBar = true) }

            topRow.addView(nameTv)
            topRow.addView(pctTv)
            topRow.addView(muteBtn)
            rowWrap.addView(topRow)
            rowWrap.addView(seekBar)
            container.addView(rowWrap)
        }

        rowRefreshers.forEach { it() }
        scroll.addView(container)

        val builder = AlertDialog.Builder(uiCtx)
            .setTitle(tr("独立混音器", "オーディオミキサー", "Audio Mixer"))
            .setView(scroll)
            .setPositiveButton(R.string.ok) { _, _ ->
                confirmed = true
                lastPreviewed = current
                onSave(current, false)
            }
            .setNeutralButton(tr("恢复默认", "標準に戻す", "Reset")) { _, _ ->
                confirmed = true
                val resetCfg = AudioMixerConfig()
                current = resetCfg
                lastPreviewed = resetCfg
                onSave(resetCfg, true)
            }
            .setNegativeButton(R.string.cancel, null)

        val onDismiss = {
            if (!confirmed && lastPreviewed != initial) {
                lastPreviewed = initial
                onLivePreview?.invoke(initial)
            }
        }
        return showDialog(builder, onDismiss)
    }
}
