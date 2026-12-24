package io.github.pepe6500.optiremote

import io.github.pepe6500.optiremote.WebPolicy.Move
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class WebPolicyTest {
    private val direct = Address.parse("192.168.0.7")!!
    private val tailscale = Address.parse("desk.tail1234.ts.net")!!
    private val defaultPort = Address.parse("https://desk.tail1234.ts.net")!!

    private fun move(url: String, host: Address = direct, mainFrame: Boolean = true, byUser: Boolean = true) =
        WebPolicy.move(url, host, mainFrame, byUser)

    @Test fun staysOnTheChosenHost() {
        assertEquals(Move.STAY, move("http://192.168.0.7:7444/"))
        assertEquals(Move.STAY, move("http://192.168.0.7:7444/display/1?x#y", byUser = false))
        assertEquals(Move.STAY, move("https://desk.tail1234.ts.net:7443/display/1", tailscale))
        assertEquals(Move.STAY, move("https://desk.tail1234.ts.net/", defaultPort))
    }

    @Test fun anotherSchemeHostOrPortIsAnotherPlace() {
        for (url in listOf(
            "https://192.168.0.7:7444/", "http://192.168.0.7/", "http://192.168.0.7:7443/", "http://192.168.0.7:74440/",
            "http://192.168.0.70:7444/", "http://192.168.0.7:7444@evil.example/", "http://evil.example/http://192.168.0.7:7444/",
            "https://github.com/pepe6500/optiremote",
        )) {
            assertEquals(url, Move.BROWSER, move(url))
            assertEquals(url, Move.BLOCK, move(url, byUser = false))
            assertEquals(url, Move.BLOCK, move(url, mainFrame = false))
        }
        assertEquals(Move.BROWSER, move("http://desk.tail1234.ts.net:7443/", tailscale))
    }

    @Test fun neverOpensOtherSchemes() {
        for (url in listOf("intent://x#Intent;end", "file:///sdcard/x", "content://x/y", "javascript:alert(1)", "data:text/html,x",
            "tel:123", "market://details?id=x", "blob:http://192.168.0.7:7444/x", ""))
            assertEquals(url, Move.BLOCK, move(url))
    }

    @Test fun plainHttpLoadsOnlyFromTheChosenHost() {
        assertTrue(WebPolicy.mayLoad("http://192.168.0.7:7444/app.js", direct))
        assertFalse(WebPolicy.mayLoad("http://192.168.0.8:7444/app.js", direct))
        assertFalse(WebPolicy.mayLoad("http://desk.tail1234.ts.net:7443/app.js", tailscale))
        assertTrue(WebPolicy.mayLoad("https://desk.tail1234.ts.net:7443/app.js", tailscale))
    }
}
