package io.github.pepe6500.optiremote

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AddressTest {
    private fun origin(text: String) = Address.parse(text)?.origin

    // 이 표와 아래 표는 viewer/tests/test_viewer_core.cpp의 addresses, addressesReadBack과 같다.
    @Test fun readsWhatAPersonTypes() {
        assertEquals("http://192.168.0.7:7444", origin("192.168.0.7"))
        assertEquals("http://192.168.0.7:8080", origin(" 192.168.0.7:8080 "))
        assertEquals("http://192.168.0.7:7444", origin("http://192.168.0.7:7444/#code=123456"))
        assertEquals("http://desk:7444", origin("desk"))
        assertEquals("http://desk.local:7444", origin("Desk.local"))
        assertEquals("https://desk.tail1234.ts.net:7443", origin("desk.tail1234.ts.net"))
        assertEquals("https://desk.tail1234.ts.net:7443", origin("Desk.tail1234.ts.net/"))
        assertEquals("https://desk.tail1234.ts.net:8443", origin("desk.tail1234.ts.net:8443"))
        assertEquals("https://desk.example.com", origin("desk.example.com"))
        assertEquals("https://desk.tail1234.ts.net", origin("https://Desk.tail1234.ts.net/x?y"))
        assertEquals("https://desk.tail1234.ts.net:8443", origin("https://desk.tail1234.ts.net:8443"))
        assertEquals("http://127.0.0.1:50123", origin("http://127.0.0.1:50123"))
        for (bad in listOf("", "  ", "https://", "a b", "host:", "host:0", "host:99999", "host:12x", "a@b", "ftp://x", "-x", "x\ny"))
            assertNull(bad, Address.parse(bad))
    }

    @Test fun readsBackWhatItWrites() {
        for ((typed, full, brief) in listOf(
            Triple("192.0.2.7", "http://192.0.2.7:7444", "192.0.2.7"),
            Triple("http://192.0.2.7:80", "http://192.0.2.7:80", "192.0.2.7:80"),
            Triple("192.0.2.7:8000", "http://192.0.2.7:8000", "192.0.2.7:8000"),
            Triple("https://192.0.2.7", "https://192.0.2.7:443", "https://192.0.2.7:443"),
            Triple("Desk", "http://desk:7444", "desk"),
            Triple("desk.example.ts.net", "https://desk.example.ts.net:7443", "desk.example.ts.net"),
            Triple("https://desk.example.ts.net", "https://desk.example.ts.net:443", "desk.example.ts.net:443"),
            Triple("http://desk.example.com", "http://desk.example.com:80", "http://desk.example.com:80"),
        )) {
            val address = Address.parse(typed)!!
            assertEquals(full, address.full)
            assertEquals(brief, address.brief)
            assertEquals(address, Address.parse(address.full))
            assertEquals(address, Address.parse(address.brief))
        }
    }

    @Test fun refusesCharactersThatOnlyLookLikeAscii() {
        for (bad in listOf("des\u212A", "192。168。0。7", "192.168.0.7:７444", "컴퓨터", "192,168,0,7", "user:pw@host", "[::1]"))
            assertNull(bad, Address.parse(bad))
    }

    @Test fun plainHttpStaysOnTheLocalNetwork() {
        for (ok in listOf("10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.0.7:8000", "169.254.3.4", "127.0.0.1", "100.64.0.1",
            "100.127.0.1", "desk", "desk.local", "http://desk", "localhost"))
            assertTrue(ok, Address.parse(ok)!!.allowed)
        for (bad in listOf("8.8.8.8", "172.15.0.1", "172.32.0.1", "192.169.0.1", "169.255.0.1", "100.63.0.1", "100.128.0.1", "0.0.0.0",
            "http://desk.example.com", "http://desk.tail1234.ts.net:7443", "http://desk.local.example.com", "http://desk.local."))
            assertFalse(bad, Address.parse(bad)!!.allowed)
        assertTrue(Address.parse("https://8.8.8.8")!!.allowed)
        assertTrue(Address.parse("desk.example.com")!!.allowed)
    }

    @Test fun plainHttpRefusesNamesThatTheWebViewReadsAsAnotherIp() {
        // 010.0.0.1은 크로미움에서 8.0.0.1이고, 134744072와 0x8080808은 8.8.8.8이다.
        for (bad in listOf("010.0.0.1", "192.168.0.07", "134744072", "0x8080808", "http://10.1", "http://10.0.0.0x1", "http://10.0.0.1."))
            assertFalse(bad, Address.parse(bad)!!.allowed)
    }

    @Test fun noticesAMistypedIp() {
        for (broken in listOf("192.168.0.300", "192.168.05", "192.168.0.5.7444", "192.168..5", "1.2.3."))
            assertTrue(broken, Address.looksLikeBrokenIp(Address.parse(broken)!!.host))
        for (fine in listOf("192.168.0.30", "desk", "desk.local", "desk.tail1234.ts.net", "12345"))
            assertFalse(fine, Address.looksLikeBrokenIp(Address.parse(fine)!!.host))
    }
}
