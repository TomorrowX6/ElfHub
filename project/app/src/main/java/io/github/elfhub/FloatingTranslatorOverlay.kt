package io.github.elfhub

import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Handler
import android.os.Looper
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.ArrayDeque
import java.util.Collections
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CountDownLatch
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.abs
import kotlin.math.roundToInt

/**
 * Pure text normalization & utterance filtering helpers for live captured dialogue.
 */
internal object AiTranslateTextPipeline {
    private const val MAX_SOURCE_CHARS = 1800

    fun normalizeCapturedText(raw: String): String {
        val unified = raw.replace("\r\n", "\n").replace('\r', '\n')
        val lines = unified.lines()
            .map { it.trimEnd() }
            .dropWhile { it.isBlank() }
            .dropLastWhile { it.isBlank() }
        val joined = lines.joinToString("\n").trim()
        return if (joined.length > MAX_SOURCE_CHARS) joined.substring(0, MAX_SOURCE_CHARS) else joined
    }

    /**
     * Filters out pure punctuation, control glyphs, and numeric counters so we don't
     * waste API calls on dialogue prompts like "▼" or "……" or "123".
     */
    fun isMeaningfulText(text: String): Boolean {
        val cleaned = normalizeCapturedText(text)
        if (cleaned.isEmpty()) return false
        var hasWordChar = false
        for (ch in cleaned) {
            val type = Character.getType(ch)
            val isLetter = Character.isLetter(ch) ||
                type == Character.OTHER_LETTER.toInt() ||
                (ch in '\u3040'..'\u30FF') || // Hiragana & Katakana
                (ch in '\u4E00'..'\u9FFF') || // CJK Unified Ideographs
                (ch in '\uAC00'..'\uD7AF')    // Hangul
            if (isLetter) {
                hasWordChar = true
                break
            }
        }
        return hasWordChar
    }
}

/**
 * Pure sliding-window planner for dynamic rolling lookahead pre-translation.
 *
 * Maintains a target ahead-of-cursor buffer (default 16 lines) and automatically dispatches
 * refill batches of `refillStep = (target / 2).coerceIn(4, 8)` (8 lines for target=16) as soon
 * as cached/in-flight headroom drops by `refillStep` or immediate runway gets low, avoiding
 * both single-line click spam and pauses between lookahead batches.
 */
internal object PrefetchWindowPlanner {
    const val FIRST_WAVE_SIZE = 4
    const val MIN_REFILL_STEP = 4
    const val MAX_REFILL_STEP = 8

    data class Plan(
        val chunkSizes: List<Int>,
        val hasOverflow: Boolean
    ) {
        val totalPlanned: Int get() = chunkSizes.sum()
    }

    fun computeRefillStep(targetCount: Int): Int {
        if (targetCount <= 0) return 0
        if (targetCount <= MIN_REFILL_STEP) return targetCount
        return (targetCount / 2).coerceIn(MIN_REFILL_STEP, MAX_REFILL_STEP)
    }

    /**
     * Computes which uncached batches to dispatch next.
     *
     * @param targetCount Configured lookahead buffer size (e.g. 16).
     * @param readyFlags Ordered flags for upcoming meaningful lines (`true` = cached or in-flight,
     *        `false` = uncached and eligible to translate). Length <= [targetCount].
     * @param availableSlots Remaining concurrent prefetch worker slots (>= 0).
     */
    fun plan(
        targetCount: Int,
        readyFlags: List<Boolean>,
        availableSlots: Int
    ): Plan {
        if (targetCount <= 0 || availableSlots <= 0 || readyFlags.isEmpty()) {
            return Plan(emptyList(), false)
        }
        val windowSize = minOf(targetCount, readyFlags.size)
        var contiguousReady = 0
        var uncachedCount = 0
        for (i in 0 until windowSize) {
            if (readyFlags[i]) {
                if (uncachedCount == 0) {
                    contiguousReady++
                }
            } else {
                uncachedCount++
            }
        }
        if (uncachedCount == 0) {
            return Plan(emptyList(), false)
        }

        val refillStep = computeRefillStep(targetCount)
        val runwayFloor = minOf(refillStep, windowSize)
        // Steady state: at least `refillStep` (e.g. 8) unbroken lines are already ready right
        // ahead of the player and fewer than `refillStep` slots are uncached out of `targetCount`
        // (e.g. 9..16 ready out of 16). Hold until `refillStep` (8) uncached lines accumulate so
        // refills fire as clean 8-line rolling batches instead of 1-line click storms.
        if (contiguousReady >= runwayFloor && uncachedCount < refillStep) {
            return Plan(emptyList(), false)
        }

        val chunks = ArrayList<Int>(availableSlots)
        var offset = 0
        if (contiguousReady == 0 && uncachedCount > FIRST_WAVE_SIZE) {
            chunks.add(FIRST_WAVE_SIZE)
            offset = FIRST_WAVE_SIZE
        }
        while (offset < uncachedCount && chunks.size < availableSlots) {
            val take = minOf(refillStep, uncachedCount - offset)
            chunks.add(take)
            offset += take
        }
        return Plan(chunks, hasOverflow = offset < uncachedCount)
    }
}

/**
 * In-game AI translator controller supporting two mutually exclusive modes across
 * AI6WIN and AI5WIN:
 * - [AiTranslateConfig.MODE_OVERLAY]: polls native text capture and displays results in
 *   a draggable subtitle bar (toggled on/off from the floating quick menu; transparent mode
 *   hides all chrome and renders only translated text, restorable from the floating quick menu).
 * - [AiTranslateConfig.MODE_INJECT]: intercepts dialogue via [AiTranslateBridge.InjectTranslator]
 *   with parallel chunked lookahead pre-translation, HTTP keep-alive reuse, and non-blocking
 *   poll handoff so SDLThread stays responsive.
 */
