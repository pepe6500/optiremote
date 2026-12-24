package io.github.pepe6500.optiremote

import com.sun.net.httpserver.HttpExchange
import com.sun.net.httpserver.HttpServer
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.IOException
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import kotlin.concurrent.thread

class HostClientTest {
    private val loopback = InetAddress.getByName("127.0.0.1")
    private val server = HttpServer.create(InetSocketAddress(loopback, 0), 0).apply { start() }
    private val address = Address.parse("http://127.0.0.1:${server.address.port}")!!
    private val client = HostClient(timeoutMs = 1000)

    @After fun stop() = server.stop(0)

    private fun answer(status: Int, body: String, vararg headers: Pair<String, String>, seen: (HttpExchange, String) -> Unit = { _, _ -> }) {
        server.createContext("/") { exchange ->
            seen(exchange, exchange.requestBody.readBytes().decodeToString())
            headers.forEach { (name, value) -> exchange.responseHeaders.add(name, value) }
            exchange.sendResponseHeaders(status, body.toByteArray().size.toLong())
            exchange.responseBody.use { it.write(body.toByteArray()) }
        }
    }

    @Test fun signsInAndHandsOverTheCookie() {
        var request = ""
        val cookie = "tr_direct=ABC123; HttpOnly; SameSite=Lax; Path=/; Max-Age=31536000"
        answer(200, """{"ok":true}""", "Set-Cookie" to cookie, "Set-Cookie" to "other=1") { exchange, body ->
            request = "${exchange.requestMethod} ${exchange.requestURI} ${exchange.requestHeaders.getFirst("Origin")} $body"
        }
        assertEquals(listOf(cookie), (client.login(address, "ABC123") as Login.Ok).cookies)
        assertEquals("""POST /api/auth ${address.origin} {"token":"ABC123"}""", request)
    }

    @Test fun tellsAWrongCodeFromAnotherProgram() {
        answer(401, """{"error":"Incorrect passcode.","authRequired":true}""")
        assertEquals(Login.WrongCode, client.login(address, "ABC123"))
    }

    @Test fun anotherProgramOnThatPort() {
        answer(401, "Unauthorized")
        assertEquals(Login.NotOptiRemote, client.login(address, "ABC123"))
    }

    @Test fun doesNotFollowARedirect() {
        var requests = 0
        answer(302, "", "Location" to "/elsewhere") { _, _ -> requests++ }
        assertEquals(Login.NotOptiRemote, client.login(address, "ABC123"))
        assertEquals(1, requests)
    }

    @Test fun successWithoutACookieIsNotASuccess() {
        answer(200, "<html>hello</html>")
        assertEquals(Login.NotOptiRemote, client.login(address, "ABC123"))
    }

    @Test fun saysHowLongToWait() {
        answer(429, "{}", "Retry-After" to "42")
        assertEquals(42, (client.login(address, "ABC123") as Login.Limited).seconds)
    }

    @Test fun directConnectionTurnedOff() {
        answer(403, """{"error":"Direct Network is disabled."}""")
        assertEquals(Login.DirectOff, client.login(address, "ABC123"))
    }

    @Test fun nobodyListens() {
        val port = ServerSocket(0, 1, loopback).use { it.localPort }
        assertEquals(Login.Refused, client.login(Address.parse("http://127.0.0.1:$port")!!, "ABC123"))
    }

    @Test fun nobodyAnswers() {
        ServerSocket(0, 1, loopback).use { silent ->
            val started = System.nanoTime()
            assertEquals(Login.NoAnswer, client.login(Address.parse("http://127.0.0.1:${silent.localPort}")!!, "ABC123"))
            assertTrue((System.nanoTime() - started) / 1_000_000 < 5000)
        }
    }

    @Test fun somethingThatDoesNotSpeakHttp() {
        ServerSocket(0, 1, loopback).use { other ->
            thread(isDaemon = true) {
                try { while (true) other.accept().use { it.getOutputStream().write("SSH-2.0-x\r\n\r\n".toByteArray()) } }
                catch (_: IOException) {} // 시험이 끝나 소켓이 닫혔다.
            }
            assertEquals(Login.NotOptiRemote, client.login(Address.parse("http://127.0.0.1:${other.localPort}")!!, "ABC123"))
        }
    }

    @Test(expected = IllegalArgumentException::class) fun neverSendsACodeToAPublicAddress() {
        client.login(Address.parse("http://8.8.8.8:7444")!!, "ABC123")
    }
}
