package io.github.elfhub

import android.content.Context
import android.graphics.Typeface
import android.net.Uri
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.BackgroundColorSpan
import android.text.style.BulletSpan
import android.text.style.ForegroundColorSpan
import android.text.style.LeadingMarginSpan
import android.text.style.QuoteSpan
import android.text.style.RelativeSizeSpan
import android.text.style.StyleSpan
import android.text.style.TypefaceSpan
import android.text.style.URLSpan
import org.commonmark.node.*
import org.commonmark.parser.Parser

/** Render GitHub and F-Droid release notes in the native update dialog. */
internal class ReleaseNotesMarkdown private constructor(private val context: Context) : AbstractVisitor() {
    companion object {
        private const val MAX_LENGTH = 2400
        private val parser = Parser.builder().build()

        fun render(context: Context, raw: String): CharSequence {
            val notes = raw.replace("\r\n", "\n").replace('\r', '\n').trim()
            val clipped = notes.length > MAX_LENGTH
            val input = if (clipped) {
                val end = if (notes[MAX_LENGTH - 1].isHighSurrogate()) MAX_LENGTH - 1 else MAX_LENGTH
                notes.substring(0, end).trimEnd()
            } else notes
            if (input.isEmpty()) return context.getString(R.string.update_dialog_no_notes)
            val renderer = ReleaseNotesMarkdown(context)
            parser.parse(input).accept(renderer)
            val output = renderer.text
            if (renderer.tooDeep || output.isBlank()) return input + if (clipped) "\n…" else ""
            if (clipped) output.append("\n…")
            return output
        }
    }

    private val text = SpannableStringBuilder()
    private val accent = UiKit.primaryColor(context)
    private var nextNumber = 1
    private var depth = 0
    private var tooDeep = false

    // A long run of nested quotes can exceed the Android UI thread's stack.
    override fun visitChildren(parent: Node) {
        if (depth >= 24) {
            tooDeep = true
            return
        }
        depth++
        super.visitChildren(parent)
        depth--
    }

    private fun span(start: Int, style: Any) {
        if (start < text.length) text.setSpan(style, start, text.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
    }

    private fun block(node: Node) {
        if (text.isEmpty() || (node.parent is ListItem && node.previous == null)) return
        text.append(if (node.parent is Document) "\n\n" else "\n")
    }

    override fun visit(heading: Heading) {
        block(heading)
        val start = text.length
        visitChildren(heading)
        span(start, StyleSpan(Typeface.BOLD))
        span(start, RelativeSizeSpan(if (heading.level <= 2) 1.2f else 1.1f))
        span(start, ForegroundColorSpan(context.getColor(R.color.ui_text_primary)))
    }

    override fun visit(paragraph: Paragraph) {
        block(paragraph)
        visitChildren(paragraph)
    }

    override fun visit(list: BulletList) {
        block(list)
        visitChildren(list)
    }

    override fun visit(list: OrderedList) {
        block(list)
        val saved = nextNumber
        nextNumber = list.markerStartNumber ?: 1
        visitChildren(list)
        nextNumber = saved
    }

    override fun visit(item: ListItem) {
        if (item.previous != null) text.append('\n')
        val start = text.length
        val ordered = item.parent is OrderedList
        if (ordered) text.append("${nextNumber++}. ")
        visitChildren(item)
        if (ordered) span(start, LeadingMarginSpan.Standard(0, UiKit.dpInt(context, 18)))
        else span(start, BulletSpan(UiKit.dpInt(context, 7), accent))
    }

    override fun visit(quote: BlockQuote) {
        block(quote)
        val start = text.length
        visitChildren(quote)
        span(start, QuoteSpan(accent))
    }

    override fun visit(emphasis: Emphasis) = styled(emphasis, Typeface.ITALIC)
    override fun visit(strong: StrongEmphasis) = styled(strong, Typeface.BOLD)

    private fun styled(node: Node, style: Int) {
        val start = text.length
        visitChildren(node)
        span(start, StyleSpan(style))
    }

    override fun visit(link: Link) {
        val start = text.length
        visitChildren(link)
        val uri = Uri.parse(link.destination).normalizeScheme()
        if ((uri.scheme == "https" || uri.scheme == "http") && !uri.host.isNullOrBlank()) {
            span(start, URLSpan(uri.toString()))
        }
    }

    private fun appendCode(value: String) {
        val start = text.length
        text.append(value)
        span(start, TypefaceSpan("monospace"))
        span(start, RelativeSizeSpan(0.92f))
        span(start, BackgroundColorSpan(UiKit.surfaceVariantColor(context)))
    }

    override fun visit(code: Code) = appendCode(code.literal)
    override fun visit(code: FencedCodeBlock) { block(code); appendCode(code.literal.trimEnd('\n')) }
    override fun visit(code: IndentedCodeBlock) { block(code); appendCode(code.literal.trimEnd('\n')) }
    override fun visit(rule: ThematicBreak) { block(rule); text.append("———") }
    override fun visit(line: HardLineBreak) { text.append('\n') }
    override fun visit(line: SoftLineBreak) { text.append('\n') }
    override fun visit(literal: Text) { text.append(literal.literal) }
    // Images contribute only their alt text via AbstractVisitor. No HTML or remote content is loaded.
    override fun visit(html: HtmlBlock) { block(html); text.append(html.literal.trimEnd('\n')) }
}
