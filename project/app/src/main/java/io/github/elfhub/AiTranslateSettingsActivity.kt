package io.github.elfhub

import android.app.AlertDialog
import android.os.Build
import android.os.Bundle
import android.text.InputType
import android.text.method.HideReturnsTransformationMethod
import android.text.method.PasswordTransformationMethod
import android.view.MenuItem
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedCallback
import android.window.OnBackInvokedDispatcher
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext

/**
 * Per-game AI machine translation settings screen opened from [GameHubActivity].
 *
 * API credentials and overlay visual preferences are shared globally across games so
 * players only configure their endpoint once, while enabling/disabling, source language,
 * glossary, custom prompt, and the local translation cache are scoped per game.
 */
class AiTranslateSettingsActivity : ThemedActivity(), GameAccentHost {
    companion object {
        const val EXTRA_GAME_KEY = "EXTRA_AI_GAME_KEY"
        const val EXTRA_GAME_ID = "EXTRA_AI_GAME_ID"
        const val EXTRA_GAME_TITLE = "EXTRA_AI_GAME_TITLE"
        private const val STATE_GAME_KEY = "STATE_AI_GAME_KEY"
        private const val STATE_DISPLAY_MODE = "STATE_AI_DISPLAY_MODE"
        private const val STATE_TARGET_LANG = "STATE_AI_TARGET_LANG"
        private const val STATE_SOURCE_LANG = "STATE_AI_SOURCE_LANG"
    }

