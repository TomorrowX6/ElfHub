package io.github.elfhub;

import android.content.Intent;
import android.graphics.BitmapFactory;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.TextView;

import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.Robolectric;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.Shadows;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;

import java.util.List;

import static org.junit.Assert.assertEquals;
import static org.junit.Assert.assertFalse;
import static org.junit.Assert.assertNotNull;
import static org.junit.Assert.assertTrue;

@RunWith(RobolectricTestRunner.class)
@Config(sdk = 34)
@ConscryptMode(ConscryptMode.Mode.OFF)
public class AboutActivityTest {

    @Test
    public void botFilterRemovesAllBotsAndExcludesDeveloperFromContributors() {
        assertTrue(AboutContributors.INSTANCE.isBotContributor("devin-ai-integration[bot]", "Bot"));
        assertTrue(AboutContributors.INSTANCE.isBotContributor("cursoragent", "User"));
        assertTrue(AboutContributors.INSTANCE.isBotContributor("fossabot", "User"));
        assertTrue(AboutContributors.INSTANCE.isBotContributor("dependabot[bot]", "Bot"));
        assertTrue(AboutContributors.INSTANCE.isBotContributor("github-actions[bot]", "Bot"));
        assertTrue(AboutContributors.INSTANCE.isBotContributor("renovate-bot", "User"));

        assertFalse(AboutContributors.INSTANCE.isBotContributor("TomorrowX6", "User"));
        assertFalse(AboutContributors.INSTANCE.isBotContributor("Plastic-time", "User"));
        assertFalse(AboutContributors.INSTANCE.isBotContributor("yuuki324", "User"));

        String sampleApiJson = "["
                + "{\"login\":\"TomorrowX6\",\"type\":\"User\",\"contributions\":200,\"html_url\":\"https://github.com/TomorrowX6\"},"
                + "{\"login\":\"devin-ai-integration[bot]\",\"type\":\"Bot\",\"contributions\":43},"
                + "{\"login\":\"Plastic-time\",\"type\":\"User\",\"contributions\":12,\"html_url\":\"https://github.com/Plastic-time\"},"
                + "{\"login\":\"cursoragent\",\"type\":\"User\",\"contributions\":8},"
                + "{\"login\":\"fossabot\",\"type\":\"User\",\"contributions\":1},"
                + "{\"login\":\"yuuki324\",\"type\":\"User\",\"contributions\":1,\"html_url\":\"https://github.com/yuuki324\"}"
                + "]";
        List<AboutContributors.Profile> parsed = AboutContributors.INSTANCE.parseContributorsJson(sampleApiJson);
        assertEquals(2, parsed.size());
        assertEquals("Plastic-time", parsed.get(0).getLogin());
        assertEquals("RRFZ", parsed.get(0).getDisplayName());
        assertEquals("yuuki324", parsed.get(1).getLogin());
    }

    @Test
    public void settingsActivityOpensAboutAndKeepsOnlyErrorLogDeveloperAndAboutInBottomCard() {
        try (ActivityController<SettingsActivity> controller =
                     Robolectric.buildActivity(SettingsActivity.class).setup()) {
            SettingsActivity activity = controller.get();
            ViewGroup card = activity.findViewById(R.id.settings_about_card);
            assertEquals(3, card.getChildCount());
            assertEquals(R.id.btn_settings_error_log, card.getChildAt(0).getId());
            assertEquals(R.id.btn_settings_developer, card.getChildAt(1).getId());
            assertEquals(R.id.btn_settings_about, card.getChildAt(2).getId());

            activity.findViewById(R.id.btn_settings_about).performClick();
            Intent started = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(started);
            assertEquals(AboutActivity.class.getName(), started.getComponent().getClassName());
        }
    }

    @Test
    public void aboutActivityDisplaysAnimatedLogoDeveloperHumanContributorsAndLinks() {
        try (ActivityController<AboutActivity> controller =
                     Robolectric.buildActivity(AboutActivity.class).setup()) {
            AboutActivity activity = controller.get();
            ElfHubLogoView logo = activity.findViewById(R.id.about_logo_view);
            assertNotNull(logo);
            // Verify R.drawable.ic_launcher decodes as a real raster bitmap (not adaptive XML null)
            assertNotNull(BitmapFactory.decodeResource(activity.getResources(), R.drawable.ic_launcher));

            TextView versionBadge = activity.findViewById(R.id.about_version_badge);
            assertEquals(BuildConfig.VERSION_NAME, versionBadge.getText().toString());

            ViewGroup scrollRoot = (ViewGroup) ((ViewGroup) activity.findViewById(R.id.about_scroll_view)).getChildAt(0);
            int commIdx = scrollRoot.indexOfChild(activity.findViewById(R.id.about_community_card));
            int projIdx = scrollRoot.indexOfChild(activity.findViewById(R.id.about_project_card));
            int devIdx = scrollRoot.indexOfChild(activity.findViewById(R.id.about_developer_card));
            int contribIdx = scrollRoot.indexOfChild(activity.findViewById(R.id.about_contributors_card));
            assertTrue("Developer and Contributors should be placed below Community and Project cards",
                    commIdx >= 0 && projIdx > commIdx && devIdx > projIdx && contribIdx > devIdx);

            LinearLayout devCard = activity.findViewById(R.id.about_developer_card);
            assertEquals(1, devCard.getChildCount());
            View devRow = devCard.getChildAt(0);
            assertEquals("TomorrowX6", devRow.getTag());
            devRow.performClick();
            Intent devIntent = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(devIntent);
            assertEquals(Intent.ACTION_VIEW, devIntent.getAction());
            assertEquals("https://github.com/TomorrowX6", devIntent.getDataString());

            LinearLayout contribCard = activity.findViewById(R.id.about_contributors_card);
            assertEquals(AboutContributors.INSTANCE.getBUILTIN_CONTRIBUTORS().size(), contribCard.getChildCount());
            for (int i = 0; i < contribCard.getChildCount(); i++) {
                String login = String.valueOf(contribCard.getChildAt(i).getTag());
                assertFalse("Bot must not appear in contributors: " + login,
                        AboutContributors.INSTANCE.isBotContributor(login, "User"));
                assertFalse("Developer should not be duplicated in contributors",
                        "TomorrowX6".equalsIgnoreCase(login));
            }

            activity.findViewById(R.id.btn_about_licenses).performClick();
            Intent licIntent = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(licIntent);
            assertEquals(LicensesMenuActivity.class.getName(), licIntent.getComponent().getClassName());

            activity.findViewById(R.id.btn_about_github).performClick();
            Intent ghIntent = Shadows.shadowOf(activity).getNextStartedActivity();
            assertNotNull(ghIntent);
            assertEquals(Intent.ACTION_VIEW, ghIntent.getAction());
            assertEquals(GameCatalog.GITHUB_URL, ghIntent.getDataString());

            assertNotNull(activity.findViewById(R.id.about_scroll_view));

            TextView titleView = activity.findViewById(R.id.about_app_title);
            TextView taglineView = activity.findViewById(R.id.about_tagline);
            titleView.setAlpha(0f);
            versionBadge.setAlpha(0f);
            taglineView.setAlpha(0f);
            logo.performClick();
            assertEquals(1f, titleView.getAlpha(), 0.001f);
            assertEquals(1f, versionBadge.getAlpha(), 0.001f);
            assertEquals(1f, taglineView.getAlpha(), 0.001f);
            assertEquals(0f, titleView.getTranslationY(), 0.001f);
        }
    }
}
