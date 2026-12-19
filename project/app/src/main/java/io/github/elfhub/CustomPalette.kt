package io.github.elfhub

import android.app.Activity
import android.app.AlertDialog
import android.app.Dialog
import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.InsetDrawable
import android.graphics.drawable.RippleDrawable
import android.os.Build
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.ImageButton
import android.widget.ProgressBar
import android.widget.TextView
import java.util.Locale
import kotlin.math.pow

/**
 * Derives balanced Material You-inspired light and dark color tokens from an
 * arbitrary user-selected RGB seed color and applies them across XML views,
 * system bars, and dialogs when [AppSettings.PALETTE_CUSTOM] is active.
 */
object CustomPalette {
    data class Tokens(
        val bg: Int,
        val surface: Int,
        val surfaceVariant: Int,
        val surfaceDialog: Int,
        val primary: Int,
        val onPrimary: Int,
        val btnTonal: Int,
        val tonePrimaryBg: Int,
        val tonePrimaryFg: Int,
    )

    @JvmStatic
    fun sanitizeSeed(color: Int): Int = (color and 0x00FFFFFF) or 0xFF000000.toInt()

    @JvmStatic
    fun formatHex(color: Int): String =
        String.format(Locale.ROOT, "#%06X", color and 0x00FFFFFF)

    @JvmStatic
    fun parseHex(raw: String?): Int? {
        val cleaned = raw?.trim()?.removePrefix("#") ?: return null
        val expanded = when (cleaned.length) {
            3 -> buildString(6) {
                for (ch in cleaned) {
                    append(ch).append(ch)
                }
            }
            6 -> cleaned
            else -> return null
        }
        val rgb = expanded.toIntOrNull(16) ?: return null
        return (rgb and 0x00FFFFFF) or 0xFF000000.toInt()
    }

    private class CachedTokens(val seed: Int, val tokens: Tokens)

    @Volatile
    private var cachedLight: CachedTokens? = null

    @Volatile
    private var cachedDark: CachedTokens? = null

    @JvmStatic
    fun derive(seedColor: Int, night: Boolean): Tokens {
        val opaqueSeed = sanitizeSeed(seedColor)
        val cached = if (night) cachedDark else cachedLight
        if (cached != null && cached.seed == opaqueSeed) {
            return cached.tokens
        }
        val hsv = FloatArray(3)
        Color.colorToHSV(opaqueSeed, hsv)
        val hue = hsv[0]
        val rawSat = hsv[1]
        val rawVal = hsv[2]
        val isNeutral = rawSat < 0.08f
        val tintSat = if (isNeutral) rawSat else rawSat.coerceIn(0.30f, 0.85f)

        val result = if (!night) {
            val primary = tuneLightPrimary(hue, rawSat, rawVal, opaqueSeed)
            val onPrimary = UiKit.contrastOn(primary)
            val hueTint = Color.HSVToColor(floatArrayOf(hue, tintSat, 0.90f))
            val bg = blend(0xFFF5F6F9.toInt(), hueTint, if (isNeutral) 0.02f else 0.06f)
            val surface = Color.WHITE
            val surfaceVariant = blend(0xFFECEEF3.toInt(), hueTint, if (isNeutral) 0.04f else 0.12f)
            val surfaceDialog = blend(Color.WHITE, hueTint, if (isNeutral) 0.01f else 0.025f)
            val btnTonal = blend(Color.WHITE, primary, 0.12f)
            val tonePrimaryBg = blend(Color.WHITE, primary, 0.17f)
            val tonePrimaryFg = blend(primary, Color.BLACK, 0.24f)
            Tokens(
                bg = bg,
                surface = surface,
                surfaceVariant = surfaceVariant,
                surfaceDialog = surfaceDialog,
                primary = primary,
                onPrimary = onPrimary,
                btnTonal = btnTonal,
                tonePrimaryBg = tonePrimaryBg,
                tonePrimaryFg = tonePrimaryFg,
            )
        } else {
            val darkPrimarySat = if (isNeutral) rawSat else rawSat.coerceIn(0.28f, 0.54f)
            val darkPrimary = tuneDarkPrimary(hue, darkPrimarySat)
            val onPrimary = Color.HSVToColor(
                floatArrayOf(hue, if (isNeutral) rawSat else rawSat.coerceIn(0.45f, 0.85f), 0.28f)
            )
            val darkHue = Color.HSVToColor(floatArrayOf(hue, if (isNeutral) 0f else 0.48f, 0.26f))
            val bg = blend(0xFF0E1014.toInt(), darkHue, if (isNeutral) 0.02f else 0.18f)
            val surface = blend(0xFF181B21.toInt(), darkHue, if (isNeutral) 0.03f else 0.20f)
            val surfaceVariant = blend(0xFF242832.toInt(), darkHue, if (isNeutral) 0.04f else 0.24f)
            val surfaceDialog = blend(0xFF1F232B.toInt(), darkHue, if (isNeutral) 0.03f else 0.22f)
            val btnTonal = blend(surfaceVariant, darkPrimary, 0.18f)
            val tonePrimaryBg = blend(0xFF1A1E26.toInt(), darkPrimary, 0.28f)
            val tonePrimaryFg = blend(darkPrimary, Color.WHITE, 0.42f)
            Tokens(
                bg = bg,
                surface = surface,
                surfaceVariant = surfaceVariant,
                surfaceDialog = surfaceDialog,
                primary = darkPrimary,
                onPrimary = onPrimary,
                btnTonal = btnTonal,
                tonePrimaryBg = tonePrimaryBg,
                tonePrimaryFg = tonePrimaryFg,
            )
        }
        if (night) {
            cachedDark = CachedTokens(opaqueSeed, result)
        } else {
            cachedLight = CachedTokens(opaqueSeed, result)
        }
        return result
    }