    private data class FormSnapshot(
        val enabled: Boolean = false,
        val displayMode: String = AiTranslateConfig.MODE_INJECT,
        val apiBaseUrl: String = AiTranslateConfig.DEFAULT_BASE_URL,
        val apiKey: String = "",
        val model: String = AiTranslateConfig.DEFAULT_MODEL,
        val targetLanguage: String = "",
        val sourceLanguage: String = AiTranslateConfig.SOURCE_AUTO,
        val contextTurns: Int = AiTranslateConfig.DEFAULT_CONTEXT_TURNS,
        val prefetchCount: Int = AiTranslateConfig.DEFAULT_PREFETCH_COUNT,
        val timeoutSeconds: Int = AiTranslateConfig.DEFAULT_TIMEOUT_SECONDS,
        val glossary: String = "",
        val customPrompt: String = "",
        val showOriginalText: Boolean = true,
        val overlayFontSizeSp: Int = AiTranslateConfig.DEFAULT_FONT_SIZE_SP,
        val overlayAlphaPercent: Int = AiTranslateConfig.DEFAULT_ALPHA_PERCENT
    )

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)

    private var gameKey: String = ""
    private var isAi5Engine: Boolean = false
    private var accentColor: Int? = null
    private var globalConfig: AiTranslateConfig.GlobalConfig = AiTranslateConfig.GlobalConfig()
    private var savedSnapshot: FormSnapshot = FormSnapshot()
    private var selectedDisplayMode: String = AiTranslateConfig.MODE_INJECT
    private var selectedTargetLang: String = ""
    private var selectedSourceLang: String = AiTranslateConfig.SOURCE_AUTO
    private var apiKeyVisible = false
    private var testInFlight = false
    private var activeTestCancel: OpenAiTranslateClient.CancelHandle? = null
    private var backInvokedCallback: Any? = null
    private var activeDialog: AlertDialog? = null
    private var unsavedDialog: AlertDialog? = null

    private lateinit var switchEnabled: Switch
    private lateinit var headerSummary: TextView
    private lateinit var btnModeOverlay: Button
    private lateinit var btnModeInject: Button
    private lateinit var modeHintView: TextView
    private lateinit var overlayCard: View
    private lateinit var btnTestConnection: Button
    private lateinit var btnClearCache: Button
    private lateinit var testResultView: TextView
    private lateinit var inputBaseUrl: EditText
    private lateinit var inputApiKey: EditText
    private lateinit var btnToggleKey: Button
    private lateinit var inputModel: EditText
    private lateinit var btnTargetLang: Button
    private lateinit var btnSourceLang: Button
    private lateinit var labelContextTurns: TextView
    private lateinit var seekContextTurns: SeekBar
    private lateinit var labelPrefetch: TextView
    private lateinit var seekPrefetch: SeekBar
    private lateinit var labelTimeout: TextView
    private lateinit var seekTimeout: SeekBar
    private lateinit var inputGlossary: EditText
    private lateinit var inputCustomPrompt: EditText
    private lateinit var switchShowOriginal: Switch
    private lateinit var labelFontSize: TextView
    private lateinit var seekFontSize: SeekBar
    private lateinit var labelAlpha: TextView
    private lateinit var seekAlpha: SeekBar
    private lateinit var btnSave: Button

    override fun activeGameAccentColor(): Int? = accentColor

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_ai_translate_settings)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        val gameId = intent.getStringExtra(EXTRA_GAME_ID)?.takeIf { it.isNotBlank() }
        gameKey = intent.getStringExtra(EXTRA_GAME_KEY)?.takeIf { it.isNotBlank() }
            ?: savedInstanceState?.getString(STATE_GAME_KEY)?.takeIf { it.isNotBlank() }
            ?: gameId
            ?: "default"
        val lookupId = gameId ?: gameKey
        val resolvedEntry = ElfRuntimeUtils.entryFor(this, lookupId)
        val gameTitle = intent.getStringExtra(EXTRA_GAME_TITLE)?.takeIf { it.isNotBlank() }
            ?: resolvedEntry.localizedTitle(this)
        title = "$gameTitle · ${getString(R.string.action_ai_translate)}"

        val engineOverride = AppSettings.getGameEngineOverride(this, lookupId)
        isAi5Engine = when (engineOverride) {
            AppSettings.ENGINE_AI5WIN -> true
            AppSettings.ENGINE_AI6WIN -> false
            else -> resolvedEntry.engine == ElfEngine.AI5WIN
        }
        accentColor = resolvedEntry.accentColor

        bindViews()
        populatePresets()
        loadIntoViews()
        if (savedInstanceState != null) {
            savedInstanceState.getString(STATE_DISPLAY_MODE)?.let {
                selectedDisplayMode = AiTranslateConfig.normalizeDisplayMode(it)
            }
            savedInstanceState.getString(STATE_TARGET_LANG)?.let {
                selectedTargetLang = it.trim()
                btnTargetLang.text = targetLanguageDisplayLabel(selectedTargetLang)
            }
            savedInstanceState.getString(STATE_SOURCE_LANG)?.takeIf { it.isNotBlank() }?.let {
                selectedSourceLang = it
                btnSourceLang.text = sourceLanguageDisplayLabel(it)
            }
        }
        applyAccent()
        wireListeners()
        registerModernBackCallback()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putString(STATE_GAME_KEY, gameKey)
        outState.putString(STATE_DISPLAY_MODE, selectedDisplayMode)
        outState.putString(STATE_TARGET_LANG, selectedTargetLang)
        outState.putString(STATE_SOURCE_LANG, selectedSourceLang)
    }

    override fun onDestroy() {
        activeDialog?.dismiss()
        activeDialog = null
        unsavedDialog?.dismiss()
        unsavedDialog = null
        unregisterModernBackCallback()
        activeTestCancel?.cancel()
        activeTestCancel = null
        scope.cancel()
        super.onDestroy()
    }

    private fun showTrackedDialog(builder: AlertDialog.Builder, isUnsavedPrompt: Boolean = false): AlertDialog? {
        if (isFinishing || isDestroyed) return null
        activeDialog?.dismiss()
        val dlg = builder.create()
        dlg.setOnDismissListener {
            if (activeDialog === dlg) activeDialog = null
            if (isUnsavedPrompt && unsavedDialog === dlg) unsavedDialog = null
        }
        dlg.show()
        accentColor?.let { UiKit.tintAlertDialog(dlg, it) }
        activeDialog = dlg
        if (isUnsavedPrompt) {
            unsavedDialog = dlg
        }
        return dlg
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            handleNavigateBack()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        handleNavigateBack()
    }

    private fun registerModernBackCallback() {
        if (Build.VERSION.SDK_INT >= 33 && backInvokedCallback == null) {
            val cb = OnBackInvokedCallback {
                handleNavigateBack()
            }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(
                OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                cb
            )
            backInvokedCallback = cb
        }
    }

    private fun unregisterModernBackCallback() {
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = backInvokedCallback as? OnBackInvokedCallback ?: return
            try {
                onBackInvokedDispatcher.unregisterOnBackInvokedCallback(cb)
            } catch (_: Throwable) {
            }
            backInvokedCallback = null
        }
    }

    internal fun hasUnsavedChanges(): Boolean = captureFormSnapshot() != savedSnapshot

    private fun handleNavigateBack() {
        if (!hasUnsavedChanges()) {
            finish()
            return
        }
        if (unsavedDialog?.isShowing == true) return
        showTrackedDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.ai_translate_unsaved_title)
                .setMessage(R.string.ai_translate_unsaved_msg)
                .setPositiveButton(R.string.ai_translate_unsaved_save) { _, _ ->
                    saveConfig(showToast = true)
                    finish()
                }
                .setNeutralButton(R.string.ai_translate_unsaved_discard) { _, _ ->
                    finish()
                }
                .setNegativeButton(R.string.cancel, null),
            isUnsavedPrompt = true
        )
    }

    private fun bindViews() {
        switchEnabled = findViewById(R.id.switch_ai_enabled)
        headerSummary = findViewById(R.id.ai_header_summary)
        btnModeOverlay = findViewById(R.id.btn_ai_mode_overlay)
        btnModeInject = findViewById(R.id.btn_ai_mode_inject)
        modeHintView = findViewById(R.id.ai_mode_hint)
        overlayCard = findViewById(R.id.ai_overlay_card)
        btnTestConnection = findViewById(R.id.btn_ai_test_connection)
        btnClearCache = findViewById(R.id.btn_ai_clear_cache)
        testResultView = findViewById(R.id.ai_test_result)
        inputBaseUrl = findViewById(R.id.input_ai_base_url)
        inputApiKey = findViewById(R.id.input_ai_api_key)
        btnToggleKey = findViewById(R.id.btn_ai_toggle_key)
        inputModel = findViewById(R.id.input_ai_model)
        btnTargetLang = findViewById(R.id.btn_ai_target_lang)
        btnSourceLang = findViewById(R.id.btn_ai_source_lang)
        labelContextTurns = findViewById(R.id.label_ai_context_turns)
        seekContextTurns = findViewById(R.id.seek_ai_context_turns)
        labelPrefetch = findViewById(R.id.label_ai_prefetch)
        seekPrefetch = findViewById(R.id.seek_ai_prefetch)
        seekPrefetch.max = AiTranslateConfig.MAX_PREFETCH_COUNT - AiTranslateConfig.MIN_PREFETCH_COUNT
        labelTimeout = findViewById(R.id.label_ai_timeout)
        seekTimeout = findViewById(R.id.seek_ai_timeout)
        inputGlossary = findViewById(R.id.input_ai_glossary)
        inputCustomPrompt = findViewById(R.id.input_ai_custom_prompt)
        switchShowOriginal = findViewById(R.id.switch_ai_show_original)
        labelFontSize = findViewById(R.id.label_ai_font_size)
        seekFontSize = findViewById(R.id.seek_ai_font_size)
        labelAlpha = findViewById(R.id.label_ai_alpha)
        seekAlpha = findViewById(R.id.seek_ai_alpha)
        btnSave = findViewById(R.id.btn_ai_save)
    }

    private fun populatePresets() {
        val row = findViewById<LinearLayout>(R.id.ai_preset_row)
        row.removeAllViews()
        val accent = accentColor ?: UiKit.primaryColor(this)
        AiTranslateConfig.PROVIDER_PRESETS.forEachIndexed { index, preset ->
            val btn = Button(this, null, 0, R.style.Widget_Launcher_Button).apply {
                text = preset.label
                minHeight = UiKit.dpInt(this@AiTranslateSettingsActivity, 36)
                setPadding(
                    UiKit.dpInt(this@AiTranslateSettingsActivity, 12),
                    UiKit.dpInt(this@AiTranslateSettingsActivity, 6),
                    UiKit.dpInt(this@AiTranslateSettingsActivity, 12),
                    UiKit.dpInt(this@AiTranslateSettingsActivity, 6)
                )
                layoutParams = LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    if (index > 0) marginStart = UiKit.dpInt(this@AiTranslateSettingsActivity, 6)
                }
                UiKit.styleTonalAccentButton(this, accent)
                setOnClickListener {
                    val prevHost = extractHost(inputBaseUrl.text?.toString())
                    val nextHost = extractHost(preset.baseUrl)
                    if (!prevHost.isNullOrEmpty() && !nextHost.isNullOrEmpty() &&
                        !prevHost.equals(nextHost, ignoreCase = true) &&
                        !inputApiKey.text.isNullOrBlank()
                    ) {
                        inputApiKey.setText("")
                    }
                    inputBaseUrl.setText(preset.baseUrl)
                    inputModel.setText(preset.defaultModel)
                    refreshHeaderSummary()
                    Toast.makeText(
                        this@AiTranslateSettingsActivity,
                        getString(R.string.ai_translate_preset_applied, preset.label),
                        Toast.LENGTH_SHORT
                    ).show()
                }
            }
            row.addView(btn)
        }
    }

    private fun snapshotFromConfig(
        config: AiTranslateConfig.GlobalConfig,
        game: AiTranslateConfig.GameSettings
    ): FormSnapshot = FormSnapshot(
        enabled = game.enabled,
        displayMode = AiTranslateConfig.normalizeDisplayMode(game.displayMode),
        apiBaseUrl = config.apiBaseUrl.trim(),
        apiKey = config.apiKey.trim(),
        model = config.model.trim(),
        targetLanguage = game.targetLanguageOverride.trim().ifEmpty { config.targetLanguage.trim() },
        sourceLanguage = game.sourceLanguage.trim().ifEmpty { AiTranslateConfig.SOURCE_AUTO },
        contextTurns = config.contextTurns.coerceIn(
            AiTranslateConfig.MIN_CONTEXT_TURNS,
            AiTranslateConfig.MAX_CONTEXT_TURNS
        ),
        prefetchCount = config.prefetchCount.coerceIn(
            AiTranslateConfig.MIN_PREFETCH_COUNT,
            AiTranslateConfig.MAX_PREFETCH_COUNT
        ),
        timeoutSeconds = config.timeoutSeconds.coerceIn(
            AiTranslateConfig.MIN_TIMEOUT_SECONDS,
            AiTranslateConfig.MAX_TIMEOUT_SECONDS
        ),
        glossary = game.glossary.trim(),
        customPrompt = game.customPrompt.trim(),
        showOriginalText = config.showOriginalText,
        overlayFontSizeSp = config.overlayFontSizeSp.coerceIn(
            AiTranslateConfig.MIN_FONT_SIZE_SP,
            AiTranslateConfig.MAX_FONT_SIZE_SP
        ),
        overlayAlphaPercent = config.overlayAlphaPercent.coerceIn(
            AiTranslateConfig.MIN_ALPHA_PERCENT,
            AiTranslateConfig.MAX_ALPHA_PERCENT
        )
    )

    private fun captureFormSnapshot(): FormSnapshot = FormSnapshot(
        enabled = switchEnabled.isChecked,
        displayMode = AiTranslateConfig.normalizeDisplayMode(selectedDisplayMode),
        apiBaseUrl = inputBaseUrl.text?.toString()?.trim().orEmpty(),
        apiKey = inputApiKey.text?.toString()?.trim().orEmpty(),
        model = inputModel.text?.toString()?.trim().orEmpty(),
        targetLanguage = selectedTargetLang.trim(),
        sourceLanguage = selectedSourceLang.trim().ifEmpty { AiTranslateConfig.SOURCE_AUTO },
        contextTurns = (AiTranslateConfig.MIN_CONTEXT_TURNS + seekContextTurns.progress)
            .coerceIn(AiTranslateConfig.MIN_CONTEXT_TURNS, AiTranslateConfig.MAX_CONTEXT_TURNS),
        prefetchCount = (AiTranslateConfig.MIN_PREFETCH_COUNT + seekPrefetch.progress)
            .coerceIn(AiTranslateConfig.MIN_PREFETCH_COUNT, AiTranslateConfig.MAX_PREFETCH_COUNT),
        timeoutSeconds = (AiTranslateConfig.MIN_TIMEOUT_SECONDS + seekTimeout.progress)
            .coerceIn(AiTranslateConfig.MIN_TIMEOUT_SECONDS, AiTranslateConfig.MAX_TIMEOUT_SECONDS),
        glossary = inputGlossary.text?.toString()?.trim().orEmpty(),
        customPrompt = inputCustomPrompt.text?.toString()?.trim().orEmpty(),
        showOriginalText = switchShowOriginal.isChecked,
        overlayFontSizeSp = (AiTranslateConfig.MIN_FONT_SIZE_SP + seekFontSize.progress)
            .coerceIn(AiTranslateConfig.MIN_FONT_SIZE_SP, AiTranslateConfig.MAX_FONT_SIZE_SP),
        overlayAlphaPercent = (AiTranslateConfig.MIN_ALPHA_PERCENT + seekAlpha.progress)
            .coerceIn(AiTranslateConfig.MIN_ALPHA_PERCENT, AiTranslateConfig.MAX_ALPHA_PERCENT)
    )

    private fun loadIntoViews() {
        globalConfig = AiTranslateConfig.load(this)
        val game = globalConfig.forGame(gameKey)
        savedSnapshot = snapshotFromConfig(globalConfig, game)

        switchEnabled.isChecked = savedSnapshot.enabled
        selectedDisplayMode = savedSnapshot.displayMode
        inputBaseUrl.setText(savedSnapshot.apiBaseUrl)
        inputApiKey.setText(savedSnapshot.apiKey)
        inputModel.setText(savedSnapshot.model)
        selectedTargetLang = savedSnapshot.targetLanguage
        selectedSourceLang = savedSnapshot.sourceLanguage
        btnTargetLang.text = targetLanguageDisplayLabel(selectedTargetLang)
        btnSourceLang.text = sourceLanguageDisplayLabel(selectedSourceLang)

        seekContextTurns.progress = (savedSnapshot.contextTurns - AiTranslateConfig.MIN_CONTEXT_TURNS)
            .coerceIn(0, seekContextTurns.max)
        seekPrefetch.progress = (savedSnapshot.prefetchCount - AiTranslateConfig.MIN_PREFETCH_COUNT)
            .coerceIn(0, seekPrefetch.max)
        seekTimeout.progress = (savedSnapshot.timeoutSeconds - AiTranslateConfig.MIN_TIMEOUT_SECONDS)
            .coerceIn(0, seekTimeout.max)
        inputGlossary.setText(savedSnapshot.glossary)
        inputCustomPrompt.setText(savedSnapshot.customPrompt)

        switchShowOriginal.isChecked = savedSnapshot.showOriginalText
        seekFontSize.progress = (savedSnapshot.overlayFontSizeSp - AiTranslateConfig.MIN_FONT_SIZE_SP)
            .coerceIn(0, seekFontSize.max)
        seekAlpha.progress = (savedSnapshot.overlayAlphaPercent - AiTranslateConfig.MIN_ALPHA_PERCENT)
            .coerceIn(0, seekAlpha.max)

        updateSliderLabels()
        refreshHeaderSummary()
    }

    private fun applyAccent() {
        val accent = accentColor ?: UiKit.primaryColor(this)
        findViewById<View>(R.id.ai_header_card)?.background =
            UiKit.accentCard(this, accent, R.dimen.ui_radius_card, clickable = false)
        UiKit.tintSwitch(switchEnabled, accent)
        UiKit.tintSwitch(switchShowOriginal, accent)
        listOf(seekContextTurns, seekPrefetch, seekTimeout, seekFontSize, seekAlpha).forEach {
            UiKit.tintSeekBar(it, accent)
        }
        listOf(btnTestConnection, btnClearCache, btnTargetLang, btnSourceLang).forEach {
            UiKit.styleTonalAccentButton(it, accent)
        }
        btnToggleKey.setTextColor(UiKit.accentOnSurface(this, accent))
        btnSave.background = UiKit.accentButtonBackground(this, accent, 14f)
        btnSave.setTextColor(UiKit.contrastOn(accent))
        updateModeButtonsUi()
    }

    private fun updateModeButtonsUi() {
        val accent = accentColor ?: UiKit.primaryColor(this)
        val isInject = selectedDisplayMode == AiTranslateConfig.MODE_INJECT
        if (isInject) {
            btnModeInject.background = UiKit.accentButtonBackground(this, accent, 12f)
            btnModeInject.setTextColor(UiKit.contrastOn(accent))
            UiKit.styleTonalAccentButton(btnModeOverlay, accent)
            modeHintView.setText(
                if (isAi5Engine) R.string.ai_translate_mode_inject_hint_ai5
                else R.string.ai_translate_mode_inject_hint
            )
            overlayCard.visibility = View.GONE
        } else {
            btnModeOverlay.background = UiKit.accentButtonBackground(this, accent, 12f)
            btnModeOverlay.setTextColor(UiKit.contrastOn(accent))
            UiKit.styleTonalAccentButton(btnModeInject, accent)
            modeHintView.setText(R.string.ai_translate_mode_overlay_hint)
            overlayCard.visibility = View.VISIBLE
        }
    }

    private fun wireListeners() {
        btnToggleKey.setOnClickListener {
            apiKeyVisible = !apiKeyVisible
            val sel = inputApiKey.selectionEnd.coerceAtLeast(0)
            inputApiKey.transformationMethod = if (apiKeyVisible) {
                HideReturnsTransformationMethod.getInstance()
            } else {
                PasswordTransformationMethod.getInstance()
            }
            inputApiKey.setSelection(sel.coerceAtMost(inputApiKey.text?.length ?: 0))
            btnToggleKey.setText(if (apiKeyVisible) R.string.ai_translate_hide_key else R.string.ai_translate_show_key)
        }

        btnTargetLang.setOnClickListener { showTargetLanguagePicker() }
        btnSourceLang.setOnClickListener { showSourceLanguagePicker() }

        val sliderListener = object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(seekBar: SeekBar?, progress: Int, fromUser: Boolean) {
                updateSliderLabels()
            }
            override fun onStartTrackingTouch(seekBar: SeekBar?) {}
            override fun onStopTrackingTouch(seekBar: SeekBar?) {}
        }
        seekContextTurns.setOnSeekBarChangeListener(sliderListener)
        seekPrefetch.setOnSeekBarChangeListener(sliderListener)
        seekTimeout.setOnSeekBarChangeListener(sliderListener)
        seekFontSize.setOnSeekBarChangeListener(sliderListener)
        seekAlpha.setOnSeekBarChangeListener(sliderListener)

        switchEnabled.setOnCheckedChangeListener { _, _ ->
            refreshHeaderSummary()
        }

        btnModeOverlay.setOnClickListener {
            if (selectedDisplayMode != AiTranslateConfig.MODE_OVERLAY) {
                selectedDisplayMode = AiTranslateConfig.MODE_OVERLAY
                updateModeButtonsUi()
                refreshHeaderSummary()
            }
        }
        btnModeInject.setOnClickListener {
            if (selectedDisplayMode != AiTranslateConfig.MODE_INJECT) {
                selectedDisplayMode = AiTranslateConfig.MODE_INJECT
                updateModeButtonsUi()
                refreshHeaderSummary()
            }
        }

        btnTestConnection.setOnClickListener { runConnectionTest() }
        btnClearCache.setOnClickListener { confirmClearCache() }
        btnSave.setOnClickListener {
            saveConfig(showToast = true)
            refreshHeaderSummary()
        }
    }

    private fun updateSliderLabels() {
        val turns = AiTranslateConfig.MIN_CONTEXT_TURNS + seekContextTurns.progress
        val prefetch = AiTranslateConfig.MIN_PREFETCH_COUNT + seekPrefetch.progress
        val timeout = AiTranslateConfig.MIN_TIMEOUT_SECONDS + seekTimeout.progress
        val fontSp = AiTranslateConfig.MIN_FONT_SIZE_SP + seekFontSize.progress
        val alphaPct = AiTranslateConfig.MIN_ALPHA_PERCENT + seekAlpha.progress

        labelContextTurns.text = getString(R.string.ai_translate_context_turns_fmt, turns)
        labelPrefetch.text = if (prefetch <= 0) {
            getString(R.string.ai_translate_prefetch_off)
        } else {
            getString(R.string.ai_translate_prefetch_fmt, prefetch)
        }
        labelTimeout.text = getString(R.string.ai_translate_timeout_fmt, timeout)
        labelFontSize.text = getString(R.string.ai_translate_font_size_fmt, fontSp)
        labelAlpha.text = getString(R.string.ai_translate_alpha_fmt, alphaPct)
    }

    private fun refreshHeaderSummary() {
        val model = inputModel.text?.toString()?.trim().orEmpty().ifEmpty { AiTranslateConfig.DEFAULT_MODEL }
        val appCtx = applicationContext
        val key = gameKey
        scope.launch {
            val cached = withContext(Dispatchers.IO) { AiTranslateCache.count(appCtx, key) }
            if (isFinishing || isDestroyed) return@launch
            headerSummary.text = getString(
                R.string.ai_translate_header_summary,
                model,
                effectiveSelectedTargetLanguage(),
                cached
            )
        }
    }

    private fun buildConfigFromInputs(): AiTranslateConfig.GlobalConfig {
        val latest = AiTranslateConfig.load(this)
        val updatedGames = LinkedHashMap(latest.games)
        updatedGames[gameKey] = AiTranslateConfig.GameSettings(
            enabled = switchEnabled.isChecked,
            displayMode = selectedDisplayMode,
            sourceLanguage = selectedSourceLang,
            targetLanguageOverride = "",
            glossary = inputGlossary.text?.toString()?.trim().orEmpty(),
            customPrompt = inputCustomPrompt.text?.toString()?.trim().orEmpty()
        )
        return latest.copy(
            apiBaseUrl = inputBaseUrl.text?.toString()?.trim().orEmpty(),
            apiKey = inputApiKey.text?.toString()?.trim().orEmpty(),
            model = inputModel.text?.toString()?.trim().orEmpty(),
            targetLanguage = selectedTargetLang.trim(),
            contextTurns = AiTranslateConfig.MIN_CONTEXT_TURNS + seekContextTurns.progress,
            prefetchCount = AiTranslateConfig.MIN_PREFETCH_COUNT + seekPrefetch.progress,
            timeoutSeconds = AiTranslateConfig.MIN_TIMEOUT_SECONDS + seekTimeout.progress,
            showOriginalText = switchShowOriginal.isChecked,
            overlayFontSizeSp = AiTranslateConfig.MIN_FONT_SIZE_SP + seekFontSize.progress,
            overlayAlphaPercent = AiTranslateConfig.MIN_ALPHA_PERCENT + seekAlpha.progress,
            games = updatedGames
        )
    }

    private fun saveConfig(showToast: Boolean): AiTranslateConfig.GlobalConfig {
        val saved = AiTranslateConfig.save(this, buildConfigFromInputs())
        globalConfig = saved
        savedSnapshot = snapshotFromConfig(saved, saved.forGame(gameKey))
        if (showToast) {
            Toast.makeText(this, R.string.ai_translate_saved, Toast.LENGTH_SHORT).show()
        }
        return saved
    }

    private fun runConnectionTest() {
        if (testInFlight) return
        val draft = buildConfigFromInputs().effectiveForGame(this, gameKey)
        if (!draft.isEndpointConfigured()) {
            showTestMessage(getString(R.string.ai_translate_err_missing_endpoint), isError = true)
            return
        }
        if (!draft.isReadyToTranslate()) {
            showTestMessage(getString(R.string.ai_translate_err_missing_key), isError = true)
            return
        }
        testInFlight = true
        btnTestConnection.isEnabled = false
        showTestMessage(getString(R.string.ai_translate_testing), isError = false)
        val cancelHandle = OpenAiTranslateClient.CancelHandle()
        activeTestCancel = cancelHandle

        scope.launch {
            val outcome = withContext(Dispatchers.IO) {
                try {
                    Result.success(OpenAiTranslateClient.testConnection(draft, cancelHandle))
                } catch (e: Throwable) {
                    Result.failure(e)
                }
            }
            testInFlight = false
            activeTestCancel = null
            if (isFinishing || isDestroyed) return@launch
            btnTestConnection.isEnabled = true
            outcome.onSuccess { res ->
                showTestMessage(
                    getString(R.string.ai_translate_test_ok, res.latencyMs, res.translatedText),
                    isError = false
                )
            }.onFailure { err ->
                showTestMessage(
                    getString(R.string.ai_translate_test_fail, err.message ?: err.javaClass.simpleName),
                    isError = true
                )
            }
        }
    }

    private fun showTestMessage(msg: String, isError: Boolean) {
        testResultView.text = msg
        testResultView.setTextColor(
            if (isError) getColor(R.color.tone_danger_fg) else getColor(R.color.ui_text_secondary)
        )
        testResultView.visibility = View.VISIBLE
    }

    private fun confirmClearCache() {
        showTrackedDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.ai_translate_clear_cache_title)
                .setMessage(R.string.ai_translate_clear_cache_msg)
                .setPositiveButton(R.string.ok) { _, _ ->
                    val appCtx = applicationContext
                    val key = gameKey
                    scope.launch {
                        withContext(Dispatchers.IO) { AiTranslateCache.clear(appCtx, key) }
                        if (isFinishing || isDestroyed) return@launch
                        Toast.makeText(
                            this@AiTranslateSettingsActivity,
                            R.string.ai_translate_cache_cleared,
                            Toast.LENGTH_SHORT
                        ).show()
                        refreshHeaderSummary()
                    }
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun effectiveSelectedTargetLanguage(): String =
        AiTranslateConfig.effectiveTargetLanguage(this, selectedTargetLang)

    private fun followAppTargetLanguageLabel(): String =
        getString(R.string.ai_translate_target_lang_follow_app, AiTranslateConfig.defaultTargetLanguage(this))

    private fun targetLanguageDisplayLabel(rawTarget: String): String {
        val trimmed = rawTarget.trim()
        return if (trimmed.isEmpty()) followAppTargetLanguageLabel() else trimmed
    }

    private fun applySelectedTargetLanguage(value: String) {
        selectedTargetLang = value.trim()
        btnTargetLang.text = targetLanguageDisplayLabel(selectedTargetLang)
        refreshHeaderSummary()
    }

    private fun showTargetLanguageInputDialog() {
        val hintView = TextView(this).apply {
            text = getString(
                R.string.ai_translate_target_lang_hint,
                AiTranslateConfig.defaultTargetLanguage(this@AiTranslateSettingsActivity)
            )
            textSize = 13f
            setTextColor(getColor(R.color.ui_text_secondary))
        }
        val input = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_TEXT
            isSingleLine = true
            setText(selectedTargetLang)
            setSelection(text.length)
            hint = getString(R.string.ai_translate_target_lang_example)
        }
        val container = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            addView(
                hintView,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    bottomMargin = UiKit.dpInt(this@AiTranslateSettingsActivity, 8)
                }
            )
            addView(
                input,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
        }
        showTrackedDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.ai_translate_target_lang)
                .setView(UiKit.dialogContent(this, container))
                .setPositiveButton(R.string.ok) { _, _ ->
                    applySelectedTargetLanguage(input.text?.toString().orEmpty())
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showTargetLanguagePicker() {
        val options = AiTranslateConfig.TARGET_LANGUAGE_OPTIONS
        val labels = buildList {
            add(followAppTargetLanguageLabel())
            addAll(options)
            add(getString(R.string.ai_translate_target_lang_custom))
        }
        val trimmed = selectedTargetLang.trim()
        val presetIdx = options.indexOf(trimmed)
        val checked = when {
            trimmed.isEmpty() -> 0
            presetIdx >= 0 -> presetIdx + 1
            else -> options.size + 1
        }
        showTrackedDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.ai_translate_target_lang)
                .setSingleChoiceItems(labels.toTypedArray(), checked) { dialog, which ->
                    dialog.dismiss()
                    when {
                        which == 0 -> applySelectedTargetLanguage("")
                        which == options.size + 1 -> showTargetLanguageInputDialog()
                        else -> applySelectedTargetLanguage(options[which - 1])
                    }
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun showSourceLanguagePicker() {
        val rawOptions = AiTranslateConfig.SOURCE_LANGUAGE_OPTIONS
        val labels = rawOptions.map { sourceLanguageDisplayLabel(it) }.toTypedArray()
        val checked = rawOptions.indexOf(selectedSourceLang).coerceAtLeast(0)
        showTrackedDialog(
            AlertDialog.Builder(this)
                .setTitle(R.string.ai_translate_source_lang)
                .setSingleChoiceItems(labels, checked) { dialog, which ->
                    selectedSourceLang = rawOptions[which]
                    btnSourceLang.text = labels[which]
                    dialog.dismiss()
                }
                .setNegativeButton(R.string.cancel, null)
        )
    }

    private fun extractHost(rawUrl: String?): String? {
        val trimmed = rawUrl?.trim().orEmpty()
        if (trimmed.isEmpty()) return null
        return try {
            java.net.URI(trimmed).host?.lowercase(java.util.Locale.ROOT)
        } catch (_: Throwable) {
            null
        }
    }

    private fun sourceLanguageDisplayLabel(code: String): String =
        if (code == AiTranslateConfig.SOURCE_AUTO) getString(R.string.ai_translate_source_auto) else code
}
