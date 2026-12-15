package io.github.elfhub

import android.app.Dialog
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Outline
import android.graphics.Paint
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.MenuItem
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.ViewOutlineProvider
import android.view.ViewTreeObserver
import android.view.Window
import android.view.WindowManager
import android.view.animation.AccelerateInterpolator
import android.view.animation.DecelerateInterpolator
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.util.Locale

/**
 * Dedicated About screen opened from [SettingsActivity].
 *
 * Displays the animated ElfHub tile logo (matching [OnboardingActivity]),
 * developer profile (TomorrowX6), human contributors (with bots filtered out),
 * community links (QQ, Telegram, Discord), GitHub repository, and open-source licenses.
 */
class AboutActivity : ThemedActivity() {

    private companion object {
        const val QQ_GROUP_NUMBER = "383917628"
        const val TELEGRAM_URL = "https://t.me/alicehub_xyz"
        const val TELEGRAM_HANDLE = "@alicehub_xyz"
        const val DISCORD_URL = "https://discord.gg/YfSPQUaAZB"
        const val DISCORD_INVITE = "discord.gg/YfSPQUaAZB"
    }

    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Main.immediate)
    private val trackedDialogs = mutableListOf<Dialog>()

    private lateinit var logoView: ElfHubLogoView
    private lateinit var titleView: TextView
    private lateinit var versionBadge: TextView
    private lateinit var taglineView: TextView
    private lateinit var developerCard: LinearLayout
    private lateinit var contributorsCard: LinearLayout

    private fun <T : Dialog> trackDialog(dlg: T, applyCustomTheme: Boolean = true): T {
        trackedDialogs.removeAll { !it.isShowing }
        trackedDialogs.add(dlg)
        if (applyCustomTheme) {
            CustomPalette.applyToDialog(dlg)
        }
        return dlg
    }

    private fun dismissTrackedDialogs() {
        for (dlg in trackedDialogs.toList()) {
            if (dlg.isShowing) {
                try {
                    dlg.dismiss()
                } catch (_: Throwable) {
                }
            }
        }
        trackedDialogs.clear()
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_about)
        actionBar?.setDisplayHomeAsUpEnabled(true)

        val heroCard = findViewById<View>(R.id.about_hero_card)
        developerCard = findViewById(R.id.about_developer_card)
        contributorsCard = findViewById(R.id.about_contributors_card)
        val communityCard = findViewById<View>(R.id.about_community_card)
        val projectCard = findViewById<View>(R.id.about_project_card)

        heroCard.clipToOutline = true
        developerCard.clipToOutline = true
        contributorsCard.clipToOutline = true
        communityCard.clipToOutline = true
        projectCard.clipToOutline = true

        val accent = UiKit.primaryColor(this)
        heroCard.background = UiKit.accentCard(this, accent, R.dimen.ui_radius_card, clickable = false)

        logoView = findViewById(R.id.about_logo_view)
        titleView = findViewById(R.id.about_app_title)
        versionBadge = findViewById(R.id.about_version_badge)
        taglineView = findViewById(R.id.about_tagline)

        versionBadge.text = BuildConfig.VERSION_NAME
        versionBadge.setTextColor(UiKit.accentOnSurface(this, accent))
        versionBadge.background = GradientDrawable().apply {
            cornerRadius = UiKit.dp(this@AboutActivity, 12f)
            setColor(UiKit.withAlpha(accent, 28))
        }
        versionBadge.setOnClickListener {
            copyToClipboard(
                label = getString(R.string.app_name),
                value = "ElfHub ${BuildConfig.VERSION_NAME}",
                toastText = getString(R.string.about_version_copied, BuildConfig.VERSION_NAME)
            )
        }

        logoView.setOnClickListener {
            playLogoIntro(revealText = false)
        }

        renderDeveloperCard(accent)
        val initialContributors = AboutContributors.loadCachedOrBuiltin(this)
        renderContributorsCard(initialContributors, accent)
        refreshContributorsAsync(initialContributors, accent)

        val btnQqGroup = findViewById<Button>(R.id.btn_about_qq_group)
        val btnTelegram = findViewById<Button>(R.id.btn_about_telegram)
        val btnDiscord = findViewById<Button>(R.id.btn_about_discord)
        val btnLicenses = findViewById<Button>(R.id.btn_about_licenses)
        val btnGithub = findViewById<Button>(R.id.btn_about_github)

        UiKit.styleActionRow(btnQqGroup, R.drawable.ic_qq_group, accent)
        UiKit.styleActionRow(btnTelegram, R.drawable.ic_telegram, accent)
        UiKit.styleActionRow(btnDiscord, R.drawable.ic_discord, accent)
        UiKit.styleActionRow(btnLicenses, R.drawable.ic_licenses, accent)
        UiKit.styleActionRow(btnGithub, R.drawable.ic_github, accent)

        btnQqGroup.setOnClickListener { showQqGroupDialog() }
        btnTelegram.setOnClickListener { showTelegramDialog() }
        btnDiscord.setOnClickListener { showDiscordDialog() }
        btnLicenses.setOnClickListener {
            startActivity(Intent(this, LicensesMenuActivity::class.java))
        }
        btnGithub.setOnClickListener {
            openExternalUrl(GameCatalog.GITHUB_URL, getString(R.string.action_github))
        }

        playLogoIntro(revealText = true)
    }

    override fun onDestroy() {
        logoView.cancelAnimation()
        dismissTrackedDialogs()
        scope.cancel()
        super.onDestroy()
    }

    override fun onOptionsItemSelected(item: MenuItem): Boolean {
        if (item.itemId == android.R.id.home) {
            finish()
            return true
        }
        return super.onOptionsItemSelected(item)
    }

    private fun playLogoIntro(revealText: Boolean) {
        if (!revealText) {
            for (view in listOf(titleView, versionBadge, taglineView)) {
                view.alpha = 1f
                view.translationY = 0f
            }
            logoView.startIntroAnimation()
            return
        }
        val ease = DecelerateInterpolator()
        val textOffset = UiKit.dpInt(this, 14)
        fun reveal(view: View, time: Float, start: Float, end: Float) {
            val fraction = ease.getInterpolation(ElfHubLogoView.phase(time, start, end))
            view.alpha = fraction
            view.translationY = textOffset * (1f - fraction)
        }
        logoView.startIntroAnimation { time ->
            reveal(titleView, time, 1110f, 1510f)
            reveal(versionBadge, time, 1220f, 1620f)
            reveal(taglineView, time, 1300f, ElfHubLogoView.INTRO_DURATION_MS.toFloat())
        }
    }

    private fun renderDeveloperCard(accent: Int) {
        developerCard.removeAllViews()
        val dev = AboutContributors.DEVELOPER
        val row = buildPersonRow(
            profile = dev,
            subtitle = "@${dev.login} · github.com/${dev.login}",
            badgeText = getString(R.string.about_role_developer),
            avatarSizeDp = 44,
            accent = accent
        )
        developerCard.addView(row)
    }

    private fun renderContributorsCard(contributors: List<AboutContributors.Profile>, accent: Int) {
        contributorsCard.removeAllViews()
        for (person in contributors) {
            val subtitle = if (person.displayName.equals(person.login, ignoreCase = true)) {
                "github.com/${person.login}"
            } else {
                "@${person.login}"
            }
            val row = buildPersonRow(
                profile = person,
                subtitle = subtitle,
                badgeText = null,
                avatarSizeDp = 40,
                accent = accent
            )
            contributorsCard.addView(row)
        }
    }

    private fun refreshContributorsAsync(current: List<AboutContributors.Profile>, accent: Int) {
        val appCtx = applicationContext
        scope.launch {
            val fresh = withContext(Dispatchers.IO) {
                AboutContributors.refreshContributorsIfStale(appCtx)
            } ?: return@launch
            if (isFinishing || isDestroyed) return@launch
            if (fresh != current) {
                renderContributorsCard(fresh, accent)
            }
        }
    }

    private fun buildPersonRow(
        profile: AboutContributors.Profile,
        subtitle: String,
        badgeText: String?,
        avatarSizeDp: Int,
        accent: Int
    ): View {
        val row = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setBackgroundResource(R.drawable.bg_row_action)
            minimumHeight = UiKit.dpInt(this@AboutActivity, 64)
            setPadding(
                UiKit.dpInt(this@AboutActivity, 16),
                UiKit.dpInt(this@AboutActivity, 12),
                UiKit.dpInt(this@AboutActivity, 14),
                UiKit.dpInt(this@AboutActivity, 12)
            )
            tag = profile.login
            setOnClickListener { openExternalUrl(profile.profileUrl, profile.displayName) }
        }

        val avatarSizePx = UiKit.dpInt(this, avatarSizeDp)
        val avatarView = ImageView(this).apply {
            scaleType = ImageView.ScaleType.CENTER_CROP
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
            setImageBitmap(createMonogramBitmap(profile.displayName, avatarSizePx, accent))
            outlineProvider = object : ViewOutlineProvider() {
                override fun getOutline(view: View, outline: Outline) {
                    outline.setOval(0, 0, view.width, view.height)
                }
            }
            clipToOutline = true
        }
        row.addView(avatarView, LinearLayout.LayoutParams(avatarSizePx, avatarSizePx))

        val textCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(UiKit.dpInt(this@AboutActivity, 14), 0, UiKit.dpInt(this@AboutActivity, 10), 0)
        }

        val titleRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val nameTv = TextView(this).apply {
            text = profile.displayName
            setTextColor(getColor(R.color.ui_text_primary))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        titleRow.addView(nameTv)

        if (!badgeText.isNullOrBlank()) {
            val badgeTv = TextView(this).apply {
                text = badgeText
                setTextColor(UiKit.accentOnSurface(this@AboutActivity, accent))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
                typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
                setPadding(
                    UiKit.dpInt(this@AboutActivity, 8),
                    UiKit.dpInt(this@AboutActivity, 2),
                    UiKit.dpInt(this@AboutActivity, 8),
                    UiKit.dpInt(this@AboutActivity, 2)
                )
                background = GradientDrawable().apply {
                    cornerRadius = UiKit.dp(this@AboutActivity, 8f)
                    setColor(UiKit.withAlpha(accent, 28))
                }
            }
            titleRow.addView(
                badgeTv,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    marginStart = UiKit.dpInt(this@AboutActivity, 8)
                }
            )
        }

        val subtitleTv = TextView(this).apply {
            text = subtitle
            setTextColor(getColor(R.color.ui_text_secondary))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }

        textCol.addView(titleRow)
        textCol.addView(
            subtitleTv,
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply {
                topMargin = UiKit.dpInt(this@AboutActivity, 3)
            }
        )
        row.addView(textCol, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))

        val chevron = ImageView(this).apply {
            setImageResource(R.drawable.ic_chevron_right)
            imageTintList = android.content.res.ColorStateList.valueOf(getColor(R.color.ui_text_tertiary))
            importantForAccessibility = View.IMPORTANT_FOR_ACCESSIBILITY_NO
        }
        val chevronPx = UiKit.dpInt(this, 20)
        row.addView(chevron, LinearLayout.LayoutParams(chevronPx, chevronPx))

        if (profile.avatarUrl.isNotBlank()) {
            val appCtx = applicationContext
            scope.launch {
                val bmp = withContext(Dispatchers.IO) {
                    AboutContributors.loadAvatarBitmap(appCtx, profile.login, profile.avatarUrl)
                }
                if (bmp != null && !isFinishing && !isDestroyed && avatarView.isAttachedToWindow) {
                    avatarView.setImageBitmap(bmp)
                }
            }
        }
        return row
    }

    private fun createMonogramBitmap(name: String, sizePx: Int, accent: Int): Bitmap {
        val sz = sizePx.coerceAtLeast(32)
        val bmp = Bitmap.createBitmap(sz, sz, Bitmap.Config.ARGB_8888)
        val canvas = Canvas(bmp)
        val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = UiKit.withAlpha(accent, 34)
        }
        canvas.drawCircle(sz / 2f, sz / 2f, sz / 2f, bgPaint)
        val initial = name.trim().firstOrNull()?.uppercaseChar()?.toString() ?: "?"
        val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            color = UiKit.accentOnSurface(this@AboutActivity, accent)
            textSize = sz * 0.44f
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            textAlign = Paint.Align.CENTER
        }
        val fm = textPaint.fontMetrics
        val baseline = sz / 2f - (fm.ascent + fm.descent) / 2f
        canvas.drawText(initial, sz / 2f, baseline, textPaint)
        return bmp
    }

    private fun openExternalUrl(url: String, label: String) {
        try {
            startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(url)))
        } catch (_: Throwable) {
            copyToClipboard(
                label = label,
                value = url,
                toastText = getString(R.string.about_link_copied, url)
            )
        }
    }

    private fun copyToClipboard(label: String, value: String, toastText: String) {
        try {
            val cm = getSystemService(Context.CLIPBOARD_SERVICE) as? ClipboardManager
            if (cm != null) {
                cm.setPrimaryClip(ClipData.newPlainText(label, value))
                Toast.makeText(this, toastText, Toast.LENGTH_SHORT).show()
            }
        } catch (_: Throwable) {
        }
    }

    private fun showQqGroupDialog() {
        showCommunityQrDialog(
            qrDrawableRes = R.drawable.qq_group_qr,
            primaryLabel = getString(R.string.qq_group_copy_button, QQ_GROUP_NUMBER),
            onPrimaryClick = {
                copyToClipboard(
                    label = getString(R.string.action_qq_group),
                    value = QQ_GROUP_NUMBER,
                    toastText = getString(R.string.qq_group_copied, QQ_GROUP_NUMBER)
                )
            }
        )
    }

    private fun showTelegramDialog() {
        showCommunityQrDialog(
            qrDrawableRes = R.drawable.telegram_qr,
            primaryLabel = getString(R.string.telegram_open_button),
            onPrimaryClick = { dismiss ->
                try {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(TELEGRAM_URL)))
                    dismiss()
                } catch (_: Throwable) {
                    copyToClipboard(
                        label = getString(R.string.action_telegram),
                        value = TELEGRAM_URL,
                        toastText = getString(R.string.telegram_copied, TELEGRAM_URL)
                    )
                }
            },
            secondaryLabel = getString(R.string.telegram_copy_button, TELEGRAM_HANDLE),
            onSecondaryClick = {
                copyToClipboard(
                    label = getString(R.string.action_telegram),
                    value = TELEGRAM_URL,
                    toastText = getString(R.string.telegram_copied, TELEGRAM_URL)
                )
            }
        )
    }

    private fun showDiscordDialog() {
        showCommunityQrDialog(
            qrDrawableRes = R.drawable.discord_qr,
            primaryLabel = getString(R.string.discord_open_button),
            onPrimaryClick = { dismiss ->
                try {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(DISCORD_URL)))
                    dismiss()
                } catch (_: Throwable) {
                    copyToClipboard(
                        label = getString(R.string.action_discord),
                        value = DISCORD_URL,
                        toastText = getString(R.string.discord_copied, DISCORD_URL)
                    )
                }
            },
            secondaryLabel = getString(R.string.discord_copy_button, DISCORD_INVITE),
            onSecondaryClick = {
                copyToClipboard(
                    label = getString(R.string.action_discord),
                    value = DISCORD_URL,
                    toastText = getString(R.string.discord_copied, DISCORD_URL)
                )
            }
        )
    }

    private fun showCommunityQrDialog(
        qrDrawableRes: Int,
        primaryLabel: String,
        onPrimaryClick: (dismiss: () -> Unit) -> Unit,
        secondaryLabel: String? = null,
        onSecondaryClick: ((dismiss: () -> Unit) -> Unit)? = null
    ) {
        if (isFinishing || isDestroyed) return
        val dm = resources.displayMetrics
        val sheetWidth = if (dm.widthPixels > UiKit.dpInt(this, 520)) {
            UiKit.dpInt(this, 440)
        } else {
            ViewGroup.LayoutParams.MATCH_PARENT
        }
        val qrWidth = (dm.widthPixels - UiKit.dpInt(this, 64))
            .coerceIn(UiKit.dpInt(this, 220), UiKit.dpInt(this, 310))
        val chromeReserveDp = if (secondaryLabel != null) 238 else 180
        val maxByRatio = (dm.heightPixels * 0.60f).toInt().coerceAtLeast(1)
        val qrMaxHeight = (dm.heightPixels - UiKit.dpInt(this, chromeReserveDp))
            .coerceAtMost(maxByRatio)
            .coerceAtLeast(UiKit.dpInt(this, 120).coerceAtMost(maxByRatio))

        val dialog = Dialog(this)
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE)

        val scrim = View(this).apply {
            setBackgroundColor(0x8A000000.toInt())
            alpha = 0f
        }

        val handleView = View(this).apply {
            background = GradientDrawable().apply {
                cornerRadius = UiKit.dp(this@AboutActivity, 2f)
                setColor(UiKit.withAlpha(getColor(R.color.ui_text_tertiary), 0x66))
            }
        }

        val qrBitmap = BitmapFactory.decodeResource(
            resources,
            qrDrawableRes,
            BitmapFactory.Options().apply {
                inScaled = false
                inPreferredConfig = Bitmap.Config.ARGB_8888
            }
        )
        val effectiveQrWidth = if (qrBitmap != null && qrBitmap.height > 0) {
            val maxWidthForHeight = (qrMaxHeight.toFloat() * qrBitmap.width / qrBitmap.height).toInt()
            qrWidth.coerceAtMost(maxWidthForHeight.coerceAtLeast(1))
        } else {
            qrWidth
        }
        val qrView = ImageView(this).apply {
            if (qrBitmap != null) {
                setImageBitmap(qrBitmap)
            } else {
                setImageResource(qrDrawableRes)
            }
            adjustViewBounds = true
            maxHeight = qrMaxHeight
            scaleType = ImageView.ScaleType.FIT_CENTER
            background = GradientDrawable().apply {
                cornerRadius = UiKit.dp(this@AboutActivity, 16f)
                setColor(Color.WHITE)
            }
            clipToOutline = true
        }

        fun buildActionButton(label: String, filled: Boolean): Button = Button(this).apply {
            text = label
            isAllCaps = false
            isSingleLine = true
            ellipsize = TextUtils.TruncateAt.END
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
            gravity = Gravity.CENTER
            minHeight = UiKit.dpInt(this@AboutActivity, 48)
            minimumHeight = UiKit.dpInt(this@AboutActivity, 48)
            elevation = 0f
            stateListAnimator = null
            setPadding(
                UiKit.dpInt(this@AboutActivity, 16),
                UiKit.dpInt(this@AboutActivity, 12),
                UiKit.dpInt(this@AboutActivity, 16),
                UiKit.dpInt(this@AboutActivity, 12)
            )
            background = getDrawable(if (filled) R.drawable.bg_btn_filled else R.drawable.bg_btn_tonal)?.mutate()
            setTextColor(
                if (filled) UiKit.onPrimaryColor(this@AboutActivity)
                else UiKit.primaryColor(this@AboutActivity)
            )
        }

        val primaryBtn = buildActionButton(primaryLabel, filled = true)
        val secondaryBtn = secondaryLabel?.let { buildActionButton(it, filled = false) }

        val topRadius = UiKit.dp(this, 24f)
        val basePadH = UiKit.dpInt(this, 24)
        val basePadTop = UiKit.dpInt(this, 12)
        val basePadBottom = UiKit.dpInt(this, 24)

        val bodyContent = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            addView(
                qrView,
                LinearLayout.LayoutParams(effectiveQrWidth, ViewGroup.LayoutParams.WRAP_CONTENT)
            )
            addView(
                primaryBtn,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                ).apply {
                    topMargin = UiKit.dpInt(this@AboutActivity, 18)
                }
            )
            if (secondaryBtn != null) {
                addView(
                    secondaryBtn,
                    LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT,
                        ViewGroup.LayoutParams.WRAP_CONTENT
                    ).apply {
                        topMargin = UiKit.dpInt(this@AboutActivity, 10)
                    }
                )
            }
        }

        val bodyScroll = object : ScrollView(this) {
            override fun onTouchEvent(ev: MotionEvent): Boolean {
                if (!canScrollVertically(-1) && !canScrollVertically(1)) {
                    return false
                }
                return super.onTouchEvent(ev)
            }
        }.apply {
            isVerticalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_IF_CONTENT_SCROLLS
            addView(
                bodyContent,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
        }

        val sheet = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER_HORIZONTAL
            setPadding(basePadH, basePadTop, basePadH, basePadBottom)
            elevation = UiKit.dp(this@AboutActivity, 16f)
            background = GradientDrawable().apply {
                cornerRadii = floatArrayOf(
                    topRadius, topRadius,
                    topRadius, topRadius,
                    0f, 0f,
                    0f, 0f
                )
                setColor(UiKit.surfaceDialogColor(this@AboutActivity))
            }
            isClickable = true

            addView(
                handleView,
                LinearLayout.LayoutParams(
                    UiKit.dpInt(this@AboutActivity, 36),
                    UiKit.dpInt(this@AboutActivity, 4)
                ).apply {
                    bottomMargin = UiKit.dpInt(this@AboutActivity, 16)
                }
            )
            addView(
                bodyScroll,
                LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT
                )
            )
        }

        val root = FrameLayout(this).apply {
            addView(
                scrim,
                FrameLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT
                )
            )
            addView(
                sheet,
                FrameLayout.LayoutParams(
                    sheetWidth,
                    ViewGroup.LayoutParams.WRAP_CONTENT,
                    Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
                )
            )
            setOnApplyWindowInsetsListener { _, insets ->
                @Suppress("DEPRECATION")
                val bottomInset = insets.systemWindowInsetBottom.coerceAtLeast(0)
                sheet.setPadding(basePadH, basePadTop, basePadH, basePadBottom + bottomInset)
                insets
            }
        }

        var dismissing = false
        fun dismissSheet() {
            if (dismissing) return
            dismissing = true
            val targetY = sheet.height.toFloat().coerceAtLeast(UiKit.dp(this, 320f))
            scrim.animate()
                .alpha(0f)
                .setDuration(200L)
                .start()
            sheet.animate()
                .translationY(targetY)
                .setDuration(200L)
                .setInterpolator(AccelerateInterpolator(1.6f))
                .withEndAction {
                    if (dialog.isShowing) {
                        dialog.dismiss()
                    }
                }
                .start()
        }

        primaryBtn.setOnClickListener { onPrimaryClick(::dismissSheet) }
        secondaryBtn?.setOnClickListener { onSecondaryClick?.invoke(::dismissSheet) }
        scrim.setOnClickListener { dismissSheet() }

        var touchDownRawY = 0f
        sheet.setOnTouchListener { _, event ->
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    touchDownRawY = event.rawY
                    true
                }
                MotionEvent.ACTION_MOVE -> {
                    val dy = (event.rawY - touchDownRawY).coerceAtLeast(0f)
                    sheet.translationY = dy
                    val h = sheet.height.coerceAtLeast(1)
                    scrim.alpha = (1f - (dy / h) * 0.7f).coerceIn(0f, 1f)
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    val dy = (event.rawY - touchDownRawY).coerceAtLeast(0f)
                    val h = sheet.height.coerceAtLeast(1)
                    if (dy > h * 0.22f) {
                        dismissSheet()
                    } else {
                        sheet.animate()
                            .translationY(0f)
                            .setDuration(180L)
                            .setInterpolator(DecelerateInterpolator(2f))
                            .start()
                        scrim.animate()
                            .alpha(1f)
                            .setDuration(180L)
                            .start()
                    }
                    true
                }
                else -> false
            }
        }

        dialog.setContentView(root)
        dialog.setCanceledOnTouchOutside(true)
        dialog.setOnKeyListener { _, keyCode, event ->
            if (keyCode == KeyEvent.KEYCODE_BACK && event.action == KeyEvent.ACTION_UP) {
                dismissSheet()
                true
            } else {
                false
            }
        }

        dialog.window?.apply {
            setBackgroundDrawable(ColorDrawable(Color.TRANSPARENT))
            clearFlags(WindowManager.LayoutParams.FLAG_DIM_BEHIND)
            setWindowAnimations(0)
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT)
            setGravity(Gravity.BOTTOM)
            navigationBarColor = UiKit.surfaceDialogColor(this@AboutActivity)
        }

        sheet.viewTreeObserver.addOnPreDrawListener(object : ViewTreeObserver.OnPreDrawListener {
            override fun onPreDraw(): Boolean {
                sheet.viewTreeObserver.removeOnPreDrawListener(this)
                sheet.translationY = sheet.height.toFloat()
                scrim.animate()
                    .alpha(1f)
                    .setDuration(220L)
                    .start()
                sheet.animate()
                    .translationY(0f)
                    .setDuration(260L)
                    .setInterpolator(DecelerateInterpolator(2.2f))
                    .start()
                return true
            }
        })

        CustomPalette.activeTokens(this)?.let { tokens ->
            CustomPalette.applyToViewTree(this, sheet, tokens)
        }
        dialog.show()
        trackDialog(dialog, applyCustomTheme = false)
    }
}