    @JvmStatic
    fun activeTokens(context: Context): Tokens? {
        if (AppSettings.getColorPalette(context) != AppSettings.PALETTE_CUSTOM) return null
        return derive(AppSettings.getCustomPaletteColor(context), UiKit.isNight(context))
    }

    @Suppress("DEPRECATION")
    fun applyToActivity(activity: Activity) {
        val tokens = activeTokens(activity) ?: return
        val window = activity.window ?: return
        window.setBackgroundDrawable(ColorDrawable(tokens.bg))
        window.statusBarColor = tokens.bg
        if (Build.VERSION.SDK_INT >= 27) {
            window.navigationBarColor = tokens.bg
        }
        activity.actionBar?.setBackgroundDrawable(ColorDrawable(tokens.bg))
        val root = window.decorView.findViewById<View>(android.R.id.content) ?: window.decorView
        applyToViewTree(activity, root, tokens)
    }

    fun applyToDialog(dialog: Dialog) {
        HighRefreshRate.apply(dialog)
        val ctx = dialog.context
        val tokens = activeTokens(ctx) ?: return
        val window = dialog.window
        if (window != null) {
            val radius = ctx.resources.getDimension(R.dimen.ui_radius_dialog)
            val inset = UiKit.dpInt(ctx, 16)
            val shape = GradientDrawable().apply {
                cornerRadius = radius
                setColor(tokens.surfaceDialog)
            }
            window.setBackgroundDrawable(InsetDrawable(shape, inset))
        }
        if (dialog is AlertDialog) {
            UiKit.tintAlertDialog(dialog, tokens.primary)
        }
    }

