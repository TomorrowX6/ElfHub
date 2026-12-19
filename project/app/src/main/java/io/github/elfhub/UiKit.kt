package io.github.elfhub

import android.app.AlertDialog
import android.content.ComponentCallbacks2
import android.content.Context
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ColorFilter
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PixelFormat
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.LayerDrawable
import android.graphics.drawable.RippleDrawable
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ReplacementSpan
import android.util.LruCache
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckedTextView
import android.widget.CompoundButton
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.ProgressBar
import android.widget.SeekBar
import android.widget.Switch
import android.widget.TextView
import java.io.File
import java.io.FileOutputStream
import java.lang.ref.WeakReference
import java.util.Locale
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

interface GameAccentHost {
    fun activeGameAccentColor(): Int?
}

internal object UiKit {

    enum class Tone(val bgRes: Int, val fgRes: Int) {
        NEUTRAL(R.color.tone_neutral_bg, R.color.tone_neutral_fg),
        INFO(R.color.tone_info_bg, R.color.tone_info_fg),
        SUCCESS(R.color.tone_success_bg, R.color.tone_success_fg),
        WARNING(R.color.tone_warning_bg, R.color.tone_warning_fg),
        DANGER(R.color.tone_danger_bg, R.color.tone_danger_fg),
        PRIMARY(R.color.tone_primary_bg, R.color.tone_primary_fg),
    }

    class Chip(val label: CharSequence, val tone: Tone)

    fun dp(context: Context, value: Float): Float =
        value * context.resources.displayMetrics.density

    fun dpInt(context: Context, value: Int): Int =
        (value * context.resources.displayMetrics.density + 0.5f).toInt()

    fun isNight(context: Context): Boolean =
        (context.resources.configuration.uiMode and Configuration.UI_MODE_NIGHT_MASK) ==
            Configuration.UI_MODE_NIGHT_YES

    fun themeColor(context: Context, attrRes: Int, fallbackColorRes: Int): Int {
        val tv = TypedValue()
        return if (context.theme != null && context.theme.resolveAttribute(attrRes, tv, true)) {
            if (tv.resourceId != 0) context.getColor(tv.resourceId) else tv.data
        } else {
            context.getColor(fallbackColorRes)
        }
    }

    fun primaryColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.primary ?: themeColor(context, R.attr.uiPrimary, R.color.ui_primary)
    fun onPrimaryColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.onPrimary ?: themeColor(context, R.attr.uiOnPrimary, R.color.ui_on_primary)
    fun bgColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.bg ?: themeColor(context, R.attr.uiBg, R.color.ui_bg)
    fun surfaceColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.surface ?: themeColor(context, R.attr.uiSurface, R.color.ui_surface)
    fun surfaceVariantColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.surfaceVariant ?: themeColor(context, R.attr.uiSurfaceVariant, R.color.ui_surface_variant)
    fun surfaceDialogColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.surfaceDialog ?: themeColor(context, R.attr.uiSurfaceDialog, R.color.ui_surface_dialog)
    fun btnTonalColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.btnTonal ?: themeColor(context, R.attr.uiBtnTonal, R.color.ui_btn_tonal)
    fun primaryToneBgColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.tonePrimaryBg ?: themeColor(context, R.attr.tonePrimaryBg, R.color.tone_primary_bg)
    fun primaryToneFgColor(context: Context): Int =
        CustomPalette.activeTokens(context)?.tonePrimaryFg ?: themeColor(context, R.attr.tonePrimaryFg, R.color.tone_primary_fg)

    fun withAlpha(color: Int, alpha: Int): Int =
        (color and 0x00FFFFFF) or (alpha.coerceIn(0, 255) shl 24)

    fun blend(from: Int, to: Int, ratio: Float): Int {
        val inv = 1f - ratio
        return Color.rgb(
            (Color.red(from) * inv + Color.red(to) * ratio).toInt(),
            (Color.green(from) * inv + Color.green(to) * ratio).toInt(),
            (Color.blue(from) * inv + Color.blue(to) * ratio).toInt()
        )
    }

    fun accentOnSurface(context: Context, accent: Int): Int =
        if (isNight(context)) blend(accent, Color.WHITE, 0.38f) else accent

    fun contrastOn(color: Int): Int {
        val luma = (0.299f * Color.red(color) + 0.587f * Color.green(color) + 0.114f * Color.blue(color)) / 255f
        return if (luma > 0.62f) 0xFF10141C.toInt() else Color.WHITE
    }