internal class FloatingTranslatorOverlay(
    private val activity: ElfGameActivity
) : AiTranslateBridge.InjectTranslator {
    companion object {
        private const val POLL_INTERVAL_MS = 120L
        private const val LINE_DEBOUNCE_MS = 160L
        private const val MAX_BATCHED_LINES = 6
        private const val MAX_BATCHED_CHARS = 600
        private const val MAX_MENU_BATCH_ITEMS = 16
        private const val MAX_CONCURRENT_PREFETCH_CHUNKS = 3
        private const val MAX_IN_FLIGHT_PREFETCH_KEYS = 40
        private const val FAST_HIT_CACHE_MAX = 2048
        private const val CACHE_FLUSH_DEBOUNCE_MS = 5_000L
        private const val URGENT_FAILED_KEY_TTL_MS = 5_000L
        private const val PREFETCH_FAILED_KEY_TTL_MS = 6_000L
        private const val PREFETCH_ERROR_BACKOFF_MS = 10_000L
        private const val AUTH_ERROR_BACKOFF_MS = 15_000L
        private const val URGENT_ERROR_BACKOFF_MS = 6_000L
    }

    private class PendingSlot {
        private val latch = CountDownLatch(1)
        val started = AtomicBoolean(false)
        val urgentRequested = AtomicBoolean(false)
        @Volatile
        var completed: Boolean = false
            private set
        @Volatile
        var result: String? = null
            private set

        fun complete(value: String?) {
            if (!completed) {
                result = value
                completed = true
            }
            latch.countDown()
        }

        fun await(timeoutMs: Long): String? {
            return try {
                if (latch.await(timeoutMs, TimeUnit.MILLISECONDS)) result else null
            } catch (_: InterruptedException) {
                Thread.currentThread().interrupt()
                null
            }
        }
    }

    private val handler = Handler(Looper.getMainLooper())
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private data class FastHitEntry(
        val key: String,
        val normalizedSource: String,
        val translated: String
    )

    /** Dedicated foreground pool so on-screen dialogue & active choice menus never wait behind lookahead prefetch. */
    private val urgentExecutor: ExecutorService = Executors.newFixedThreadPool(2) { r ->
        Thread(r, "AiTranslateUrgent").apply { isDaemon = true }
    }
    /** Dedicated background pool strictly for speculative lookahead batches. */
    private val prefetchExecutor: ExecutorService = Executors.newFixedThreadPool(3) { r ->
        Thread(r, "AiTranslatePrefetch").apply { isDaemon = true }
    }
    /** Offloads lookahead window scanning, SHA-256 key generation, and planning off SDLThread. */
    private val prefetchPlannerExecutor: ExecutorService = Executors.newSingleThreadExecutor { r ->
        Thread(r, "AiTranslatePlan").apply { isDaemon = true }
    }
    private val queuedPrefetchWindow = AtomicReference<List<String>?>(null)
    private val prefetchPlannerScheduled = AtomicBoolean(false)
    /** Lock-free hot cache (raw source -> key + sanitized translation) for sub-millisecond SDLThread hits & polls. */
    private val fastHitCache = ConcurrentHashMap<String, FastHitEntry>(256)
    private val activePrefetchChunks = AtomicInteger(0)
    private val consecutiveApiErrors = AtomicInteger(0)
    private val prefetchBackoffUntilMs = AtomicLong(0L)
    private val urgentBackoffUntilMs = AtomicLong(0L)
    private val recentUrgentFailedKeys = HashMap<String, Long>()
    private val recentPrefetchFailedKeys = HashMap<String, Long>()
    private var latestPendingPrefetch: List<String>? = null
    private val contextLock = Any()
    private val inFlightLock = Any()
    private val activeInjectHandles = Collections.synchronizedSet(HashSet<OpenAiTranslateClient.CancelHandle>())

    private var rootContainer: FrameLayout? = null
    private var subtitleCard: LinearLayout? = null
    private var headerRow: LinearLayout? = null
    private var statusDot: View? = null
    private var statusLabel: TextView? = null
    private var btnToggleOriginal: ImageView? = null
    private var btnToggleTransparent: ImageView? = null
    private var btnToggleLock: ImageView? = null
    private var btnRetry: ImageView? = null
    private var btnPause: ImageView? = null
    private var originalTextView: TextView? = null
    private var translatedTextView: TextView? = null

    @Volatile
    private var config: AiTranslateConfig.EffectiveConfig =
        AiTranslateConfig.GlobalConfig().effectiveForGame(null)
    @Volatile
    private var cache: AiTranslateCache? = null
    private var cacheGameKey: String? = null
    @Volatile
    private var isResumed = true
    @Volatile
    private var isPausedByUser = false
    @Volatile
    private var isDestroyed = false
    @Volatile
    private var cacheFlushScheduled = false

    private var lastCapturedSeq = 0L
    private val pendingLines = ArrayList<String>()
    private var lastTranslatedSource: String? = null
    private var currentSourceText: String? = null
    private var activeJob: Job? = null
    @Volatile
    private var activeCancelHandle: OpenAiTranslateClient.CancelHandle? = null

    private val recentContext = ArrayDeque<Pair<String, String>>()
    private val inFlightSlots = HashMap<String, PendingSlot>()
    private val statelessVerifiedKeys = LinkedHashSet<String>()

    private val pollRunnable = object : Runnable {
        override fun run() {
            if (isDestroyed || !isResumed || !config.enabled || config.isInjectMode || isPausedByUser) return
            pollOnce()
            handler.postDelayed(this, POLL_INTERVAL_MS)
        }
    }

    private val flushLinesRunnable = Runnable {
        flushPendingLines()
    }

    private val flushCacheRunnable = Runnable {
        cacheFlushScheduled = false
        flushCacheAsync()
    }

    fun attach(initiallyResumed: Boolean = true) {
        if (isDestroyed || rootContainer != null) return
        isResumed = initiallyResumed
        val container = FrameLayout(activity).apply {
            layoutParams = FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
            clipChildren = false
            clipToPadding = false
            isClickable = false
            isFocusable = false
            visibility = View.GONE
        }

        val card = buildSubtitleCard()
        container.addView(card)

        rootContainer = container
        subtitleCard = card

        activity.addContentView(
            container,
            FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        )
        var lastParentW = 0
        var lastParentH = 0
        container.addOnLayoutChangeListener { _, left, top, right, bottom, _, _, _, _ ->
            val w = right - left
            val h = bottom - top
            if (w > 0 && h > 0 && (w != lastParentW || h != lastParentH)) {
                lastParentW = w
                lastParentH = h
                positionCardFromConfig()
            }
        }
        card.addOnLayoutChangeListener { _, _, top, _, bottom, _, oldTop, _, oldBottom ->
            val h = bottom - top
            val oldH = oldBottom - oldTop
            if (h > 0 && h != oldH) {
                clampCardToParent(card)
            }
        }
        reloadConfigAndSync()
    }

    internal fun configureForTest(
        effectiveConfig: AiTranslateConfig.EffectiveConfig,
        testCache: AiTranslateCache
    ) {
        config = effectiveConfig
        cache = testCache
        cacheGameKey = effectiveConfig.gameKey.ifEmpty { "__test__" }
        fastHitCache.clear()
        isResumed = true
        isPausedByUser = false
        isDestroyed = false
    }

    fun reloadConfigAndSync() {
        if (isDestroyed) return
        val gameKey = activity.currentAiTranslateGameKey()
        val next = AiTranslateConfig.load(activity).effectiveForGame(activity, gameKey)
        val prevEnabled = config.enabled
        val prevRevision = config.revision
        config = next
        if (next.revision != prevRevision) {
            fastHitCache.clear()
            clearErrorBackoff()
        }

        if (!next.enabled) {
            stopPolling()
            cancelInFlight()
            AiTranslateBridge.setCaptureEnabled(false)
            AiTranslateBridge.setInjectEnabled(false)
            AiTranslateBridge.setInjectTranslator(null)
            rootContainer?.visibility = View.GONE
            if (prevEnabled) {
                flushCacheNowAsync()
            }
            return
        }

        val currentCache = cache
        val effectiveCacheKey = next.gameKey.ifEmpty { "__default__" }
        if (currentCache == null || cacheGameKey != effectiveCacheKey) {
            flushCacheNowAsync()
            fastHitCache.clear()
            cache = AiTranslateCache.open(activity, effectiveCacheKey)
            cacheGameKey = effectiveCacheKey
        } else if (currentCache.wasClearedExternally()) {
            handler.removeCallbacks(flushCacheRunnable)
            cacheFlushScheduled = false
            fastHitCache.clear()
            cache = AiTranslateCache.open(activity, effectiveCacheKey)
        }

        val activeNow = isResumed && !isPausedByUser
        if (next.isInjectMode) {
            stopPolling()
            cancelOverlayInFlight()
            AiTranslateBridge.setCaptureEnabled(false)
            AiTranslateBridge.setInjectTranslator(if (activeNow) this else null)
            AiTranslateBridge.setInjectEnabled(activeNow)

            subtitleCard?.visibility = View.GONE
            rootContainer?.visibility = View.GONE
            return
        }

        AiTranslateBridge.setInjectEnabled(false)
        AiTranslateBridge.setInjectTranslator(null)
        cancelInjectInFlight()

        applyVisualStyle()
        rootContainer?.visibility = View.VISIBLE
        subtitleCard?.visibility = View.VISIBLE
        positionCardFromConfig()

        if (!next.isReadyToTranslate()) {
            setStatus(0xFFE86A5A.toInt(), activity.getString(R.string.ai_translate_status_unconfigured))
            translatedTextView?.text = activity.getString(R.string.ai_translate_overlay_need_setup)
            originalTextView?.visibility = View.GONE
        } else if (currentSourceText == null) {
            setStatus(0xFF4CD964.toInt(), activity.getString(R.string.ai_translate_status_ready))
            translatedTextView?.text = activity.getString(R.string.ai_translate_overlay_waiting)
            originalTextView?.visibility = View.GONE
        }

        AiTranslateBridge.setCaptureEnabled(activeNow)
        if (activeNow) {
            startPolling()
        } else {
            stopPolling()
        }
    }

    fun onActivityResume() {
        isResumed = true
        reloadConfigAndSync()
    }

    private var savedVisibilityBeforeCapture: Int? = null

    fun setTemporarilyHidden(hidden: Boolean) {
        val container = rootContainer ?: return
        if (hidden) {
            if (savedVisibilityBeforeCapture == null) {
                savedVisibilityBeforeCapture = container.visibility
            }
            container.visibility = View.INVISIBLE
        } else {
            val prev = savedVisibilityBeforeCapture
            savedVisibilityBeforeCapture = null
            if (prev != null) {
                container.visibility = prev
            }
        }
    }

    fun onActivityPause() {
        isResumed = false
        stopPolling()
        cancelInFlight()
        AiTranslateBridge.setCaptureEnabled(false)
        AiTranslateBridge.setInjectEnabled(false)
        AiTranslateBridge.setInjectTranslator(null)
        flushCacheNowAsync()
    }

    fun destroy(): Thread? {
        if (isDestroyed) return null
        isDestroyed = true
        stopPolling()
        cancelInFlight()
        handler.removeCallbacks(flushCacheRunnable)
        cacheFlushScheduled = false
        AiTranslateBridge.setCaptureEnabled(false)
        AiTranslateBridge.setInjectEnabled(false)
        AiTranslateBridge.setInjectTranslator(null)
        val c = cache
        cache = null
        val flushThread = if (c != null) {
            Thread({ c.flushToDisk() }, "ElfHubAiCacheFlush").apply { start() }
        } else {
            null
        }
        urgentExecutor.shutdownNow()
        prefetchExecutor.shutdownNow()
        prefetchPlannerExecutor.shutdownNow()
        fastHitCache.clear()
        scope.cancel()
        rootContainer?.let { v ->
            (v.parent as? ViewGroup)?.removeView(v)
        }
        rootContainer = null
        return flushThread
    }

    private fun cacheKeyFor(source: String, cfg: AiTranslateConfig.EffectiveConfig): String =
        AiTranslateCache.buildKey(
            sourceText = source,
            targetLanguage = cfg.targetLanguage,
            glossary = cfg.glossary,
            customPrompt = cfg.customPrompt,
            sourceLanguage = cfg.sourceLanguage,
            model = cfg.model
        )

    private fun legacyCacheKeyFor(source: String, cfg: AiTranslateConfig.EffectiveConfig): String? =
        if (cfg.customPrompt.isBlank() && cfg.sourceLanguage == AiTranslateConfig.SOURCE_AUTO) {
            AiTranslateCache.buildLegacyKey(source, cfg.targetLanguage, cfg.glossary)
        } else {
            null
        }

    private fun putFastHit(rawSource: String, normalizedSource: String, key: String, translated: String) {
        if (translated.isEmpty()) return
        if (fastHitCache.size >= FAST_HIT_CACHE_MAX) {
            fastHitCache.clear()
        }
        val entry = FastHitEntry(key, normalizedSource, translated)
        fastHitCache[normalizedSource] = entry
        if (rawSource != normalizedSource) {
            fastHitCache[rawSource] = entry
        }
    }

    private fun removeFastHit(rawSource: String, normalizedSource: String, key: String) {
        fastHitCache.remove(rawSource)
        fastHitCache.remove(normalizedSource)
        fastHitCache.entries.removeIf { it.value.key == key }
    }

    private fun cacheGetByKey(key: String, source: String, cfg: AiTranslateConfig.EffectiveConfig): String? {
        val c = cache ?: return null
        val raw = c.getByKey(key, legacyCacheKeyFor(source, cfg)) ?: return null
        if (c.isKeySanitized(key)) {
            return raw
        }
        val cleaned = OpenAiTranslateClient.sanitizeSingleTranslation(source, raw)
        if (cleaned.isEmpty()) return null
        if (cleaned != raw) {
            c.putByKey(key, cleaned, sanitized = true)
            scheduleCacheFlush()
        } else {
            c.markKeySanitized(key)
        }
        return cleaned
    }

    private fun cacheGet(source: String, cfg: AiTranslateConfig.EffectiveConfig): String? =
        cacheGetByKey(cacheKeyFor(source, cfg), source, cfg)

    private fun cachePutByKey(
        key: String,
        translated: String,
        normalizedSource: String? = null,
        rawSource: String? = null
    ) {
        cache?.putByKey(key, translated, sanitized = true)
        if (normalizedSource != null && translated.isNotBlank()) {
            val trimmed = translated.trim()
            val prev = fastHitCache[normalizedSource]
            if (prev != null && prev.translated != trimmed) {
                fastHitCache.entries.removeIf { it.value.key == key }
            }
            putFastHit(rawSource ?: normalizedSource, normalizedSource, key, trimmed)
        }
    }

    private fun cacheRemoveByKey(key: String, source: String, cfg: AiTranslateConfig.EffectiveConfig, rawSource: String = source) {
        removeFastHit(rawSource, source, key)
        if (cache?.removeByKey(key, legacyCacheKeyFor(source, cfg)) == true) {
            scheduleCacheFlush()
        }
    }

    private fun cachePut(source: String, cfg: AiTranslateConfig.EffectiveConfig, translated: String) {
        cachePutByKey(cacheKeyFor(source, cfg), translated)
    }

    private fun clearErrorBackoff() {
        consecutiveApiErrors.set(0)
        prefetchBackoffUntilMs.set(0L)
        urgentBackoffUntilMs.set(0L)
        synchronized(inFlightLock) {
            recentUrgentFailedKeys.clear()
            recentPrefetchFailedKeys.clear()
            statelessVerifiedKeys.clear()
        }
    }

    private fun isKeyRecentlyFailedLocked(map: HashMap<String, Long>, key: String, nowMs: Long): Boolean {
        val until = map[key] ?: return false
        if (nowMs < until) return true
        map.remove(key)
        return false
    }

    private fun markKeyRecentlyFailed(map: HashMap<String, Long>, key: String, ttlMs: Long) {
        val nowMs = System.currentTimeMillis()
        synchronized(inFlightLock) {
            if (map.size > 128) {
                val it = map.entries.iterator()
                while (it.hasNext()) {
                    if (it.next().value <= nowMs) it.remove()
                }
            }
            map[key] = nowMs + ttlMs
        }
    }

    private fun recordApiSuccess() {
        consecutiveApiErrors.set(0)
        prefetchBackoffUntilMs.set(0L)
        urgentBackoffUntilMs.set(0L)
    }

    private fun recordApiFailure(error: Throwable, isUrgent: Boolean) {
        val nowMs = System.currentTimeMillis()
        val translateErr = error as? OpenAiTranslateClient.TranslateException
        val httpCode = translateErr?.httpCode ?: 0
        val retryAfterMs = translateErr?.retryAfterMs ?: -1L
        val errors = consecutiveApiErrors.incrementAndGet()
        when (httpCode) {
            401, 403, 404 -> {
                prefetchBackoffUntilMs.accumulateAndGet(nowMs + AUTH_ERROR_BACKOFF_MS, ::maxOf)
                urgentBackoffUntilMs.accumulateAndGet(nowMs + AUTH_ERROR_BACKOFF_MS, ::maxOf)
            }
            429 -> {
                val prefetchDelay = if (retryAfterMs > 0L) maxOf(PREFETCH_ERROR_BACKOFF_MS, retryAfterMs) else PREFETCH_ERROR_BACKOFF_MS
                prefetchBackoffUntilMs.accumulateAndGet(nowMs + prefetchDelay, ::maxOf)
                if (retryAfterMs > 0L) {
                    urgentBackoffUntilMs.accumulateAndGet(nowMs + retryAfterMs, ::maxOf)
                } else if (isUrgent && errors >= 2) {
                    urgentBackoffUntilMs.accumulateAndGet(nowMs + URGENT_ERROR_BACKOFF_MS, ::maxOf)
                }
            }
            else -> {
                if (errors >= 2) {
                    prefetchBackoffUntilMs.accumulateAndGet(nowMs + PREFETCH_ERROR_BACKOFF_MS, ::maxOf)
                }
                if (isUrgent && errors >= 3) {
                    urgentBackoffUntilMs.accumulateAndGet(nowMs + URGENT_ERROR_BACKOFF_MS, ::maxOf)
                }
            }
        }
    }

    /**
     * Synchronous fallback callback for callers that wait directly inside JNI.
     */
    override fun translateForInject(sourceUtf8: String, cacheOnly: Boolean): String? {
        val started = beginTranslateForInject(sourceUtf8, cacheOnly) ?: return null
        if (started.isNotEmpty()) return started
        val cfg = config
        val source = AiTranslateTextPipeline.normalizeCapturedText(sourceUtf8)
        val key = cacheKeyFor(source, cfg)
        val deadlineMs = System.currentTimeMillis() + (cfg.timeoutSeconds * 1000L).coerceIn(5_000L, 65_000L)
        while (!isDestroyed && isResumed && !isPausedByUser) {
            val slot = synchronized(inFlightLock) { inFlightSlots[key] }
            if (slot != null) {
                val remaining = (deadlineMs - System.currentTimeMillis()).coerceAtLeast(1L)
                slot.await(remaining)
            }
            val polled = pollTranslateForInject(sourceUtf8) ?: return null
            if (polled.isNotEmpty()) return polled
            if (System.currentTimeMillis() >= deadlineMs) return null
        }
        return null
    }

    /**
     * Validates a cached or freshly prefetched translation against recently displayed foreground
     * dialogue on first foreground delivery (both [beginTranslateForInject] and [pollTranslateForInject]).
     *
     * Returns:
     * - non-empty String: verified translation ready to display immediately
     * - `""` (empty String): suspect echo detected and stateless verification is running (keep polling)
     */
    private fun verifyOrDeliverForegroundHit(
        rawSourceUtf8: String,
        source: String,
        key: String,
        translated: String,
        cfg: AiTranslateConfig.EffectiveConfig,
        cacheOnly: Boolean
    ): String {
        val alreadyVerified = synchronized(inFlightLock) { statelessVerifiedKeys.contains(key) }
        if (alreadyVerified) {
            recordContext(source, translated)
            return translated
        }
        val ctxSnap = synchronized(contextLock) { recentContext.toList() }
        if (!OpenAiTranslateClient.isContextEchoDuplicate(source, translated, ctxSnap)) {
            recordContext(source, translated)
            return translated
        }
        // Suspect echo from cache or cross-batch prefetch: trigger a single stateless verification
        // when live & online, and never destructively overwrite cache hits based on overlap alone.
        val nowMs = System.currentTimeMillis()
        if (cacheOnly || !cfg.isReadyToTranslate() || nowMs < urgentBackoffUntilMs.get()) {
            recordContext(source, translated)
            return translated
        }
        val slotToRun: PendingSlot
        synchronized(inFlightLock) {
            if (statelessVerifiedKeys.contains(key)) {
                val latest = cacheGetByKey(key, source, cfg) ?: translated
                recordContext(source, latest)
                return latest
            }
            val existing = inFlightSlots[key]
            if (existing != null && !existing.completed) {
                // Either stateless verification is already running or the finishing prefetch
                // worker is about to release this key; keep native polling.
                return ""
            }
            if (isKeyRecentlyFailedLocked(recentUrgentFailedKeys, key, nowMs)) {
                recordContext(source, translated)
                return translated
            }
            val created = PendingSlot()
            created.started.set(true)
            created.urgentRequested.set(true)
            inFlightSlots[key] = created
            slotToRun = created
        }
        // Keep the existing cached translation intact while stateless verification runs;
        // only replace it on a non-blank verified response so failed checks never discard usable cache.
        return if (dispatchUrgentSingleLine(
                source = source,
                key = key,
                ownedSlot = slotToRun,
                cfg = cfg,
                useContext = false,
                rawSource = rawSourceUtf8
            )
        ) {
            ""
        } else {
            recordContext(source, translated)
            translated
        }
    }

    private fun dispatchUrgentSingleLine(
        source: String,
        key: String,
        ownedSlot: PendingSlot,
        cfg: AiTranslateConfig.EffectiveConfig,
        useContext: Boolean = true,
        rawSource: String = source
    ): Boolean {
        val contextSnapshot = if (useContext) {
            synchronized(contextLock) { recentContext.toList() }
        } else {
            emptyList()
        }
        return try {
            urgentExecutor.execute {
                val cancelHandle = OpenAiTranslateClient.CancelHandle()
                activeInjectHandles.add(cancelHandle)
                var translatedOut: String? = null
                try {
                    if (!isDestroyed && isResumed && !isPausedByUser) {
                        val res = OpenAiTranslateClient.translate(
                            config = cfg,
                            sourceText = source,
                            recentHistory = contextSnapshot,
                            cancelHandle = cancelHandle,
                            compact = true
                        )
                        if (!isDestroyed && !cancelHandle.cancelled && res.translatedText.isNotBlank()) {
                            translatedOut = res.translatedText
                            cachePutByKey(
                                key = key,
                                translated = res.translatedText,
                                normalizedSource = source,
                                rawSource = rawSource
                            )
                            if (!useContext || res.verifiedStateless) {
                                synchronized(inFlightLock) {
                                    if (statelessVerifiedKeys.size >= 512) {
                                        val first = statelessVerifiedKeys.iterator()
                                        if (first.hasNext()) {
                                            first.next()
                                            first.remove()
                                        }
                                    }
                                    statelessVerifiedKeys.add(key)
                                }
                            }
                            scheduleCacheFlush()
                            recordApiSuccess()
                        }
                    }
                } catch (e: Throwable) {
                    if (!cancelHandle.cancelled && !isDestroyed) {
                        recordApiFailure(e, isUrgent = true)
                    }
                } finally {
                    activeInjectHandles.remove(cancelHandle)
                    val failedNow = translatedOut == null && !cancelHandle.cancelled && !isDestroyed
                    val nowMs = System.currentTimeMillis()
                    synchronized(inFlightLock) {
                        if (failedNow) {
                            if (recentUrgentFailedKeys.size > 128) {
                                val it = recentUrgentFailedKeys.entries.iterator()
                                while (it.hasNext()) {
                                    if (it.next().value <= nowMs) it.remove()
                                }
                            }
                            recentUrgentFailedKeys[key] = nowMs + URGENT_FAILED_KEY_TTL_MS
                        }
                        if (inFlightSlots[key] === ownedSlot) {
                            inFlightSlots.remove(key)
                        }
                    }
                    ownedSlot.complete(translatedOut)
                }
            }
            true
        } catch (_: Throwable) {
            synchronized(inFlightLock) {
                if (inFlightSlots[key] === ownedSlot) {
                    inFlightSlots.remove(key)
                }
            }
            ownedSlot.complete(null)
            false
        }
    }

    /**
     * Non-blocking start for in-place injection so `SDLThread` can keep pumping SDL events
     * instead of freezing during a network round-trip.
     *
     * If the requested line is already queued in a not-yet-started background prefetch chunk,
     * it is immediately promoted onto [urgentExecutor] so the player never waits behind
     * speculative lookahead traffic.
     */
    override fun beginTranslateForInject(sourceUtf8: String, cacheOnly: Boolean): String? {
        if (isDestroyed || !isResumed || isPausedByUser) return null
        val cfg = config
        if (!cfg.enabled || !cfg.isInjectMode) return null

        val fastHit = fastHitCache[sourceUtf8]
        val source: String
        val key: String
        val cached: String?
        if (fastHit != null) {
            source = fastHit.normalizedSource
            key = fastHit.key
            cached = fastHit.translated
        } else {
            source = AiTranslateTextPipeline.normalizeCapturedText(sourceUtf8)
            if (!AiTranslateTextPipeline.isMeaningfulText(source)) return null
            key = cacheKeyFor(source, cfg)
            cached = cacheGetByKey(key, source, cfg)
            if (!cached.isNullOrEmpty()) {
                putFastHit(sourceUtf8, source, key, cached)
            }
        }
        if (!cached.isNullOrEmpty()) {
            return verifyOrDeliverForegroundHit(sourceUtf8, source, key, cached, cfg, cacheOnly)
        }

        if (cacheOnly) return null
        if (!cfg.isReadyToTranslate()) return null

        val nowMs = System.currentTimeMillis()
        if (nowMs < urgentBackoffUntilMs.get()) return null

        var completedResult: String? = null
        val slotToRun: PendingSlot?
        synchronized(inFlightLock) {
            val existing = inFlightSlots[key]
            if (existing != null && !existing.completed) {
                existing.urgentRequested.set(true)
                if (!existing.started.compareAndSet(false, true)) {
                    // Already actively running on the network; native poll will pick up result.
                    // If the background batch later misses this key, runChunk will hand it off
                    // directly to dispatchUrgentSingleLine because urgentRequested is set.
                    return ""
                }
                // Promoted from a queued prefetch chunk straight to urgent foreground execution!
                slotToRun = existing
            } else if (existing != null && !existing.result.isNullOrEmpty()) {
                completedResult = existing.result
                slotToRun = null
            } else {
                if (isKeyRecentlyFailedLocked(recentUrgentFailedKeys, key, nowMs)) return null
                val created = PendingSlot()
                created.started.set(true)
                created.urgentRequested.set(true)
                inFlightSlots[key] = created
                slotToRun = created
            }
        }
        val readyFromSlot = completedResult
        if (!readyFromSlot.isNullOrEmpty()) {
            return verifyOrDeliverForegroundHit(sourceUtf8, source, key, readyFromSlot, cfg, cacheOnly = false)
        }

        return if (slotToRun != null && dispatchUrgentSingleLine(source, key, slotToRun, cfg, useContext = true)) "" else null
    }

    /**
     * Non-blocking poll paired with [beginTranslateForInject].
     */
    override fun pollTranslateForInject(sourceUtf8: String): String? {
        if (isDestroyed || !isResumed || isPausedByUser) return null
        val cfg = config
        if (!cfg.enabled || !cfg.isInjectMode) return null
        val fastHit = fastHitCache[sourceUtf8]
        if (fastHit != null) {
            return verifyOrDeliverForegroundHit(
                rawSourceUtf8 = sourceUtf8,
                source = fastHit.normalizedSource,
                key = fastHit.key,
                translated = fastHit.translated,
                cfg = cfg,
                cacheOnly = false
            )
        }
        val source = AiTranslateTextPipeline.normalizeCapturedText(sourceUtf8)
        if (source.isEmpty()) return null

        val key = cacheKeyFor(source, cfg)
        val cached = cacheGetByKey(key, source, cfg)
        if (!cached.isNullOrEmpty()) {
            putFastHit(sourceUtf8, source, key, cached)
            return verifyOrDeliverForegroundHit(
                rawSourceUtf8 = sourceUtf8,
                source = source,
                key = key,
                translated = cached,
                cfg = cfg,
                cacheOnly = false
            )
        }
        val stillRunning = synchronized(inFlightLock) { inFlightSlots.containsKey(key) }
        return if (stillRunning) "" else null
    }

    override fun prefetchBatchForInject(sourcesUtf8: List<String>, blocking: Boolean) {
        if (isDestroyed || !isResumed || isPausedByUser || sourcesUtf8.isEmpty()) return
        val cfg = config
        if (!cfg.enabled || !cfg.isInjectMode || !cfg.isReadyToTranslate()) return
        if (!blocking && cfg.prefetchCount <= 0) return

        if (!blocking) {
            if (System.currentTimeMillis() < prefetchBackoffUntilMs.get()) return
            // Hand off scanning, SHA-256 key generation, cache checks, and planning off SDLThread
            // immediately with coalescing so rapid clicks never block the engine render loop.
            queuedPrefetchWindow.set(sourcesUtf8)
            if (prefetchPlannerScheduled.compareAndSet(false, true)) {
                try {
                    prefetchPlannerExecutor.execute { drainQueuedPrefetchWindows() }
                } catch (_: Throwable) {
                    prefetchPlannerScheduled.set(false)
                }
            }
            return
        }
        runPrefetchBatchInternal(sourcesUtf8, blocking = true)
    }

    private fun drainQueuedPrefetchWindows() {
        while (!isDestroyed) {
            val batch = queuedPrefetchWindow.getAndSet(null)
            if (batch != null) {
                runPrefetchBatchInternal(batch, blocking = false)
            }
            prefetchPlannerScheduled.set(false)
            if (queuedPrefetchWindow.get() == null || !prefetchPlannerScheduled.compareAndSet(false, true)) {
                return
            }
        }
        prefetchPlannerScheduled.set(false)
    }

    private fun runPrefetchBatchInternal(sourcesUtf8: List<String>, blocking: Boolean) {
        if (isDestroyed || !isResumed || isPausedByUser) return
        val cfg = config
        if (!cfg.enabled || !cfg.isInjectMode || !cfg.isReadyToTranslate()) return
        if (!blocking && cfg.prefetchCount <= 0) return

        val nowMs = System.currentTimeMillis()
        if (blocking) {
            if (nowMs < urgentBackoffUntilMs.get()) return
        } else {
            if (nowMs < prefetchBackoffUntilMs.get()) return
        }

        val maxItems = if (blocking) MAX_MENU_BATCH_ITEMS else cfg.prefetchCount.coerceIn(1, AiTranslateConfig.MAX_PREFETCH_COUNT)
        val pendingItems = ArrayList<Triple<String, String, PendingSlot>>()
        val readyFlags = ArrayList<Boolean>(maxItems)
        val seenKeys = HashSet<String>()
        var scannedMeaningful = 0
        var plan: PrefetchWindowPlanner.Plan? = null

        synchronized(inFlightLock) {
            if (!blocking && (activePrefetchChunks.get() >= MAX_CONCURRENT_PREFETCH_CHUNKS ||
                    inFlightSlots.size >= MAX_IN_FLIGHT_PREFETCH_KEYS)
            ) {
                // Coalesce the newest lookahead window instead of dropping it so the next
                // worker to finish immediately pre-translates the player's current position.
                latestPendingPrefetch = sourcesUtf8.toList()
                return
            }
            for (raw in sourcesUtf8) {
                if (scannedMeaningful >= maxItems) break
                val source = AiTranslateTextPipeline.normalizeCapturedText(raw)
                if (!AiTranslateTextPipeline.isMeaningfulText(source)) continue
                val key = cacheKeyFor(source, cfg)
                if (!seenKeys.add(key)) continue
                scannedMeaningful++

                if (!cacheGetByKey(key, source, cfg).isNullOrEmpty()) {
                    readyFlags.add(true)
                    continue
                }
                val existing = inFlightSlots[key]
                if (existing != null) {
                    if (blocking && !existing.completed && existing.started.compareAndSet(false, true)) {
                        // Promote queued lookahead menu item into the immediate urgent menu batch.
                        pendingItems.add(Triple(source, key, existing))
                    }
                    readyFlags.add(true)
                    continue
                }
                val failMap = if (blocking) recentUrgentFailedKeys else recentPrefetchFailedKeys
                if (isKeyRecentlyFailedLocked(failMap, key, nowMs)) {
                    readyFlags.add(true)
                    continue
                }
                val slot = PendingSlot()
                if (blocking) {
                    slot.started.set(true)
                }
                pendingItems.add(Triple(source, key, slot))
                readyFlags.add(false)
            }

            if (pendingItems.isEmpty()) return

            if (!blocking) {
                val availableSlots = (MAX_CONCURRENT_PREFETCH_CHUNKS - activePrefetchChunks.get()).coerceAtLeast(0)
                val computed = PrefetchWindowPlanner.plan(maxItems, readyFlags, availableSlots)
                if (computed.chunkSizes.isEmpty()) {
                    return
                }
                plan = computed
                val plannedCount = minOf(computed.totalPlanned, pendingItems.size)
                for (i in 0 until plannedCount) {
                    val (_, key, slot) = pendingItems[i]
                    if (!inFlightSlots.containsKey(key)) {
                        inFlightSlots[key] = slot
                    }
                }
                if (computed.hasOverflow || plannedCount < pendingItems.size) {
                    latestPendingPrefetch = sourcesUtf8.toList()
                }
                activePrefetchChunks.addAndGet(computed.chunkSizes.size)
            } else {
                for ((_, key, slot) in pendingItems) {
                    if (!inFlightSlots.containsKey(key)) {
                        inFlightSlots[key] = slot
                    }
                }
            }
        }

        fun runChunk(chunk: List<Triple<String, String, PendingSlot>>, urgent: Boolean) {
            // Claim only items not already promoted to urgentExecutor or resolved by cache.
            val claimed = if (urgent) {
                chunk
            } else {
                val toRun = ArrayList<Triple<String, String, PendingSlot>>(chunk.size)
                for (item in chunk) {
                    val (src, key, slot) = item
                    if (slot.completed) continue
                    val cachedNow = cacheGetByKey(key, src, cfg)
                    if (!cachedNow.isNullOrEmpty()) {
                        if (slot.started.compareAndSet(false, true)) {
                            synchronized(inFlightLock) {
                                if (inFlightSlots[key] === slot) {
                                    inFlightSlots.remove(key)
                                }
                            }
                            slot.complete(cachedNow)
                        }
                        continue
                    }
                    if (slot.started.compareAndSet(false, true)) {
                        toRun.add(item)
                    }
                }
                toRun
            }
            if (claimed.isEmpty()) return

            val cancelHandle = OpenAiTranslateClient.CancelHandle()
            activeInjectHandles.add(cancelHandle)
            val resolvedMap = HashMap<String, String>()
            var requestSucceeded = false
            try {
                if (!isDestroyed && isResumed && !isPausedByUser) {
                    val texts = claimed.map { it.first }
                    val translated = OpenAiTranslateClient.translateBatch(cfg, texts, cancelHandle)
                    requestSucceeded = true
                    if (!isDestroyed && !cancelHandle.cancelled && translated.isNotEmpty()) {
                        var storedAny = false
                        for ((idx, tr) in translated) {
                            val item = claimed.getOrNull(idx) ?: continue
                            if (tr.isNotBlank()) {
                                cachePutByKey(item.second, tr, normalizedSource = item.first)
                                resolvedMap[item.second] = tr
                                storedAny = true
                            }
                        }
                        if (storedAny) {
                            scheduleCacheFlush()
                            recordApiSuccess()
                        }
                    }
                }
            } catch (e: Throwable) {
                if (!cancelHandle.cancelled && !isDestroyed) {
                    recordApiFailure(e, isUrgent = urgent)
                }
            } finally {
                activeInjectHandles.remove(cancelHandle)
                val handoffToUrgent = ArrayList<Triple<String, String, PendingSlot>>()
                synchronized(inFlightLock) {
                    for (item in claimed) {
                        val (_, key, slot) = item
                        val res = resolvedMap[key]
                        if (!urgent && res == null && slot.urgentRequested.get() &&
                            !cancelHandle.cancelled && !isDestroyed && isResumed && !isPausedByUser
                        ) {
                            handoffToUrgent.add(item)
                        } else if (inFlightSlots[key] === slot) {
                            inFlightSlots.remove(key)
                        }
                    }
                }
                for ((src, key, slot) in claimed) {
                    val res = resolvedMap[key]
                    if (handoffToUrgent.any { it.third === slot }) {
                        if (!dispatchUrgentSingleLine(src, key, slot, cfg)) {
                            markKeyRecentlyFailed(recentUrgentFailedKeys, key, URGENT_FAILED_KEY_TTL_MS)
                        }
                        continue
                    }
                    if (res == null && !cancelHandle.cancelled && !isDestroyed) {
                        // Never let background prefetch misses poison foreground urgent translations;
                        // only urgent menu misses record urgent backoff, while prefetch misses only
                        // pause immediate prefetch retries.
                        if (urgent) {
                            markKeyRecentlyFailed(
                                recentUrgentFailedKeys,
                                key,
                                if (requestSucceeded) 5_000L else URGENT_FAILED_KEY_TTL_MS
                            )
                        } else {
                            markKeyRecentlyFailed(recentPrefetchFailedKeys, key, PREFETCH_FAILED_KEY_TTL_MS)
                        }
                    }
                    slot.complete(res)
                }
            }
        }

        if (blocking) {
            // Priority menu batch on urgentExecutor (never blocked behind lookahead prefetch).
            try {
                urgentExecutor.execute { runChunk(pendingItems, urgent = true) }
            } catch (_: Throwable) {
                synchronized(inFlightLock) {
                    for ((_, key, slot) in pendingItems) {
                        if (inFlightSlots[key] === slot) {
                            inFlightSlots.remove(key)
                        }
                    }
                }
                for ((_, _, slot) in pendingItems) {
                    slot.complete(null)
                }
            }
            return
        }

        val activePlan = plan ?: return
        val chunks = ArrayList<List<Triple<String, String, PendingSlot>>>(activePlan.chunkSizes.size)
        var offset = 0
        for (size in activePlan.chunkSizes) {
            if (offset >= pendingItems.size) break
            val end = minOf(offset + size, pendingItems.size)
            chunks.add(pendingItems.subList(offset, end).toList())
            offset = end
        }
        val unusedReserved = activePlan.chunkSizes.size - chunks.size
        if (unusedReserved > 0) {
            activePrefetchChunks.addAndGet(-unusedReserved)
        }

        for (chunk in chunks) {
            try {
                prefetchExecutor.execute {
                    try {
                        runChunk(chunk, urgent = false)
                    } finally {
                        activePrefetchChunks.decrementAndGet()
                        val nextWindow = synchronized(inFlightLock) {
                            latestPendingPrefetch.also { latestPendingPrefetch = null }
                        }
                        if (nextWindow != null && !isDestroyed && isResumed && !isPausedByUser) {
                            prefetchBatchForInject(nextWindow, blocking = false)
                        }
                    }
                }
            } catch (_: Throwable) {
                activePrefetchChunks.decrementAndGet()
                synchronized(inFlightLock) {
                    for ((_, key, slot) in chunk) {
                        if (inFlightSlots[key] === slot) {
                            inFlightSlots.remove(key)
                        }
                    }
                }
                for ((_, _, slot) in chunk) {
                    slot.complete(null)
                }
            }
        }
    }

    private fun startPolling() {
        handler.removeCallbacks(pollRunnable)
        handler.postDelayed(pollRunnable, POLL_INTERVAL_MS)
    }

    private fun stopPolling() {
        handler.removeCallbacks(pollRunnable)
        handler.removeCallbacks(flushLinesRunnable)
        pendingLines.clear()
    }

    private fun cancelOverlayInFlight() {
        activeCancelHandle?.cancel()
        activeCancelHandle = null
        activeJob?.cancel()
        activeJob = null
    }

    private fun cancelInjectInFlight() {
        queuedPrefetchWindow.set(null)
        val handles: List<OpenAiTranslateClient.CancelHandle>
        synchronized(activeInjectHandles) {
            handles = activeInjectHandles.toList()
            activeInjectHandles.clear()
        }
        for (h in handles) {
            h.cancel()
        }
        val stale: List<PendingSlot>
        synchronized(inFlightLock) {
            latestPendingPrefetch = null
            stale = inFlightSlots.values.toList()
            inFlightSlots.clear()
        }
        for (slot in stale) {
            slot.complete(null)
        }
    }

    private fun cancelInFlight() {
        cancelOverlayInFlight()
        cancelInjectInFlight()
    }

    private fun pollOnce() {
        val batch = AiTranslateBridge.pollCapturedText(lastCapturedSeq) ?: return
        if (batch.latestSeq > lastCapturedSeq) {
            lastCapturedSeq = batch.latestSeq
        }
        if (batch.chunks.isEmpty()) return

        for (chunk in batch.chunks) {
            if (chunk.kind == AiTranslateBridge.KIND_FLUSH) {
                if (pendingLines.isNotEmpty()) {
                    handler.removeCallbacks(flushLinesRunnable)
                    flushPendingLines()
                }
                handleUtterance(chunk.text, forceRefresh = false)
            } else {
                val clean = AiTranslateTextPipeline.normalizeCapturedText(chunk.text)
                if (clean.isNotEmpty() && pendingLines.lastOrNull() != clean) {
                    pendingLines.add(clean)
                }
                handler.removeCallbacks(flushLinesRunnable)
                val totalChars = pendingLines.sumOf { it.length }
                if (pendingLines.size >= MAX_BATCHED_LINES || totalChars >= MAX_BATCHED_CHARS) {
                    flushPendingLines()
                } else {
                    handler.postDelayed(flushLinesRunnable, LINE_DEBOUNCE_MS)
                }
            }
        }
    }

    private fun flushPendingLines() {
        if (pendingLines.isEmpty()) return
        val combined = pendingLines.joinToString("\n")
        pendingLines.clear()
        handleUtterance(combined, forceRefresh = false)
    }

    private fun handleUtterance(rawText: String, forceRefresh: Boolean) {
        val source = AiTranslateTextPipeline.normalizeCapturedText(rawText)
        if (!AiTranslateTextPipeline.isMeaningfulText(source)) return
        if (!forceRefresh && source == lastTranslatedSource) return

        currentSourceText = source
        lastTranslatedSource = source
        renderOriginalText(source)

        val cfg = config
        if (!cfg.isReadyToTranslate()) {
            setStatus(0xFFE86A5A.toInt(), activity.getString(R.string.ai_translate_status_unconfigured))
            translatedTextView?.text = activity.getString(R.string.ai_translate_overlay_need_setup)
            return
        }

        if (!forceRefresh) {
            val cached = cacheGet(source, cfg)
            if (!cached.isNullOrEmpty()) {
                cancelOverlayInFlight()
                setStatus(0xFF4CD964.toInt(), activity.getString(R.string.ai_translate_status_cached))
                translatedTextView?.text = cached
                recordContext(source, cached)
                return
            }
        }

        cancelOverlayInFlight()
        val cancelHandle = OpenAiTranslateClient.CancelHandle()
        activeCancelHandle = cancelHandle
        setStatus(0xFFFFB74D.toInt(), activity.getString(R.string.ai_translate_status_translating))
        val contextSnapshot = synchronized(contextLock) { recentContext.toList() }

        activeJob = scope.launch {
            val outcome = withContext(Dispatchers.IO) {
                try {
                    Result.success(
                        OpenAiTranslateClient.translate(
                            config = cfg,
                            sourceText = source,
                            recentHistory = contextSnapshot,
                            cancelHandle = cancelHandle
                        )
                    )
                } catch (e: Throwable) {
                    Result.failure(e)
                }
            }
            if (isDestroyed || cancelHandle.cancelled || currentSourceText != source) return@launch
            activeCancelHandle = null
            activeJob = null
            outcome.onSuccess { res ->
                cachePut(source, cfg, res.translatedText)
                scheduleCacheFlush()
                setStatus(0xFF4CD964.toInt(), activity.getString(R.string.ai_translate_status_done_ms, res.latencyMs))
                translatedTextView?.text = res.translatedText
                recordContext(source, res.translatedText)
            }.onFailure { err ->
                setStatus(0xFFE86A5A.toInt(), activity.getString(R.string.ai_translate_status_error))
                translatedTextView?.text = err.message ?: activity.getString(R.string.ai_translate_status_error)
            }
        }
    }

    private fun recordContext(source: String, translated: String) {
        synchronized(contextLock) {
            if (recentContext.peekLast()?.first != source) {
                recentContext.addLast(source to translated)
                while (recentContext.size > AiTranslateConfig.MAX_CONTEXT_TURNS) {
                    recentContext.removeFirst()
                }
            }
        }
    }

    private fun scheduleCacheFlush() {
        if (isDestroyed || cacheFlushScheduled) return
        cacheFlushScheduled = true
        handler.postDelayed(flushCacheRunnable, CACHE_FLUSH_DEBOUNCE_MS)
    }

    private fun flushCacheNowAsync() {
        handler.removeCallbacks(flushCacheRunnable)
        cacheFlushScheduled = false
        flushCacheAsync()
    }

    private fun flushCacheAsync() {
        val c = cache ?: return
        scope.launch(Dispatchers.IO) {
            c.flushToDisk()
        }
    }

    private fun renderOriginalText(source: String?) {
        val tv = originalTextView ?: return
        if (config.overlayTransparent || !config.showOriginalText || source.isNullOrBlank()) {
            tv.visibility = View.GONE
            return
        }
        tv.text = source
        tv.visibility = View.VISIBLE
    }

    private fun setStatus(dotColor: Int, label: String) {
        statusDot?.background = GradientDrawable().apply {
            shape = GradientDrawable.OVAL
            setColor(dotColor)
        }
        statusLabel?.text = label
    }

    private fun applyVisualStyle() {
        val card = subtitleCard ?: return
        val transparent = config.overlayTransparent
        if (transparent) {
            // Pure transparent mode: hide header bar & original text, show only translated text.
            // Players can restore the full bar from the floating quick menu.
            headerRow?.visibility = View.GONE
            card.background = null
            card.elevation = 0f
            card.setPadding(dp(8), dp(4), dp(8), dp(4))
        } else {
            headerRow?.visibility = View.VISIBLE
            val alphaByte = ((config.overlayAlphaPercent / 100f) * 255f).roundToInt().coerceIn(80, 255)
            val bgColor = (alphaByte shl 24) or 0x10141B
            card.background = GradientDrawable().apply {
                cornerRadius = dp(14).toFloat()
                setColor(bgColor)
                setStroke(dp(1), 0x44FFFFFF)
            }
            card.elevation = dp(6).toFloat()
            card.setPadding(dp(12), dp(8), dp(12), dp(10))
        }

        val sp = config.overlayFontSizeSp.toFloat()
        translatedTextView?.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp)
        originalTextView?.setTextSize(TypedValue.COMPLEX_UNIT_SP, (sp - 3f).coerceAtLeast(10f))

        val shadowRadius = if (transparent) dp(3).toFloat().coerceAtLeast(4f) else 0f
        val shadowDy = if (transparent) dp(1).toFloat().coerceAtLeast(1f) else 0f
        val shadowColor = if (transparent) 0xF5000000.toInt() else Color.TRANSPARENT
        translatedTextView?.setShadowLayer(shadowRadius, 0f, shadowDy, shadowColor)

        renderOriginalText(currentSourceText)
        updateControlButtonStyles()
    }

    private fun updateControlButtonStyles() {
        listOfNotNull(btnToggleOriginal, btnToggleTransparent, btnToggleLock, btnRetry, btnPause).forEach { btn ->
            btn.background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(0x28FFFFFF)
            }
        }
        btnToggleOriginal?.alpha = if (config.showOriginalText) 1.0f else 0.45f
        btnToggleTransparent?.alpha = if (config.overlayTransparent) 1.0f else 0.55f
        btnToggleLock?.alpha = if (config.overlayLocked) 1.0f else 0.55f
        btnToggleLock?.setImageResource(
            if (config.overlayLocked) R.drawable.ic_ai_lock else R.drawable.ic_ai_unlock
        )
        btnToggleLock?.contentDescription = activity.getString(
            if (config.overlayLocked) R.string.ai_translate_btn_unlock_short
            else R.string.ai_translate_btn_lock_short
        )
        btnRetry?.alpha = 0.92f
        btnPause?.alpha = if (isPausedByUser) 1.0f else 0.92f
        btnPause?.setImageResource(
            if (isPausedByUser) R.drawable.ic_ai_play else R.drawable.ic_ai_pause
        )
    }

    private fun buildSubtitleCard(): LinearLayout {
        val card = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(12), dp(8), dp(12), dp(10))
            elevation = dp(6).toFloat()
        }

        val header = LinearLayout(activity).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        headerRow = header

        val dot = View(activity).apply {
            layoutParams = LinearLayout.LayoutParams(dp(7), dp(7)).apply {
                marginEnd = dp(6)
            }
        }
        statusDot = dot

        val statusTv = TextView(activity).apply {
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            setTextColor(0xEECFD8E3.toInt())
            typeface = Typeface.DEFAULT_BOLD
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
        }
        statusLabel = statusTv

        val origBtn = makeIconActionButton(
            R.drawable.ic_ai_orig,
            activity.getString(R.string.ai_translate_show_original)
        ) {
            val nextShow = !config.showOriginalText
            val updated = AiTranslateConfig.updateShowOriginalText(activity, nextShow)
            config = updated.effectiveForGame(activity, config.gameKey)
            applyVisualStyle()
        }
        btnToggleOriginal = origBtn

        val transparentBtn = makeIconActionButton(
            R.drawable.ic_ai_transparent,
            activity.getString(R.string.ai_translate_btn_transparent_short)
        ) {
            val nextTransparent = !config.overlayTransparent
            val updated = AiTranslateConfig.updateOverlayTransparent(activity, nextTransparent)
            config = updated.effectiveForGame(activity, config.gameKey)
            applyVisualStyle()
            if (nextTransparent) {
                Toast.makeText(
                    activity,
                    R.string.ai_translate_transparent_enabled_toast,
                    Toast.LENGTH_SHORT
                ).show()
            }
        }
        btnToggleTransparent = transparentBtn

        val lockBtn = makeIconActionButton(
            R.drawable.ic_ai_unlock,
            activity.getString(R.string.ai_translate_btn_lock_short)
        ) {
            val nextLocked = !config.overlayLocked
            val updated = AiTranslateConfig.updateOverlayLocked(activity, nextLocked)
            config = updated.effectiveForGame(activity, config.gameKey)
            updateControlButtonStyles()
            Toast.makeText(
                activity,
                if (nextLocked) R.string.ai_translate_locked_toast
                else R.string.ai_translate_unlocked_toast,
                Toast.LENGTH_SHORT
            ).show()
        }
        btnToggleLock = lockBtn

        val retryBtn = makeIconActionButton(
            R.drawable.ic_ai_retry,
            activity.getString(R.string.ai_translate_btn_retry_short)
        ) {
            val src = currentSourceText
            if (!src.isNullOrBlank()) {
                handleUtterance(src, forceRefresh = true)
            }
        }
        btnRetry = retryBtn

        val pauseBtn = makeIconActionButton(
            R.drawable.ic_ai_pause,
            activity.getString(R.string.ai_translate_btn_pause_short)
        ) {
            togglePause()
        }
        btnPause = pauseBtn

        header.addView(dot)
        header.addView(statusTv)
        header.addView(origBtn)
        header.addView(transparentBtn)
        header.addView(lockBtn)
        header.addView(retryBtn)
        header.addView(pauseBtn)

        val origTv = TextView(activity).apply {
            setTextColor(0xFFD5DFEC.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            maxLines = 3
            ellipsize = TextUtils.TruncateAt.END
            setLineSpacing(0f, 1.15f)
            visibility = View.GONE
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(4)
            }
        }
        originalTextView = origTv

        val transTv = TextView(activity).apply {
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, config.overlayFontSizeSp.toFloat())
            setLineSpacing(0f, 1.22f)
            maxLines = 5
            ellipsize = TextUtils.TruncateAt.END
            layoutParams = LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = dp(4)
            }
        }
        translatedTextView = transTv

        card.addView(header)
        card.addView(origTv)
        card.addView(transTv)

        val screenW = activity.resources.displayMetrics.widthPixels
        val cardW = minOf(screenW - dp(28), dp(580)).coerceAtLeast(dp(260))
        card.layoutParams = FrameLayout.LayoutParams(
            cardW,
            ViewGroup.LayoutParams.WRAP_CONTENT,
            Gravity.TOP or Gravity.START
        )

        attachDragListener(card)
        return card
    }

    private fun togglePause() {
        isPausedByUser = !isPausedByUser
        updateControlButtonStyles()
        if (config.isInjectMode) {
            if (isPausedByUser) {
                cancelInjectInFlight()
                AiTranslateBridge.setInjectEnabled(false)
                AiTranslateBridge.setInjectTranslator(null)
            } else {
                AiTranslateBridge.setInjectTranslator(this)
                AiTranslateBridge.setInjectEnabled(true)
            }
            return
        }
        if (isPausedByUser) {
            stopPolling()
            cancelOverlayInFlight()
            AiTranslateBridge.setCaptureEnabled(false)
            setStatus(0xFF9AA4B2.toInt(), activity.getString(R.string.ai_translate_status_paused))
        } else {
            AiTranslateBridge.setCaptureEnabled(true)
            setStatus(0xFF4CD964.toInt(), activity.getString(R.string.ai_translate_status_ready))
            startPolling()
        }
    }

    private fun makeIconActionButton(iconRes: Int, desc: String, onClick: () -> Unit): ImageView {
        return ImageView(activity).apply {
            setImageResource(iconRes)
            scaleType = ImageView.ScaleType.FIT_CENTER
            contentDescription = desc
            setPadding(dp(6), dp(5), dp(6), dp(5))
            background = GradientDrawable().apply {
                cornerRadius = dp(8).toFloat()
                setColor(0x28FFFFFF)
            }
            layoutParams = LinearLayout.LayoutParams(dp(28), dp(24)).apply {
                marginStart = dp(6)
            }
            setOnClickListener { onClick() }
        }
    }

    private fun attachDragListener(target: View) {
        var downRawX = 0f
        var downRawY = 0f
        var startTx = 0f
        var startTy = 0f
        var dragging = false
        val restoreToolbarRunnable = Runnable {
            if (!isDestroyed && !dragging && config.overlayTransparent) {
                val updated = AiTranslateConfig.updateOverlayTransparent(activity, false)
                config = updated.effectiveForGame(activity, config.gameKey)
                applyVisualStyle()
            }
        }

        target.setOnTouchListener { v, event ->
            // When locked, prevent dragging and let taps pass straight through to the game.
            if (config.overlayLocked) return@setOnTouchListener false
            val parent = rootContainer ?: return@setOnTouchListener false
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downRawX = event.rawX
                    downRawY = event.rawY
                    startTx = v.translationX
                    startTy = v.translationY
                    dragging = false
                    handler.removeCallbacks(restoreToolbarRunnable)
                    if (config.overlayTransparent) {
                        handler.postDelayed(restoreToolbarRunnable, 600L)
                    }
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dx = event.rawX - downRawX
                    val dy = event.rawY - downRawY
                    if (!dragging && (abs(dx) > dp(4) || abs(dy) > dp(4))) {
                        dragging = true
                        handler.removeCallbacks(restoreToolbarRunnable)
                    }
                    if (dragging) {
                        // Allow free dragging anywhere on screen and past all 4 screen edges,
                        // keeping a 24dp sliver reachable so the box can always be pulled back.
                        val keepReachable = dp(24).toFloat()
                        val minX = -(v.width.toFloat() - keepReachable).coerceAtLeast(0f)
                        val maxX = (parent.width.toFloat() - keepReachable).coerceAtLeast(0f)
                        val minY = -(v.height.toFloat() - keepReachable).coerceAtLeast(0f)
                        val maxY = (parent.height.toFloat() - keepReachable).coerceAtLeast(0f)
                        v.translationX = (startTx + dx).coerceIn(minX, maxX)
                        v.translationY = (startTy + dy).coerceIn(minY, maxY)
                    }
                    true
                }
                MotionEvent.ACTION_UP -> {
                    handler.removeCallbacks(restoreToolbarRunnable)
                    if (dragging) {
                        val pw = parent.width.coerceAtLeast(1).toFloat()
                        val ph = parent.height.coerceAtLeast(1).toFloat()
                        val xf = (v.translationX / pw).coerceIn(
                            AiTranslateConfig.MIN_OVERLAY_POS_FRACTION,
                            AiTranslateConfig.MAX_OVERLAY_POS_FRACTION
                        )
                        val yf = (v.translationY / ph).coerceIn(
                            AiTranslateConfig.MIN_OVERLAY_POS_FRACTION,
                            AiTranslateConfig.MAX_OVERLAY_POS_FRACTION
                        )
                        AiTranslateConfig.updateOverlayPosition(activity, xf, yf)
                        config = config.copy(overlayPosXFraction = xf, overlayPosYFraction = yf)
                    }
                    true
                }
                MotionEvent.ACTION_CANCEL -> {
                    handler.removeCallbacks(restoreToolbarRunnable)
                    true
                }
                else -> false
            }
        }
    }

    private fun clampCardToParent(card: View) {
        val parent = rootContainer ?: return
        val pw = parent.width
        val ph = parent.height
        if (pw <= 0 || ph <= 0 || card.width <= 0 || card.height <= 0) return
        val keepReachable = dp(24).toFloat()
        val minX = -(card.width.toFloat() - keepReachable).coerceAtLeast(0f)
        val maxX = (pw.toFloat() - keepReachable).coerceAtLeast(0f)
        val minY = -(card.height.toFloat() - keepReachable).coerceAtLeast(0f)
        val maxY = (ph.toFloat() - keepReachable).coerceAtLeast(0f)
        card.translationX = card.translationX.coerceIn(minX, maxX)
        card.translationY = card.translationY.coerceIn(minY, maxY)
    }

    private fun positionCardFromConfig() {
        val parent = rootContainer ?: return
        val card = subtitleCard ?: return
        parent.post {
            if (isDestroyed) return@post
            val pw = parent.width
            val ph = parent.height
            if (pw <= 0 || ph <= 0) return@post
            val lp = card.layoutParams as FrameLayout.LayoutParams
            val desiredW = minOf(pw - dp(28), dp(580)).coerceAtLeast(dp(240))
            if (lp.width != desiredW || lp.leftMargin != 0 || lp.topMargin != 0) {
                lp.width = desiredW
                lp.leftMargin = 0
                lp.topMargin = 0
                card.layoutParams = lp
            }
            val cw = if (card.width > 0) card.width else desiredW
            val ch = if (card.height > 0) card.height else dp(96)
            val keepReachable = dp(24).toFloat()
            val minX = -(cw.toFloat() - keepReachable).coerceAtLeast(0f)
            val maxX = (pw.toFloat() - keepReachable).coerceAtLeast(0f)
            val minY = -(ch.toFloat() - keepReachable).coerceAtLeast(0f)
            val maxY = (ph.toFloat() - keepReachable).coerceAtLeast(0f)
            if (AiTranslateConfig.hasCustomOverlayPosition(config.overlayPosXFraction, config.overlayPosYFraction)) {
                card.translationX = (config.overlayPosXFraction * pw.toFloat()).coerceIn(minX, maxX)
                card.translationY = (config.overlayPosYFraction * ph.toFloat()).coerceIn(minY, maxY)
            } else {
                card.translationX = ((pw - cw) / 2f).coerceIn(0f, maxX)
                card.translationY = dp(12).toFloat().coerceIn(0f, maxY)
            }
        }
    }

    private fun dp(value: Int): Int =
        (value * activity.resources.displayMetrics.density).roundToInt()
}
