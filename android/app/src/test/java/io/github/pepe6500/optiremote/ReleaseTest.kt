package io.github.pepe6500.optiremote

import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class ReleaseTest {
    private val fixture = UpdateFixture()

    @Test fun opensASignedList() {
        val release = fixture.open()!!
        assertEquals("0.6.1", release.version)
        assertEquals(601L, release.versionCode)
        assertEquals(fixture.apk.size.toLong(), release.size)
        assertEquals("바뀐 점", release.notes)
    }

    // r이나 s가 작거나 맨 앞 비트가 1이면 ASN.1로 옮길 때 길이가 달라진다.
    @Test fun readsEverySignatureOfTheKey() {
        val data = fixture.manifest()
        repeat(600) { assertNotNull(Release.open(data, fixture.sign(data), fixture.source)) }
    }

    @Test fun refusesAListThatIsNotSignedByOurKey() {
        val data = fixture.manifest()
        val signature = fixture.sign(data)
        assertNull(Release.open(data, UpdateFixture().sign(data), fixture.source))
        assertNull(Release.open(fixture.manifest { put("versionCode", 602) }, signature, fixture.source))
        for (broken in listOf(ByteArray(0), ByteArray(64), ByteArray(64) { -1 }, signature.copyOf(63), signature + 0))
            assertNull(Release.open(data, broken, fixture.source))
    }

    @Test fun refusesTheListOfAnotherProductWithTheSameKey() {
        val windows = """{"version":"0.7.0","notes":"바뀐 점","files":{"windows-x64-setup":{"url":"https://github.com/pepe6500/optiremote/releases/download/v0.7.0/OptiRemote-0.7.0-windows-x64-setup.exe","sha256":"${"a".repeat(64)}","size":10}}}""".toByteArray()
        assertNull(Release.open(windows, fixture.sign(windows), fixture.source))
        assertNull(fixture.open { put("product", "optiremote-windows") })
        assertNull(fixture.open { remove("product") })
    }

    @Test fun refusesAddressesOutsideOurReleases() {
        val name = "android-v0.6.1/OptiRemote-0.6.1-android.apk"
        for (url in listOf(
            "http://github.com/pepe6500/optiremote/releases/download/$name",
            "https://github.com/someone/optiremote/releases/download/$name",
            "https://github.com.example.org/pepe6500/optiremote/releases/download/$name",
            "https://github.com/pepe6500/optiremote/releases/download/",
            "https://github.com/pepe6500/optiremote/releases/download/../../../other/$name",
            "https://github.com/pepe6500/optiremote/releases/download/$name?x=1",
            "https://github.com/pepe6500/optiremote/releases/download/$name\n",
        )) assertNull(url, fixture.open { put("url", url) })
    }

    @Test fun refusesABrokenList() {
        for ((name, value) in listOf(
            "version" to "0.6", "version" to "0.6.1-beta", "versionCode" to 0, "size" to 0, "size" to 65L * 1024 * 1024,
            "sha256" to "A".repeat(64), "sha256" to "a".repeat(63), "notes" to "가".repeat(1001), "minSdk" to JSONObject.NULL,
        )) assertNull("$name=$value", fixture.open { put(name, value) })
        for (data in listOf("", "[]", "null", "{")) data.toByteArray().let { assertNull(Release.open(it, fixture.sign(it), fixture.source)) }
    }

    @Test fun neverGoesBackToAnOldVersion() {
        val release = fixture.open()!!
        assertTrue(release.suits(installed = 600, sdk = 36))
        assertFalse(release.suits(installed = 601, sdk = 36))
        assertFalse(release.suits(installed = 10000, sdk = 36))
    }

    @Test fun skipsAVersionThatDoesNotRunOnThisPhone() {
        val release = fixture.open { put("minSdk", 29) }!!
        assertFalse(release.suits(installed = 600, sdk = 28))
        assertTrue(release.suits(installed = 600, sdk = 29))
    }

    @Test fun installsOnlyTheSameAppWithTheSameSigner() {
        val release = fixture.open()!!
        val app = "io.github.pepe6500.optiremote"
        val installed = ApkIdentity(app, 600, setOf("ours"))
        fun updates(name: String = app, code: Long = 601, signers: Set<String> = setOf("ours"), of: ApkIdentity = installed) =
            ApkIdentity(name, code, signers).updates(of, release)
        assertTrue(updates())
        assertFalse(updates(name = "io.github.someone.else"))
        assertFalse(updates(code = 602))
        assertFalse(updates(signers = setOf("theirs")))
        assertFalse(updates(signers = setOf("ours", "theirs")))
        assertFalse(updates(signers = emptySet(), of = ApkIdentity(app, 600, emptySet())))
        assertFalse(updates(of = ApkIdentity(app, 601, setOf("ours"))))
    }
}
