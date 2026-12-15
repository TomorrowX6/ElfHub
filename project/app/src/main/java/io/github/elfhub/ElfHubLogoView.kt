package io.github.elfhub

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.util.AttributeSet
import android.view.View
import android.view.animation.LinearInterpolator
import android.view.animation.OvershootInterpolator
import kotlin.math.abs
import kotlin.math.roundToInt
import kotlin.random.Random

/**
 * Animated ElfHub tile-assemble logo view for [AboutActivity].
 *
 * Decodes the raster `R.drawable.ic_launcher` (NOT `R.mipmap.ic_launcher`, which is an
 * adaptive-icon XML on API 26+) and plays the 1750 ms scatter-assemble -> overshoot bounce
 * -> sparkle glint sequence matching [OnboardingActivity].
 */
class ElfHubLogoView @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : View(context, attrs, defStyleAttr) {

    companion object {
        const val INTRO_DURATION_MS = 1750L

        internal fun phase(time: Float, start: Float, end: Float): Float =
            ((time - start) / (end - start)).coerceIn(0f, 1f)
    }

    private data class Tile(val source: Rect, val start: Float, val offsetX: Int, val offsetY: Int)

    private val bitmap = BitmapFactory.decodeResource(
        resources,
        R.drawable.ic_launcher,
        BitmapFactory.Options().apply { inScaled = false }
    )
    private val paint = Paint().apply { isFilterBitmap = true }
    private val destination = RectF()
    private val bounce = OvershootInterpolator(2f)
    private var activeAnimator: ValueAnimator? = null

    private val tiles: List<Tile> = buildList {
        val bmp = bitmap ?: return@buildList
        if (bmp.width <= 0 || bmp.height <= 0) return@buildList
        val random = Random(42)
        val step = (minOf(bmp.width, bmp.height) / 10).coerceAtLeast(12)
        val pixels = IntArray(bmp.width * bmp.height)
        bmp.getPixels(pixels, 0, bmp.width, 0, 0, bmp.width, bmp.height)
        for (y in 0 until bmp.height step step) {
            for (x in 0 until bmp.width step step) {
                val right = minOf(x + step, bmp.width)
                val bottom = minOf(y + step, bmp.height)
                if (!(y until bottom).any { row ->
                        (x until right).any { column -> pixels[row * bmp.width + column] ushr 24 != 0 }
                    }
                ) continue
                val start = 360f * (x + y) / (bmp.width + bmp.height) + random.nextInt(125)
                add(Tile(Rect(x, y, right, bottom), start, random.nextInt(-20, 21), random.nextInt(-20, 21)))
            }
        }
    }

    var playTime: Float = INTRO_DURATION_MS.toFloat()
        set(value) {
            field = value
            invalidate()
        }

    fun startIntroAnimation(onUpdate: ((Float) -> Unit)? = null): ValueAnimator? {
        cancelAnimation()
        if (!ValueAnimator.areAnimatorsEnabled()) {
            playTime = INTRO_DURATION_MS.toFloat()
            onUpdate?.invoke(INTRO_DURATION_MS.toFloat())
            return null
        }
        playTime = 0f
        onUpdate?.invoke(0f)
        val animator = ValueAnimator.ofFloat(0f, INTRO_DURATION_MS.toFloat()).apply {
            duration = INTRO_DURATION_MS
            interpolator = LinearInterpolator()
            addUpdateListener { anim ->
                val t = anim.animatedValue as Float
                playTime = t
                onUpdate?.invoke(t)
            }
            start()
        }
        activeAnimator = animator
        return animator
    }

    fun cancelAnimation() {
        activeAnimator?.cancel()
        activeAnimator = null
    }

    override fun onDetachedFromWindow() {
        cancelAnimation()
        super.onDetachedFromWindow()
    }

    override fun onDraw(canvas: Canvas) {
        val bmp = bitmap ?: return
        if (bmp.width <= 0 || bmp.height <= 0) return
        val x = width / 2f
        val y = height / 2f
        val size = minOf(width, height) * (112f / 170f)
        val left = x - size / 2f
        val top = y - size / 2f
        if (playTime < 940f) {
            val scaleX = size / bmp.width
            val scaleY = size / bmp.height
            for (tile in tiles) {
                val progress = phase(playTime, tile.start, tile.start + 450f)
                if (progress == 0f) continue
                val remaining = 1f - progress
                val dx = (tile.offsetX * size / 112f * remaining * remaining).roundToInt()
                val dy = (tile.offsetY * size / 112f * remaining * remaining).roundToInt()
                val src = tile.source
                destination.set(
                    left + src.left * scaleX + dx,
                    top + src.top * scaleY + dy,
                    left + src.right * scaleX + dx,
                    top + src.bottom * scaleY + dy
                )
                paint.alpha = (255 * (1f - remaining * remaining)).toInt()
                canvas.drawBitmap(bmp, src, destination, paint)
            }
        } else {
            val settle = bounce.getInterpolation(phase(playTime, 940f, 1220f))
            val scale = 1f + 0.14f * (settle - 1f) * phase(playTime, 940f, 990f)
            canvas.save()
            canvas.scale(scale, scale, x, y)
            destination.set(left, top, left + size, top + size)
            paint.alpha = 255
            canvas.drawBitmap(bmp, null, destination, paint)
            canvas.restore()
        }
        val glint = phase(playTime, 1140f, 1390f)
        if (glint > 0f && glint < 1f) {
            val peak = 1f - abs(2f * glint - 1f)
            val pixel = size / 38f
            val cx = x + 0.48f * size
            val cy = y - 0.46f * size
            val arm = pixel * (1f + 2f * peak)
            paint.color = withOpacity(Color.DKGRAY, (220 * peak).toInt())
            canvas.drawRect(cx - arm, cy - pixel, cx + arm, cy + pixel, paint)
            canvas.drawRect(cx - pixel, cy - arm, cx + pixel, cy + arm, paint)
            paint.color = withOpacity(Color.WHITE, (255 * peak).toInt())
            canvas.drawRect(cx - pixel / 2, cy - arm, cx + pixel / 2, cy + arm, paint)
            canvas.drawRect(cx - arm, cy - pixel / 2, cx + arm, cy + pixel / 2, paint)
        }
    }

    private fun withOpacity(color: Int, alpha: Int): Int =
        Color.argb(alpha, Color.red(color), Color.green(color), Color.blue(color))
}
