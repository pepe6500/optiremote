package io.github.pepe6500.optiremote

import com.sun.net.httpserver.Headers
import com.sun.net.httpserver.HttpServer
import org.junit.After
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Rule
import org.junit.Test
import org.junit.rules.TemporaryFolder
import java.io.File
import java.io.IOException
import java.net.InetAddress
import java.net.InetSocketAddress

class UpdateClientTest {
    @get:Rule val folder = TemporaryFolder()
    private val server = HttpServer.create(InetSocketAddress(InetAddress.getByName("127.0.0.1"), 0), 0).apply { start() }
    private val fixture = UpdateFixture("http://127.0.0.1:${server.address.port}/releases/download/")
    private val client = UpdateClient(fixture.source, timeoutMs = 1000)
    private val requests = mutableListOf<Pair<String, Headers>>()
    private val target get() = File(folder.root, "601.apk")

    @After fun stop() = server.stop(0)

    /** 요청할 때마다 [answers]의 다음 것을 주고, 마지막 것은 계속 준다. */
    private fun serve(path: String, vararg answers: ByteArray) {
        var turn = 0
        server.createContext("/releases/download/$path") { exchange ->
            requests += "${exchange.requestMethod} ${exchange.requestURI}" to exchange.requestHeaders
            val body = answers[minOf(turn++, answers.lastIndex)]
            exchange.sendResponseHeaders(200, body.size.toLong())
            exchange.responseBody.use { it.write(body) }
        }
    }

    private fun serveList(vararg manifests: ByteArray, signatures: List<ByteArray> = manifests.map(fixture::sign)) {
        serve("android-latest/android-update.json.sig", *signatures.toTypedArray())
        serve("android-latest/android-update.json", *manifests)
    }

    private fun download(served: ByteArray, cancelled: () -> Boolean = { false }) {
        serve("android-v0.6.1/", served)
        client.download(fixture.open()!!, target, cancelled)
    }

    @Test fun readsTheListWithoutTellingAnythingAboutThePhone() {
        serveList(fixture.manifest())
        assertEquals("0.6.1", client.manifest().release.version)
        assertEquals(
            listOf("GET /releases/download/android-latest/android-update.json", "GET /releases/download/android-latest/android-update.json.sig"),
            requests.map { it.first })
        for ((_, headers) in requests) {
            assertEquals("OptiRemote-Updater", headers.getFirst("User-Agent"))
            assertEquals(emptySet<String>(), headers.keys - setOf("Accept", "Accept-encoding", "Cache-control", "Connection", "Host", "Pragma", "User-agent"))
        }
    }

    @Test fun asksAgainWhenANewListCameOutInBetween() {
        val new = fixture.manifest()
        serveList(fixture.manifest { put("versionCode", 600) }, new, signatures = listOf(fixture.sign(new)))
        assertEquals(601L, client.manifest().release.versionCode)
    }

    @Test fun refusesAListItCannotTrust() {
        serveList(fixture.manifest(), signatures = listOf(ByteArray(64)))
        assertThrows(IOException::class.java) { client.manifest() }
        assertEquals(4, requests.size)
    }

    @Test fun refusesAListThatIsTooLong() {
        serveList(ByteArray(Release.MAX_MANIFEST + 1))
        assertThrows(IOException::class.java) { client.manifest() }
    }

    @Test fun reportsAMissingList() {
        assertThrows(IOException::class.java) { client.manifest() }
    }

    @Test fun keepsAFileThatMatches() {
        download(fixture.apk)
        assertArrayEquals(fixture.apk, target.readBytes())
        assertEquals(listOf(target.name), folder.root.list()!!.toList())
    }

    @Test fun keepsNothingOfADamagedFile() {
        for (bad in listOf(fixture.apk.copyOf(1000), fixture.apk + 1, fixture.apk.copyOf().also { it[500]++ })) {
            assertThrows(IOException::class.java) { download(bad) }
            assertTrue(folder.root.list()!!.isEmpty())
            server.removeContext("/releases/download/android-v0.6.1/")
        }
    }

    @Test fun stopsWhenTheScreenIsLeft() {
        var asked = 0
        assertThrows(IOException::class.java) { download(fixture.apk) { ++asked > 1 } }
        assertTrue(folder.root.list()!!.isEmpty())
    }
}
