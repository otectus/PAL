package dev.otectus.pal.mobile

import android.app.Notification
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.junit4.v2.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import dev.otectus.pal.mobile.data.DesktopNotice
import dev.otectus.pal.mobile.protocol.Message
import dev.otectus.pal.mobile.protocol.QuotaWait
import dev.otectus.pal.mobile.protocol.Session
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotNull
import org.junit.Rule
import org.junit.Test

/** A task its provider paused at a usage limit: the phone says when the desktop continues it and offers to cancel. */
class UsageLimitTest {
    @get:Rule val compose = createAndroidComposeRule<MainActivity>()
    private fun text(id: Int, vararg args: Any) = compose.activity.getString(id, *args)
    private fun show(content: @Composable () -> Unit) { compose.activity.runOnUiThread { compose.activity.setContent { PALTheme { Surface { Column(Modifier.padding(PALLayout.gutter)) { content() } } } } }; compose.waitForIdle() }
    private val dueAt = System.currentTimeMillis() + 3_600_000
    private fun wait(state: String = "waiting", estimated: Boolean = false) = QuotaWait(id = "wait", provider = "claude", window = "five_hour", dueAt = dueAt, estimated = estimated, state = state)
    /** The line as this phone writes it: its own zone and clock format. */
    private fun resumes(estimated: Boolean = false): String {
        val (today, time) = usageLimitTime(compose.activity, dueAt)
        val line = text(if (today) R.string.usage_limit_resumes_today else R.string.usage_limit_resumes_later, "Claude Code", time)
        return if (estimated) text(R.string.usage_limit_estimated, line) else line
    }

    @Test fun aPausedTaskSaysWhenItResumesAndCanBeCancelled() {
        var cancelled = 0
        show { UsageLimitNotice(wait(), cancelling = false) { cancelled++ } }
        compose.onNodeWithText(resumes()).assertIsDisplayed()
        compose.onNodeWithText(text(R.string.usage_limit_cancel)).performClick()
        assertEquals(1, cancelled)
    }

    @Test fun anEstimatedTimeIsMarkedAndACheckAfterARestartOffersNothingToCancel() {
        show { UsageLimitNotice(wait(estimated = true), cancelling = false) {} }
        compose.onNodeWithText(resumes(estimated = true)).assertIsDisplayed()
        show { UsageLimitNotice(wait(state = "checking"), cancelling = false) {} }
        compose.onNodeWithText(text(R.string.usage_limit_checking, "Claude Code")).assertIsDisplayed()
        compose.onNodeWithText(text(R.string.usage_limit_cancel)).assertDoesNotExist()
    }

    @Test fun theConversationListSaysWhenItResumesInsteadOfInterrupted() {
        val session = Session(id = "s", provider = "claude", title = "Fix the build", status = "interrupted", quotaWait = wait())
        show { Text(sessionDisplayStatus(session)) }
        compose.onNodeWithText(text(R.string.usage_limit_status, usageLimitTime(compose.activity, dueAt).second)).assertIsDisplayed()
        compose.onNodeWithText(text(R.string.status_interrupted)).assertDoesNotExist()
    }

    @Test fun theDesktopNoticeBecomesANotificationWithTheResumeTime() {
        val notice = PALNotifications.notice(compose.activity, DesktopNotice(kind = "quota", sessionId = "s", title = "Fix the build", provider = "claude", dueAt = dueAt, estimated = true))
        assertNotNull(notice)
        val alert = notice!!.second
        assertEquals(text(R.string.usage_limit_notice_title), alert.extras.getCharSequence(Notification.EXTRA_TITLE).toString())
        val time = text(R.string.usage_limit_estimated, usageLimitTime(compose.activity, dueAt).second)
        assertEquals(text(R.string.usage_limit_notice_text, "Fix the build", time), alert.extras.getCharSequence(Notification.EXTRA_TEXT).toString())
    }

    @Test fun palsContinuationNoteBelongsToTheConversation() {
        val note = Message(id = "note", sessionId = "s", role = "user", kind = "continuation", text = "Claude Code’s usage limit reset. PAL asked Claude Code to continue the interrupted task.", revision = "1", time = 1)
        show { ConversationTimeline(listOf(note), false, "working") { Text(it.text) } }
        compose.onNodeWithText(note.text).assertIsDisplayed()
    }
}