    fun tintSwitch(sw: Switch, accent: Int) {
        sw.showText = false
        val ctx = sw.context
        val onColor = accentOnSurface(ctx, accent)
        val states = arrayOf(
            intArrayOf(android.R.attr.state_checked),
            intArrayOf(-android.R.attr.state_checked)
        )
        val offThumb = if (isNight(ctx)) 0xFF9CA3B4.toInt() else 0xFFECEEF3.toInt()
        val offTrack = if (isNight(ctx)) 0xFF343946.toInt() else 0xFFB8BDC9.toInt()
        sw.thumbTintList = ColorStateList(states, intArrayOf(onColor, offThumb))
        sw.trackTintList = ColorStateList(states, intArrayOf(withAlpha(onColor, 0x66), offTrack))
    }

    fun tintSeekBar(sb: SeekBar, accent: Int) {
        val ctx = sb.context
        val onColor = accentOnSurface(ctx, accent)
        sb.thumbTintList = ColorStateList.valueOf(onColor)
        sb.progressTintList = ColorStateList.valueOf(onColor)
        sb.progressBackgroundTintList = ColorStateList.valueOf(
            withAlpha(onColor, if (isNight(ctx)) 0x3A else 0x26)
        )
    }

    fun tintAlertDialog(dialog: AlertDialog, accent: Int): AlertDialog {
        HighRefreshRate.apply(dialog)
        val ctx = dialog.context
        val onColor = accentOnSurface(ctx, accent)
        val disabledColor = ctx.getColor(R.color.ui_text_disabled)
        val uncheckedColor = ctx.getColor(R.color.ui_text_secondary)
        val dangerColor = ctx.getColor(R.color.tone_danger_fg)

        val btnColors = ColorStateList(
            arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
            intArrayOf(disabledColor, onColor)
        )
        for (which in intArrayOf(
            AlertDialog.BUTTON_POSITIVE,
            AlertDialog.BUTTON_NEGATIVE,
            AlertDialog.BUTTON_NEUTRAL
        )) {
            val btn = dialog.getButton(which) ?: continue
            if (btn.currentTextColor != dangerColor) {
                btn.setTextColor(btnColors)
            }
        }

        val checkTint = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_checked), IntArray(0)),
            intArrayOf(onColor, uncheckedColor)
        )
        val editTint = ColorStateList(
            arrayOf(intArrayOf(android.R.attr.state_focused), IntArray(0)),
            intArrayOf(onColor, ctx.getColor(R.color.ui_text_tertiary))
        )

        fun tintViewTree(view: View) {
            when (view) {
                is CheckedTextView -> {
                    view.checkMarkTintList = checkTint
                    view.compoundDrawableTintList = checkTint
                }
                is Switch -> tintSwitch(view, accent)
                is CompoundButton -> view.buttonTintList = checkTint
                is SeekBar -> tintSeekBar(view, accent)
                is ProgressBar -> {
                    val tint = ColorStateList.valueOf(onColor)
                    view.progressTintList = tint
                    view.indeterminateTintList = tint
                }
                is EditText -> {
                    view.backgroundTintList = editTint
                    view.highlightColor = withAlpha(onColor, 0x4D)
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                        view.textCursorDrawable?.mutate()?.setTint(onColor)
                    }
                }
            }
            if (view is ViewGroup) {
                for (i in 0 until view.childCount) {
                    tintViewTree(view.getChildAt(i))
                }
            }
        }

        dialog.listView?.let { lv ->
            tintViewTree(lv)
            lv.setOnHierarchyChangeListener(object : ViewGroup.OnHierarchyChangeListener {
                override fun onChildViewAdded(parent: View?, child: View?) {
                    if (child != null) tintViewTree(child)
                }

                override fun onChildViewRemoved(parent: View?, child: View?) {}
            })
        }

        dialog.findViewById<ViewGroup>(android.R.id.custom)?.let(::tintViewTree)
        return dialog
    }

    fun styleFilterChip(view: TextView, selected: Boolean) {
        val ctx = view.context
        val primary = primaryColor(ctx)
        val bg = GradientDrawable().apply {
            cornerRadius = dp(ctx, 100f)
            if (selected) {
                setColor(primary)
            } else {
                setColor(surfaceColor(ctx))
                setStroke(dpInt(ctx, 1).coerceAtLeast(1), ctx.getColor(R.color.ui_outline))
            }
        }
        view.background = RippleDrawable(
            ColorStateList.valueOf(ctx.getColor(if (selected) R.color.ui_ripple_on_color else R.color.ui_ripple)),
            bg,
            null
        )
        view.setTextColor(if (selected) onPrimaryColor(ctx) else ctx.getColor(R.color.ui_text_secondary))
    }

    fun styleTonalAccentButton(button: Button, accent: Int) {
        val ctx = button.context
        val onColor = accentOnSurface(ctx, accent)
        val radius = ctx.resources.getDimension(R.dimen.ui_radius_button)
        val bgTint = blend(surfaceColor(ctx), accent, if (isNight(ctx)) 0.22f else 0.11f)
        val bgStates = android.graphics.drawable.StateListDrawable().apply {
            addState(
                intArrayOf(-android.R.attr.state_enabled),
                GradientDrawable().apply {
                    cornerRadius = radius
                    setColor(ctx.getColor(R.color.ui_btn_disabled))
                }
            )
            addState(
                IntArray(0),
                GradientDrawable().apply {
                    cornerRadius = radius
                    setColor(bgTint)
                }
            )
        }
        button.background = RippleDrawable(
            ColorStateList.valueOf(ctx.getColor(R.color.ui_ripple)), bgStates, null
        )
        button.setTextColor(
            ColorStateList(
                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                intArrayOf(ctx.getColor(R.color.ui_text_disabled), onColor)
            )
        )
    }

    fun styleWhiteDangerButton(button: Button) {
        val ctx = button.context
        val night = isNight(ctx)
        val radius = ctx.resources.getDimension(R.dimen.ui_radius_button)
        val dangerFg = ctx.getColor(R.color.tone_danger_fg)
        val surfaceBg = if (night) ctx.getColor(R.color.tone_danger_bg) else surfaceColor(ctx)
        val borderColor = withAlpha(dangerFg, if (night) 0x55 else 0x44)
        val bgStates = android.graphics.drawable.StateListDrawable().apply {
            addState(
                intArrayOf(-android.R.attr.state_enabled),
                GradientDrawable().apply {
                    cornerRadius = radius
                    setColor(ctx.getColor(R.color.ui_btn_disabled))
                }
            )
            addState(
                IntArray(0),
                GradientDrawable().apply {
                    cornerRadius = radius
                    setColor(surfaceBg)
                    setStroke(dpInt(ctx, 1).coerceAtLeast(1), borderColor)
                }
            )
        }
        button.background = RippleDrawable(
            ColorStateList.valueOf(ctx.getColor(R.color.ui_ripple)), bgStates, null
        )
        button.setTextColor(
            ColorStateList(
                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                intArrayOf(ctx.getColor(R.color.ui_text_disabled), dangerFg)
            )
        )
    }

    fun styleAccentChip(view: TextView, accent: Int, dot: Boolean = false) {
        val ctx = view.context
        val fg = accentOnSurface(ctx, accent)
        val bg = blend(surfaceColor(ctx), accent, if (isNight(ctx)) 0.30f else 0.15f)
        view.setTextColor(fg)
        view.background = GradientDrawable().apply {
            cornerRadius = dp(ctx, 100f)
            setColor(bg)
        }
        if (dot) {
            val dotDrawable = ctx.getDrawable(R.drawable.chip_dot)!!.mutate()
            dotDrawable.setTint(fg)
            view.setCompoundDrawablesRelativeWithIntrinsicBounds(dotDrawable, null, null, null)
            view.compoundDrawablePadding = dpInt(ctx, 5)
        } else {
            view.setCompoundDrawablesRelative(null, null, null, null)
        }
    }

    fun styleChip(view: TextView, tone: Tone, dot: Boolean = false) {
        val ctx = view.context
        val fg = if (tone == Tone.PRIMARY) primaryToneFgColor(ctx) else ctx.getColor(tone.fgRes)
        val bg = if (tone == Tone.PRIMARY) primaryToneBgColor(ctx) else ctx.getColor(tone.bgRes)
        view.setTextColor(fg)
        view.background = GradientDrawable().apply {
            cornerRadius = dp(ctx, 100f)
            setColor(bg)
        }
        if (dot) {
            val dotDrawable = ctx.getDrawable(R.drawable.chip_dot)!!.mutate()
            dotDrawable.setTint(fg)
            view.setCompoundDrawablesRelativeWithIntrinsicBounds(dotDrawable, null, null, null)
            view.compoundDrawablePadding = dpInt(ctx, 5)
        } else {
            view.setCompoundDrawablesRelative(null, null, null, null)
        }
    }

    fun bindChips(row: View, chips: List<Chip>) {
        val ids = intArrayOf(R.id.chip1, R.id.chip2, R.id.chip3)
        for ((index, id) in ids.withIndex()) {
            val view = row.findViewById<TextView>(id) ?: continue
            val chip = chips.getOrNull(index)
            if (chip == null) {
                view.visibility = View.GONE
            } else {
                view.visibility = View.VISIBLE
                view.text = chip.label
                styleChip(view, chip.tone)
            }
        }
    }

    fun accentCard(context: Context, accent: Int, radiusRes: Int, clickable: Boolean): Drawable {
        val radius = context.resources.getDimension(radiusRes)
        val surface = GradientDrawable().apply {
            cornerRadius = radius
            setColor(surfaceColor(context))
            setStroke(dpInt(context, 1), context.getColor(R.color.ui_outline))
        }
        val washAlpha = if (isNight(context)) 0x30 else 0x1C
        val wash = GradientDrawable(
            GradientDrawable.Orientation.LEFT_RIGHT,
            intArrayOf(withAlpha(accent, washAlpha), withAlpha(accent, 0), withAlpha(accent, 0))
        ).apply { cornerRadius = radius }
        val layers = LayerDrawable(arrayOf<Drawable>(surface, wash))
        if (!clickable) return layers
        return RippleDrawable(
            ColorStateList.valueOf(context.getColor(R.color.ui_ripple)), layers, null
        )
    }

    // --- Game Cover / Icon Rendering (Bundled cover_*.webp, PE .exe icon, or monogram fallback) ---

    private val iconBitmapCache = object : LruCache<String, Bitmap>(10 * 1024) {
        override fun sizeOf(key: String, value: Bitmap): Int =
            (value.allocationByteCount / 1024).coerceAtLeast(1)
    }

    private val memoryCallbacksRegistered = AtomicBoolean(false)

    private fun ensureMemoryCallbacksRegistered(context: Context) {
        if (!memoryCallbacksRegistered.compareAndSet(false, true)) return
        val appCtx = context.applicationContext ?: run {
            memoryCallbacksRegistered.set(false)
            return
        }
        appCtx.registerComponentCallbacks(object : ComponentCallbacks2 {
            override fun onTrimMemory(level: Int) {
                if (level >= ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN ||
                    level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_LOW ||
                    level == ComponentCallbacks2.TRIM_MEMORY_RUNNING_CRITICAL
                ) {
                    synchronized(iconBitmapCache) {
                        iconBitmapCache.evictAll()
                    }
                }
            }

            override fun onConfigurationChanged(newConfig: Configuration) = Unit

            @Deprecated("Deprecated in Java")
            override fun onLowMemory() {
                synchronized(iconBitmapCache) {
                    iconBitmapCache.evictAll()
                }
            }
        })
    }

    private fun computeMaxDimSampleSize(srcW: Int, srcH: Int, maxPx: Int): Int {
        var sample = 1
        while ((srcW / sample) > maxPx || (srcH / sample) > maxPx) {
            sample *= 2
        }
        return sample
    }

    private fun decodeFileCapped(path: String, maxPx: Int = 256): Bitmap? {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeFile(path, bounds)
        val opts = BitmapFactory.Options().apply {
            inPreferredConfig = Bitmap.Config.ARGB_8888
            if (bounds.outWidth > 0 && bounds.outHeight > 0) {
                inSampleSize = computeMaxDimSampleSize(bounds.outWidth, bounds.outHeight, maxPx)
            }
        }
        return BitmapFactory.decodeFile(path, opts)
    }

    private fun decodeBytesCapped(bytes: ByteArray, maxPx: Int = 256): Bitmap? {
        val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
        BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
        val opts = BitmapFactory.Options().apply {
            inPreferredConfig = Bitmap.Config.ARGB_8888
            if (bounds.outWidth > 0 && bounds.outHeight > 0) {
                inSampleSize = computeMaxDimSampleSize(bounds.outWidth, bounds.outHeight, maxPx)
            }
        }
        return BitmapFactory.decodeByteArray(bytes, 0, bytes.size, opts)
    }

    private val failedExeIconKeys = HashSet<String>()

    private val iconIoExecutor = Executors.newFixedThreadPool(2) { r ->
        Thread(r, "UiKitIconLoader").apply { isDaemon = true }
    }
    private val iconMainHandler = Handler(Looper.getMainLooper())

    private class PendingIconTarget(
        val frameRef: WeakReference<View>,
        val iconRef: WeakReference<ImageView>,
        val frameWidth: Int
    )

    private val inFlightIconLoads = HashMap<String, MutableList<PendingIconTarget>>()

    private fun saveCachedIconPng(cachedPng: File, bmp: Bitmap) {
        runCatching {
            val tmp = File(cachedPng.parentFile, "${cachedPng.name}.${Thread.currentThread().id}.tmp")
            FileOutputStream(tmp).use { fos -> bmp.compress(Bitmap.CompressFormat.PNG, 100, fos) }
            if (!tmp.renameTo(cachedPng)) {
                FileOutputStream(cachedPng).use { fos -> bmp.compress(Bitmap.CompressFormat.PNG, 100, fos) }
                tmp.delete()
            }
        }
    }

    private fun decodeCachedBuiltInIcon(context: Context, resId: Int, targetPx: Int): Bitmap? {
        if (resId == 0) return null
        val clampedPx = targetPx.coerceIn(64, 512)
        val cacheKey = "res:$resId:$clampedPx"
        synchronized(iconBitmapCache) {
            iconBitmapCache.get(cacheKey)?.takeIf { !it.isRecycled }
        }?.let { return it }

        return try {
            val res = context.resources
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeResource(res, resId, bounds)
            val srcW = bounds.outWidth
            val srcH = bounds.outHeight
            if (srcW <= 0 || srcH <= 0) return null
            var sampleSize = 1
            while ((srcW / (sampleSize * 2)) >= clampedPx && (srcH / (sampleSize * 2)) >= clampedPx) {
                sampleSize *= 2
            }
            val opts = BitmapFactory.Options().apply {
                inSampleSize = sampleSize
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
            val decoded = BitmapFactory.decodeResource(res, resId, opts) ?: return null
            synchronized(iconBitmapCache) {
                iconBitmapCache.put(cacheKey, decoded)
            }
            decoded
        } catch (_: Throwable) {
            null
        }
    }

    private fun extractOrLoadGameExeIcon(context: Context, entry: ElfCatalogEntry, gameRoot: File?): Bitmap? {
        if (gameRoot == null || !gameRoot.isDirectory) return null
        val cacheKey = "exe:${entry.id}:${gameRoot.absolutePath}"
        val negKey = "$cacheKey:${gameRoot.lastModified()}"
        synchronized(iconBitmapCache) {
            iconBitmapCache.get(cacheKey)?.takeIf { !it.isRecycled }?.let { return it }
            if (negKey in failedExeIconKeys) return null
        }

        val cachedPng = File(AppStorage.iconCacheDir(context), "${entry.id}_${gameRoot.name.hashCode()}.png")
        if (cachedPng.isFile && cachedPng.length() > 64L) {
            val bmp = runCatching { decodeFileCapped(cachedPng.absolutePath, 256) }.getOrNull()
            if (bmp != null) {
                synchronized(iconBitmapCache) { iconBitmapCache.put(cacheKey, bmp) }
                return bmp
            }
        }

        val exactDirectIcon = File(gameRoot, "icon.png").takeIf { it.isFile && it.length() > 64L }
        if (exactDirectIcon != null) {
            val bmp = runCatching { decodeFileCapped(exactDirectIcon.absolutePath, 256) }.getOrNull()
            if (bmp != null && bmp.width >= 16 && bmp.height >= 16) {
                saveCachedIconPng(cachedPng, bmp)
                synchronized(iconBitmapCache) { iconBitmapCache.put(cacheKey, bmp) }
                return bmp
            }
        }

        val rootFiles = gameRoot.listFiles()?.filter { it.isFile }.orEmpty()
        val directIcon = rootFiles.firstOrNull {
            (it.name.equals("icon.png", ignoreCase = true) ||
                it.name.equals("cover.webp", ignoreCase = true) ||
                it.name.equals("cover.png", ignoreCase = true)) && it.length() > 64L
        }
        if (directIcon != null) {
            val bmp = runCatching { decodeFileCapped(directIcon.absolutePath, 256) }.getOrNull()
            if (bmp != null && bmp.width >= 16 && bmp.height >= 16) {
                saveCachedIconPng(cachedPng, bmp)
                synchronized(iconBitmapCache) { iconBitmapCache.put(cacheKey, bmp) }
                return bmp
            }
        }

        data class ExeCandidate(val file: File, val preferred: Boolean, val size: Long)
        val exeCandidates = rootFiles
            .filter { it.name.endsWith(".exe", ignoreCase = true) }
            .map { f ->
                val n = f.name.lowercase(Locale.ROOT)
                val preferred = n.contains("ai6") || n.contains("ai5") || !n.contains("unins")
                ExeCandidate(f, preferred, f.length())
            }
            .sortedWith(compareByDescending<ExeCandidate> { it.preferred }.thenByDescending { it.size })

        for (cand in exeCandidates) {
            val icoBytes = runCatching { PEResourceExtractor.create(cand.file)?.extractIcon() }.getOrNull() ?: continue
            val bmp = runCatching { decodeBytesCapped(icoBytes, 256) }.getOrNull()
            if (bmp != null && bmp.width >= 16 && bmp.height >= 16) {
                saveCachedIconPng(cachedPng, bmp)
                synchronized(iconBitmapCache) { iconBitmapCache.put(cacheKey, bmp) }
                return bmp
            }
        }
        synchronized(iconBitmapCache) {
            if (failedExeIconKeys.size >= 128) failedExeIconKeys.clear()
            failedExeIconKeys.add(negKey)
        }
        return null
    }

    private fun applyExeIcon(frame: View, iconView: ImageView, bmp: Bitmap, frameWidth: Int) {
        val pad = frameWidth / 10
        if (frame.paddingLeft != pad || frame.paddingTop != pad || frame.paddingRight != pad || frame.paddingBottom != pad) {
            frame.setPadding(pad, pad, pad, pad)
        }
        iconView.scaleType = ImageView.ScaleType.FIT_CENTER
        iconView.setImageBitmap(bmp)
    }

    private fun applyFullBleedIcon(frame: View, iconView: ImageView, bmp: Bitmap) {
        if (frame.paddingLeft != 0 || frame.paddingTop != 0 || frame.paddingRight != 0 || frame.paddingBottom != 0) {
            frame.setPadding(0, 0, 0, 0)
        }
        iconView.scaleType = ImageView.ScaleType.CENTER_CROP
        iconView.setImageBitmap(bmp)
    }

    private fun renderMonogramEmblem(entry: ElfCatalogEntry, installed: Boolean, sizePx: Int): Bitmap {
        val key = "emblem:${entry.id}:$installed:$sizePx"
        synchronized(iconBitmapCache) {
            iconBitmapCache.get(key)?.takeIf { !it.isRecycled }
        }?.let { return it }

        val s = sizePx.coerceIn(96, 256)
        val bmp = Bitmap.createBitmap(s, s, Bitmap.Config.ARGB_8888)
        val c = Canvas(bmp)
        val frameColor = entry.effectiveIconFrameColor()
        val topColor = if (installed) blend(entry.accentColor, Color.WHITE, 0.14f) else blend(frameColor, entry.accentColor, 0.35f)
        val botColor = if (installed) blend(entry.accentColor, 0xFF0B0F1A.toInt(), 0.38f) else blend(frameColor, 0xFF0B0F1A.toInt(), 0.45f)

        val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            shader = LinearGradient(0f, 0f, s.toFloat(), s.toFloat(), topColor, botColor, Shader.TileMode.CLAMP)
        }
        c.drawRect(0f, 0f, s.toFloat(), s.toFloat(), bgPaint)

        val sheenPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = withAlpha(Color.WHITE, if (installed) 0x22 else 0x14)
        }
        val path = Path().apply {
            moveTo(0f, 0f)
            lineTo(s * 0.72f, 0f)
            lineTo(0f, s * 0.72f)
            close()
        }
        c.drawPath(path, sheenPaint)

        val monogram = entry.effectiveMonogram()
        val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = if (installed) Color.WHITE else withAlpha(Color.WHITE, 0xCC)
            typeface = Typeface.create("sans-serif-medium", Typeface.BOLD)
            textAlign = Paint.Align.CENTER
            textSize = s * (if (monogram.length <= 2) 0.38f else 0.28f)
        }
        val fm = textPaint.fontMetrics
        val cy = s * 0.50f - (fm.ascent + fm.descent) * 0.5f
        c.drawText(monogram, s * 0.5f, cy, textPaint)

        synchronized(iconBitmapCache) { iconBitmapCache.put(key, bmp) }
        return bmp
    }

    fun bindGameIcon(
        frame: View,
        iconView: ImageView,
        entry: ElfCatalogEntry,
        gameRoot: File?,
        installed: Boolean,
        radiusDp: Float
    ) {
        val ctx = frame.context
        ensureMemoryCallbacksRegistered(ctx)
        val frameColor = entry.effectiveIconFrameColor()
        val frameTag = "$frameColor:$radiusDp"
        if (frame.tag != frameTag) {
            frame.background = GradientDrawable().apply {
                cornerRadius = dp(ctx, radiusDp)
                setColor(frameColor)
            }
            frame.clipToOutline = true
            frame.tag = frameTag
        }

        val frameWidth = frame.layoutParams?.width?.takeIf { it > 0 } ?: dpInt(ctx, 64)
        val coverRes = entry.resolveCoverResId(ctx)
        if (coverRes != 0) {
            val clampedPx = frameWidth.coerceIn(64, 512)
            val cacheKey = "res:$coverRes:$clampedPx"
            iconView.tag = cacheKey
            val cachedBmp = synchronized(iconBitmapCache) {
                iconBitmapCache.get(cacheKey)?.takeIf { !it.isRecycled }
            }
            if (cachedBmp != null) {
                applyFullBleedIcon(frame, iconView, cachedBmp)
                return
            }

            applyFullBleedIcon(frame, iconView, renderMonogramEmblem(entry, installed, frameWidth))

            val target = PendingIconTarget(WeakReference(frame), WeakReference(iconView), frameWidth)
            val shouldStart = synchronized(inFlightIconLoads) {
                val existing = inFlightIconLoads[cacheKey]
                if (existing != null) {
                    if (existing.none { it.iconRef.get() === iconView }) {
                        existing.add(target)
                    }
                    false
                } else {
                    inFlightIconLoads[cacheKey] = mutableListOf(target)
                    true
                }
            }
            if (!shouldStart) return

            val appCtx = ctx.applicationContext
            iconIoExecutor.execute {
                val bmp = try {
                    decodeCachedBuiltInIcon(appCtx, coverRes, clampedPx)
                } catch (_: Throwable) {
                    null
                }
                val waiters = synchronized(inFlightIconLoads) {
                    inFlightIconLoads.remove(cacheKey)
                }.orEmpty()
                if (bmp != null && !bmp.isRecycled && waiters.isNotEmpty()) {
                    iconMainHandler.post {
                        if (bmp.isRecycled) return@post
                        for (waiter in waiters) {
                            val targetFrame = waiter.frameRef.get() ?: continue
                            val targetIcon = waiter.iconRef.get() ?: continue
                            if (targetIcon.tag == cacheKey) {
                                applyFullBleedIcon(targetFrame, targetIcon, bmp)
                            }
                        }
                    }
                }
            }
            return
        }

        if (!installed || gameRoot == null) {
            iconView.tag = "emblem:${entry.id}:$installed"
            applyFullBleedIcon(frame, iconView, renderMonogramEmblem(entry, installed, frameWidth))
            return
        }

        val iconKey = "exe:${entry.id}:${gameRoot.absolutePath}"
        iconView.tag = iconKey

        val memBmp = synchronized(iconBitmapCache) {
            iconBitmapCache.get(iconKey)?.takeIf { !it.isRecycled }
        }
        if (memBmp != null) {
            applyExeIcon(frame, iconView, memBmp, frameWidth)
            return
        }

        applyFullBleedIcon(frame, iconView, renderMonogramEmblem(entry, true, frameWidth))

        val target = PendingIconTarget(WeakReference(frame), WeakReference(iconView), frameWidth)
        val shouldStart = synchronized(inFlightIconLoads) {
            val existing = inFlightIconLoads[iconKey]
            if (existing != null) {
                if (existing.none { it.iconRef.get() === iconView }) {
                    existing.add(target)
                }
                false
            } else {
                inFlightIconLoads[iconKey] = mutableListOf(target)
                true
            }
        }
        if (!shouldStart) return

        val appCtx = ctx.applicationContext
        iconIoExecutor.execute {
            val bmp = try {
                extractOrLoadGameExeIcon(appCtx, entry, gameRoot)
            } catch (_: Throwable) {
                null
            }
            val waiters = synchronized(inFlightIconLoads) {
                inFlightIconLoads.remove(iconKey)
            }.orEmpty()
            if (bmp != null && !bmp.isRecycled && waiters.isNotEmpty()) {
                iconMainHandler.post {
                    if (bmp.isRecycled) return@post
                    for (waiter in waiters) {
                        val targetFrame = waiter.frameRef.get() ?: continue
                        val targetIcon = waiter.iconRef.get() ?: continue
                        if (targetIcon.tag == iconKey) {
                            applyExeIcon(targetFrame, targetIcon, bmp, waiter.frameWidth)
                        }
                    }
                }
            }
        }
    }

    fun tonalIcon(context: Context, iconRes: Int, color: Int): Drawable {
        val size = dpInt(context, 38)
        val iconSize = dpInt(context, 20)
        val plate = GradientDrawable().apply {
            cornerRadius = dp(context, 12f)
            setColor(withAlpha(color, if (isNight(context)) 0x30 else 0x1F))
            setSize(size, size)
        }
        val icon = context.getDrawable(iconRes)!!.mutate()
        icon.setTint(color)
        return LayerDrawable(arrayOf(plate, icon)).apply {
            setLayerSize(1, iconSize, iconSize)
            setLayerGravity(1, Gravity.CENTER)
        }
    }

    fun styleActionRow(button: Button, iconRes: Int, accent: Int) {
        val ctx = button.context
        val chevron = ctx.getDrawable(R.drawable.ic_chevron_right)!!.mutate()
        chevron.setTint(ctx.getColor(R.color.ui_text_tertiary))
        button.setCompoundDrawablesRelativeWithIntrinsicBounds(
            tonalIcon(ctx, iconRes, accent), null, chevron, null
        )
    }

    fun accentButtonBackground(context: Context, color: Int, radiusDp: Float): Drawable {
        val shape = GradientDrawable().apply {
            cornerRadius = dp(context, radiusDp)
            setColor(color)
        }
        return RippleDrawable(
            ColorStateList.valueOf(context.getColor(R.color.ui_ripple_on_color)), shape, null
        )
    }

    fun iconLabel(
        context: Context,
        iconRes: Int,
        tint: Int,
        label: CharSequence,
        iconDp: Int = 22,
        gapDp: Int = 6
    ): CharSequence {
        val size = dpInt(context, iconDp)
        val icon = context.getDrawable(iconRes)!!.mutate()
        icon.setTint(tint)
        icon.setBounds(0, 0, size, size)
        return SpannableStringBuilder()
            .append(" ", CenteredIconSpan(icon, dpInt(context, gapDp)), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
            .append(label)
    }

    fun dialogContent(context: Context, child: View): View =
        FrameLayout(context).apply {
            setPadding(dpInt(context, 20), dpInt(context, 8), dpInt(context, 20), 0)
            addView(
                child,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
        }

    fun paletteSwatchDrawable(
        context: Context,
        primary: Int,
        onPrimary: Int,
        tonalBg: Int,
        canvasBg: Int,
        selected: Boolean
    ): Drawable = object : Drawable() {
        private val fillPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
        private val strokePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
        private val checkPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE
            strokeCap = Paint.Cap.ROUND
            strokeJoin = Paint.Join.ROUND
        }
        private val outlineColor = context.getColor(R.color.ui_outline)
        private val ringWidth = dp(context, 2.2f)
        private val ringGap = dp(context, 2.5f)
        private val outlineWidth = dp(context, 1f).coerceAtLeast(1f)
        private val arcRect = RectF()
        private val checkPath = Path()

        override fun draw(canvas: Canvas) {
            val b = bounds
            val cx = b.exactCenterX()
            val cy = b.exactCenterY()
            val outerR = minOf(b.width(), b.height()) / 2f
            val innerR = (outerR - ringWidth - ringGap).coerceAtLeast(1f)

            if (selected) {
                strokePaint.color = primary
                strokePaint.strokeWidth = ringWidth
                canvas.drawCircle(cx, cy, outerR - ringWidth / 2f, strokePaint)
            }

            arcRect.set(cx - innerR, cy - innerR, cx + innerR, cy + innerR)

            fillPaint.color = primary
            canvas.drawArc(arcRect, 180f, 180f, true, fillPaint)

            fillPaint.color = tonalBg
            canvas.drawArc(arcRect, 90f, 90f, true, fillPaint)

            fillPaint.color = canvasBg
            canvas.drawArc(arcRect, 0f, 90f, true, fillPaint)

            strokePaint.color = outlineColor
            strokePaint.strokeWidth = outlineWidth
            canvas.drawCircle(cx, cy, innerR - outlineWidth / 2f, strokePaint)

            if (selected) {
                val badgeR = innerR * 0.44f
                fillPaint.color = primary
                canvas.drawCircle(cx, cy, badgeR, fillPaint)

                checkPaint.color = onPrimary
                checkPaint.strokeWidth = dp(context, 1.9f)
                checkPath.reset()
                checkPath.moveTo(cx - badgeR * 0.46f, cy + badgeR * 0.04f)
                checkPath.lineTo(cx - badgeR * 0.12f, cy + badgeR * 0.36f)
                checkPath.lineTo(cx + badgeR * 0.48f, cy - badgeR * 0.32f)
                canvas.drawPath(checkPath, checkPaint)
            }
        }

        override fun setAlpha(alpha: Int) {
            fillPaint.alpha = alpha
            strokePaint.alpha = alpha
            checkPaint.alpha = alpha
        }

        override fun setColorFilter(colorFilter: ColorFilter?) {
            fillPaint.colorFilter = colorFilter
            strokePaint.colorFilter = colorFilter
            checkPaint.colorFilter = colorFilter
        }

        @Deprecated("Deprecated in Java")
        override fun getOpacity(): Int = PixelFormat.TRANSLUCENT
    }

    fun bindEmptyState(view: TextView, iconRes: Int, text: CharSequence) {
        val ctx = view.context
        val size = dpInt(ctx, 36)
        val icon = ctx.getDrawable(iconRes)!!.mutate()
        icon.setTint(ctx.getColor(R.color.ui_text_tertiary))
        icon.setBounds(0, 0, size, size)
        view.setCompoundDrawables(null, icon, null, null)
        view.compoundDrawablePadding = dpInt(ctx, 10)
        view.gravity = Gravity.CENTER
        view.text = text
    }

    private class CenteredIconSpan(
        private val icon: Drawable,
        private val gapPx: Int
    ) : ReplacementSpan() {
        override fun getSize(
            paint: Paint,
            text: CharSequence?,
            start: Int,
            end: Int,
            fm: Paint.FontMetricsInt?
        ): Int = icon.bounds.width() + gapPx

        override fun draw(
            canvas: Canvas,
            text: CharSequence?,
            start: Int,
            end: Int,
            x: Float,
            top: Int,
            y: Int,
            bottom: Int,
            paint: Paint
        ) {
            val fm = paint.fontMetricsInt
            val centerY = y + (fm.ascent + fm.descent) / 2
            val iconTop = centerY - icon.bounds.height() / 2
            canvas.save()
            canvas.translate(x, iconTop.toFloat())
            icon.draw(canvas)
            canvas.restore()
        }
    }
}
