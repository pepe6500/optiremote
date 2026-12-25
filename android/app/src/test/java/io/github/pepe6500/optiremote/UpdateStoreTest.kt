package io.github.pepe6500.optiremote

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File

class UpdateStoreTest {
    @get:Rule val folder = TemporaryFolder()
    private val fixture = UpdateFixture()
    private val place get() = File(folder.root, "update")
    private val store get() = UpdateStore(place, fixture.source)

    @Test fun remembersWhatWasDownloaded() {
        assertNull(store.release())
        val found = fixture.signed()
        store.save(found)
        assertEquals(found.release, store.release())
        assertFalse(store.holds(found.release))
        store.apk(found.release).writeBytes(fixture.apk)
        assertTrue(store.holds(found.release))
        store.save(fixture.signed()) // 같은 목록을 다시 받아도 받아 둔 파일은 그대로다.
        assertTrue(store.holds(found.release))
    }

    @Test fun keepsOnlyTheNewestVersion() {
        val old = fixture.signed()
        store.save(old)
        store.apk(old.release).writeBytes(fixture.apk)
        val new = fixture.signed { put("versionCode", 602) }
        store.save(new)
        assertEquals(new.release, store.release())
        assertFalse(store.apk(old.release).exists())
    }

    @Test fun doesNotTrustAChangedFile() {
        store.save(fixture.signed())
        File(place, "android-update.json").writeBytes(fixture.manifest { put("versionCode", 999) })
        assertNull(store.release())
    }

    @Test fun leavesNothingBehind() {
        val found = fixture.signed()
        store.save(found)
        store.apk(found.release).writeBytes(fixture.apk)
        store.clear()
        assertTrue(folder.root.list()!!.isEmpty())
    }

    @Test fun checksEverySixHours() {
        val now = 1_800_000_000_000L
        assertTrue(UpdateStore.due(now, 0))
        val next = now + UpdateStore.CHECK_EVERY
        assertFalse(UpdateStore.due(now, next))
        assertFalse(UpdateStore.due(next - 1, next))
        assertTrue(UpdateStore.due(next, next))
        assertTrue("시계를 뒤로 돌렸다", UpdateStore.due(now - 1, next))
    }
}