    fun applyToViewTree(context: Context, root: View, tokens: Tokens) {
        val defaultPrimary = context.getColor(R.color.ui_primary)
        val defaultOnPrimary = context.getColor(R.color.ui_on_primary)
        val defaultSurface = context.getColor(R.color.ui_surface)
        val defaultBtnTonal = context.getColor(R.color.ui_btn_tonal)
        val disabledBtnBg = context.getColor(R.color.ui_btn_disabled)
        val disabledText = context.getColor(R.color.ui_text_disabled)
        val outlineColor = context.getColor(R.color.ui_outline)
        val rippleColor = context.getColor(R.color.ui_ripple)
        val rippleOnColor = context.getColor(R.color.ui_ripple_on_color)

        fun walk(view: View) {
            if (view.id == R.id.fab_import_game && view is ImageButton) {
                val oval = GradientDrawable().apply {
                    shape = GradientDrawable.OVAL
                    setColor(tokens.primary)
                }
                view.background = RippleDrawable(ColorStateList.valueOf(rippleOnColor), oval, null)
                view.imageTintList = ColorStateList.valueOf(tokens.onPrimary)
            } else {
                recolorBackground(
                    view = view,
                    context = context,
                    defaultPrimary = defaultPrimary,
                    defaultSurface = defaultSurface,
                    defaultBtnTonal = defaultBtnTonal,
                    disabledBtnBg = disabledBtnBg,
                    outlineColor = outlineColor,
                    rippleColor = rippleColor,
                    rippleOnColor = rippleOnColor,
                    tokens = tokens,
                )
            }

            when (view) {
                is Button -> {
                    val baseColor = view.textColors?.defaultColor ?: view.currentTextColor
                    if (baseColor == defaultPrimary) {
                        view.setTextColor(
                            ColorStateList(
                                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                                intArrayOf(disabledText, tokens.primary)
                            )
                        )
                    } else if (baseColor == defaultOnPrimary &&
                        matchesSolidColor(view.background, tokens.primary)
                    ) {
                        view.setTextColor(
                            ColorStateList(
                                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                                intArrayOf(disabledText, tokens.onPrimary)
                            )
                        )
                    }
                }
                is TextView -> {
                    val baseColor = view.textColors?.defaultColor ?: view.currentTextColor
                    if (baseColor == defaultPrimary) {
                        view.setTextColor(tokens.primary)
                    }
                    if (view is EditText) {
                        val editTint = ColorStateList(
                            arrayOf(intArrayOf(android.R.attr.state_focused), IntArray(0)),
                            intArrayOf(tokens.primary, context.getColor(R.color.ui_text_tertiary))
                        )
                        view.backgroundTintList = editTint
                        view.highlightColor = UiKit.withAlpha(tokens.primary, 0x4D)
                        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                            view.textCursorDrawable?.mutate()?.setTint(tokens.primary)
                        }
                    }
                }
                is ProgressBar -> {
                    val tint = ColorStateList.valueOf(tokens.primary)
                    view.progressTintList = tint
                    view.indeterminateTintList = tint
                    view.progressBackgroundTintList = ColorStateList.valueOf(tokens.surfaceVariant)
                }
            }

            if (view is ViewGroup) {
                for (i in 0 until view.childCount) {
                    walk(view.getChildAt(i))
                }
            }
        }

