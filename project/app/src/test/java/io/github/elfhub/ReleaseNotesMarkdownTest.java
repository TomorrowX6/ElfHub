package io.github.elfhub;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.graphics.Typeface;
import android.text.Spanned;
import android.text.method.LinkMovementMethod;
import android.text.style.BulletSpan;
import android.text.style.ClickableSpan;
import android.text.style.ImageSpan;
import android.text.style.StyleSpan;
import android.text.style.TypefaceSpan;
import android.text.style.URLSpan;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.WebView;
import android.widget.TextView;

import org.json.JSONObject;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.Shadows;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;

import static org.junit.Assert.*;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
public class ReleaseNotesMarkdownTest {
    private ActivityController<Activity> controller;
    private AlertDialog dialog;

    @Before public void setUp() {
        controller = Robolectric.buildActivity(Activity.class).setup();
    }

    @After public void tearDown() {
        if (dialog != null) dialog.dismiss();
        controller.close();
        AppUpdater.INSTANCE.clearPendingForTest();
    }

    private TextView show(Object body) throws Exception {
        if (dialog != null) dialog.dismiss();
        JSONObject json = new JSONObject().put("tag_name", "v1.1.26").put("body", body);
        UpdateCheck.ReleaseInfo release = UpdateCheck.INSTANCE.parseGitHubRelease(json);
        assertNotNull(release);
        dialog = AppUpdater.INSTANCE.showUpdateDialog(controller.get(), release);
        assertNotNull(dialog);
        TextView notes = dialog.findViewById(R.id.update_release_notes);
        assertNotNull(notes);
        return notes;
    }

    private static void assertNoWebView(View view) {
        assertFalse(view instanceof WebView);
        if (view instanceof ViewGroup) {
            ViewGroup group = (ViewGroup) view;
            for (int i = 0; i < group.getChildCount(); i++) assertNoWebView(group.getChildAt(i));
        }
    }

    private static <T> T spanAt(Spanned text, String value, Class<T> type) {
        int start = text.toString().indexOf(value);
        assertTrue(value, start >= 0);
        T[] spans = text.getSpans(start, start + value.length(), type);
        assertEquals(value, 1, spans.length);
        return spans[0];
    }

    @Test public void releaseHeadingsBulletsCodeAndContributorLinksRenderInTheDialog() throws Exception {
        String url = "https://github.com/TomorrowX6";
        TextView notes = show("### 更新内容\r\n\r\n- 新增自建镜像更新源（#12）\r\n"
                + "- 感谢 [@TomorrowX6](" + url + ") 的维护（#13）\r\n\r\n"
                + "### 附件\r\n\r\n- `ElfHub-v1.1.26-arm64-v8a.apk`：Android");
        assertNoWebView(dialog.getWindow().getDecorView());
        assertTrue(notes.getText() instanceof Spanned);
        Spanned text = (Spanned) notes.getText();
        String plain = text.toString();
        assertFalse(plain.contains("###"));
        assertFalse(plain.contains("\r"));
        assertFalse(plain.contains("`"));
        assertFalse(plain.contains(url));
        assertTrue(plain.contains("#12"));
        assertEquals(Typeface.BOLD, spanAt(text, "更新内容", StyleSpan.class).getStyle());
        assertEquals(Typeface.BOLD, spanAt(text, "附件", StyleSpan.class).getStyle());
        assertEquals(3, text.getSpans(0, text.length(), BulletSpan.class).length);
        spanAt(text, "ElfHub-v1.1.26-arm64-v8a.apk", TypefaceSpan.class);
        assertEquals(1, text.getSpans(0, text.length(), ClickableSpan.class).length);
        URLSpan author = spanAt(text, "@TomorrowX6", URLSpan.class);
        assertEquals(url, author.getURL());
        assertTrue(notes.getMovementMethod() instanceof LinkMovementMethod);
        author.onClick(notes);
        Intent intent = Shadows.shadowOf(controller.get()).getNextStartedActivity();
        assertNotNull(intent);
        assertEquals(Intent.ACTION_VIEW, intent.getAction());
        assertEquals(url, intent.getDataString());
    }

    @Test public void imagesStayTextAndNonWebDestinationsAreNotClickable() throws Exception {
        TextView notes = show("![预览](https://example.org/preview.png)\n"
                + "[本地](file:///local) [内容](content://example/data) [邮件](mailto:dev@example.org)\n"
                + "[网页](https://example.org/notes)");
        Spanned text = (Spanned) notes.getText();
        assertTrue(text.toString().contains("预览"));
        assertFalse(text.toString().contains("preview.png"));
        assertEquals(0, text.getSpans(0, text.length(), ImageSpan.class).length);
        assertEquals(1, text.getSpans(0, text.length(), ClickableSpan.class).length);
        assertEquals("https://example.org/notes", spanAt(text, "网页", URLSpan.class).getURL());
    }

    @Test public void orderedListsEmphasisAndLiteralCode() throws Exception {
        Spanned text = (Spanned) show("3. **修复** &amp; *优化*\n4. `**literal**`").getText();
        assertEquals("3. 修复 & 优化\n4. **literal**", text.toString());
        assertEquals(Typeface.BOLD, spanAt(text, "修复", StyleSpan.class).getStyle());
        assertEquals(Typeface.ITALIC, spanAt(text, "优化", StyleSpan.class).getStyle());
        spanAt(text, "**literal**", TypefaceSpan.class);
    }

    @Test public void plainTextAndMissingNotesKeepTheirFallbacks() throws Exception {
        String plain = "修复遗作光标交互。";
        assertEquals(plain, show(plain).getText().toString());
        String fallback = controller.get().getString(R.string.update_dialog_no_notes);
        assertEquals(fallback, show("  \r\n\t").getText().toString());
        assertEquals(fallback, show(JSONObject.NULL).getText().toString());
    }

    @Test public void truncationKeepsSurrogatePairsIntact() throws Exception {
        StringBuilder body = new StringBuilder("A");
        while (body.length() < 32_000) body.append("🎮");
        String text = show(body.toString()).getText().toString();
        assertTrue(text.startsWith("A🎮"));
        assertTrue(text.length() < body.length());
        assertFalse(text.codePoints().anyMatch(cp -> cp >= 0xd800 && cp <= 0xdfff));
    }
}
