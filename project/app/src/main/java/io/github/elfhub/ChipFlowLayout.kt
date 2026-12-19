package io.github.elfhub

import android.content.Context
import android.util.AttributeSet
import android.view.View
import android.view.ViewGroup

/**
 * Lightweight wrapping flow layout for horizontal status/tag chips.
 *
 * Places visible children left-to-right (or right-to-left in RTL locales) and wraps to a new line
 * whenever the next chip would exceed the available width, preventing right-edge clipping on
 * narrow screens, longer English/Japanese labels, and enlarged font scales.
 */
class ChipFlowLayout @JvmOverloads constructor(
    context: Context,
    attrs: AttributeSet? = null,
    defStyleAttr: Int = 0
) : ViewGroup(context, attrs, defStyleAttr) {

    var horizontalSpacing: Int = UiKit.dpInt(context, 4)
        set(value) {
            val clamped = value.coerceAtLeast(0)
            if (field != clamped) {
                field = clamped
                requestLayout()
            }
        }

    var verticalSpacing: Int = UiKit.dpInt(context, 4)
        set(value) {
            val clamped = value.coerceAtLeast(0)
            if (field != clamped) {
                field = clamped
                requestLayout()
            }
        }

    init {
        if (attrs != null) {
            val ta = context.obtainStyledAttributes(attrs, R.styleable.ChipFlowLayout, defStyleAttr, 0)
            try {
                horizontalSpacing = ta.getDimensionPixelSize(
                    R.styleable.ChipFlowLayout_chipHorizontalSpacing,
                    horizontalSpacing
                )
                verticalSpacing = ta.getDimensionPixelSize(
                    R.styleable.ChipFlowLayout_chipVerticalSpacing,
                    verticalSpacing
                )
            } finally {
                ta.recycle()
            }
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val widthMode = MeasureSpec.getMode(widthMeasureSpec)
        val widthSize = MeasureSpec.getSize(widthMeasureSpec)
        val padH = paddingLeft + paddingRight
        val padV = paddingTop + paddingBottom
        val hasWidthLimit = widthMode != MeasureSpec.UNSPECIFIED
        val maxLineWidth = if (hasWidthLimit) (widthSize - padH).coerceAtLeast(0) else Int.MAX_VALUE

        val childWidthSpec = if (hasWidthLimit) {
            MeasureSpec.makeMeasureSpec(maxLineWidth, MeasureSpec.AT_MOST)
        } else {
            MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        }
        val childHeightSpec = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)

        var lineWidth = 0
        var lineHeight = 0
        var lineHasItem = false
        var maxUsedWidth = 0
        var totalHeight = 0

        for (i in 0 until childCount) {
            val child = getChildAt(i)
            if (child.visibility == View.GONE) continue

            val lp = child.layoutParams
            val cwSpec = getChildMeasureSpec(childWidthSpec, 0, lp?.width ?: LayoutParams.WRAP_CONTENT)
            val chSpec = getChildMeasureSpec(childHeightSpec, 0, lp?.height ?: LayoutParams.WRAP_CONTENT)
            child.measure(cwSpec, chSpec)

            val cw = child.measuredWidth
            val ch = child.measuredHeight

            if (lineHasItem && lineWidth + horizontalSpacing + cw > maxLineWidth) {
                maxUsedWidth = maxOf(maxUsedWidth, lineWidth)
                totalHeight += lineHeight + verticalSpacing
                lineWidth = cw
                lineHeight = ch
            } else {
                lineWidth = if (lineHasItem) lineWidth + horizontalSpacing + cw else cw
                lineHeight = maxOf(lineHeight, ch)
                lineHasItem = true
            }
        }

        if (lineHasItem) {
            maxUsedWidth = maxOf(maxUsedWidth, lineWidth)
            totalHeight += lineHeight
        }

        val desiredWidth = maxOf(maxUsedWidth + padH, suggestedMinimumWidth)
        val desiredHeight = maxOf(totalHeight + padV, suggestedMinimumHeight)
        setMeasuredDimension(
            resolveSize(desiredWidth, widthMeasureSpec),
            resolveSize(desiredHeight, heightMeasureSpec)
        )
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val width = r - l
        val contentLeft = paddingLeft
        val contentRight = width - paddingRight
        val maxLineWidth = (contentRight - contentLeft).coerceAtLeast(0)
        val isRtl = layoutDirection == View.LAYOUT_DIRECTION_RTL

        var y = paddingTop
        var index = 0
        val count = childCount
        while (index < count) {
            while (index < count && getChildAt(index).visibility == View.GONE) {
                index++
            }
            if (index >= count) break

            val lineStart = index
            var lineWidth = 0
            var lineHeight = 0
            var lineHasItem = false
            while (index < count) {
                val child = getChildAt(index)
                if (child.visibility == View.GONE) {
                    index++
                    continue
                }
                val cw = child.measuredWidth
                val ch = child.measuredHeight
                if (lineHasItem && lineWidth + horizontalSpacing + cw > maxLineWidth) {
                    break
                }
                lineWidth = if (lineHasItem) lineWidth + horizontalSpacing + cw else cw
                lineHeight = maxOf(lineHeight, ch)
                lineHasItem = true
                index++
            }
            val lineEnd = index

            var offsetInLine = 0
            var placedFirst = false
            for (i in lineStart until lineEnd) {
                val child = getChildAt(i)
                if (child.visibility == View.GONE) continue
                if (placedFirst) {
                    offsetInLine += horizontalSpacing
                }
                val cw = child.measuredWidth
                val ch = child.measuredHeight
                val childTop = y + (lineHeight - ch) / 2
                val childLeft: Int
                val childRight: Int
                if (isRtl) {
                    childRight = contentRight - offsetInLine
                    childLeft = childRight - cw
                } else {
                    childLeft = contentLeft + offsetInLine
                    childRight = childLeft + cw
                }
                child.layout(childLeft, childTop, childRight, childTop + ch)
                offsetInLine += cw
                placedFirst = true
            }

            y += lineHeight + verticalSpacing
        }
    }

    override fun generateDefaultLayoutParams(): LayoutParams =
        LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT)

    override fun generateLayoutParams(attrs: AttributeSet?): LayoutParams =
        LayoutParams(context, attrs)

    override fun checkLayoutParams(p: LayoutParams?): Boolean = p != null
}