        walk(root)
    }

    private fun recolorBackground(
        view: View,
        context: Context,
        defaultPrimary: Int,
        defaultSurface: Int,
        defaultBtnTonal: Int,
        disabledBtnBg: Int,
        outlineColor: Int,
        rippleColor: Int,
        rippleOnColor: Int,
        tokens: Tokens,
    ) {
        val bg = view.background ?: return
        when (bg) {
            is GradientDrawable -> {
                val fill = extractFillColor(bg) ?: return
                if (fill == defaultSurface && defaultSurface != tokens.surface) {
                    val mutated = bg.mutate() as GradientDrawable
                    mutated.setColor(tokens.surface)
                    mutated.setStroke(UiKit.dpInt(context, 1).coerceAtLeast(1), outlineColor)
                    view.background = mutated
                }
            }
            is RippleDrawable -> {
                if (bg.numberOfLayers <= 0) return
                val layer = bg.getDrawable(0) as? GradientDrawable ?: return
                val fill = extractFillColor(layer) ?: return
                when (fill) {
                    defaultPrimary -> {
                        val radius = context.resources.getDimension(R.dimen.ui_radius_button)
                        val shape = GradientDrawable().apply {
                            cornerRadius = radius
                            color = ColorStateList(
                                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                                intArrayOf(disabledBtnBg, tokens.primary)
                            )
                        }
                        view.background = RippleDrawable(ColorStateList.valueOf(rippleOnColor), shape, null)
                    }
                    defaultBtnTonal -> {
                        val radius = context.resources.getDimension(R.dimen.ui_radius_button)
                        val shape = GradientDrawable().apply {
                            cornerRadius = radius
                            color = ColorStateList(
                                arrayOf(intArrayOf(-android.R.attr.state_enabled), IntArray(0)),
                                intArrayOf(disabledBtnBg, tokens.btnTonal)
                            )
                        }
                        view.background = RippleDrawable(ColorStateList.valueOf(rippleColor), shape, null)
                    }
                    defaultSurface -> {
                        if (defaultSurface != tokens.surface) {
                            val mutatedRipple = bg.mutate() as RippleDrawable
                            val mutatedLayer = (mutatedRipple.getDrawable(0) as? GradientDrawable)?.mutate() as? GradientDrawable
                            if (mutatedLayer != null) {
                                mutatedLayer.setColor(tokens.surface)
                                mutatedLayer.setStroke(UiKit.dpInt(context, 1).coerceAtLeast(1), outlineColor)
                                view.background = mutatedRipple
                            }
                        }
                    }
                }
            }
        }
    }

    private fun extractFillColor(drawable: GradientDrawable): Int? {
        val colors = drawable.color ?: return null
        return colors.defaultColor
    }

    private fun matchesSolidColor(drawable: Drawable?, target: Int): Boolean {
        return when (drawable) {
            is GradientDrawable -> extractFillColor(drawable) == target
            is RippleDrawable -> drawable.numberOfLayers > 0 &&
                (drawable.getDrawable(0) as? GradientDrawable)?.let { extractFillColor(it) == target } == true
            else -> false
        }
    }

    private fun tuneLightPrimary(hue: Float, rawSat: Float, rawVal: Float, original: Int): Int {
        if (contrastRatio(original, Color.WHITE) >= 4.2f && rawVal >= 0.20f) {
            return original
        }
        val sat = if (rawSat < 0.08f) rawSat else rawSat.coerceIn(0.35f, 0.92f)
        var v = rawVal.coerceIn(0.24f, 0.78f)
        var candidate = Color.HSVToColor(floatArrayOf(hue, sat, v))
        var steps = 0
        while (contrastRatio(candidate, Color.WHITE) < 4.2f && v > 0.24f && steps < 18) {
            v = (v - 0.035f).coerceAtLeast(0.24f)
            candidate = Color.HSVToColor(floatArrayOf(hue, sat, v))
            steps++
        }
        return candidate
    }

    private fun tuneDarkPrimary(hue: Float, sat: Float): Int {
        var v = 0.96f
        var s = sat
        var candidate = Color.HSVToColor(floatArrayOf(hue, s, v))
        var steps = 0
        while (contrastRatio(candidate, 0xFF181B21.toInt()) < 6.5f && steps < 16) {
            s = (s - 0.03f).coerceAtLeast(0.18f)
            v = (v + 0.02f).coerceAtMost(1.0f)
            candidate = Color.HSVToColor(floatArrayOf(hue, s, v))
            steps++
        }
        return candidate
    }

    private fun relativeLuminance(color: Int): Float {
        fun linearize(channel: Int): Float {
            val c = channel / 255f
            return if (c <= 0.03928f) c / 12.92f else ((c + 0.055f) / 1.055f).toDouble().pow(2.4).toFloat()
        }
        return 0.2126f * linearize(Color.red(color)) +
            0.7152f * linearize(Color.green(color)) +
            0.0722f * linearize(Color.blue(color))
    }

    private fun contrastRatio(fg: Int, bg: Int): Float {
        val l1 = relativeLuminance(fg)
        val l2 = relativeLuminance(bg)
        val hi = maxOf(l1, l2)
        val lo = minOf(l1, l2)
        return (hi + 0.05f) / (lo + 0.05f)
    }

    private fun blend(from: Int, to: Int, ratio: Float): Int {
        val clamped = ratio.coerceIn(0f, 1f)
        val inv = 1f - clamped
        return Color.rgb(
            (Color.red(from) * inv + Color.red(to) * clamped).toInt(),
            (Color.green(from) * inv + Color.green(to) * clamped).toInt(),
            (Color.blue(from) * inv + Color.blue(to) * clamped).toInt(),
        )
    }
}
