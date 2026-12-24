package io.github.pepe6500.optiremote

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class RecentHostsTest {
    private fun at(text: String) = Address.parse(text)!!

    @Test fun keepsTheLatestFirstAndEachAddressOnce() {
        val hosts = RecentHosts().remember(at("192.168.0.2"), "First", 100).remember(at("desk.example.ts.net"), "Desk", 200)
            .remember(at("http://192.168.0.2:7444"), "Renamed", 300)
        assertEquals(listOf("Renamed", "Desk"), hosts.list.map { it.name })
        assertEquals(300L, hosts.list[0].connectedAt)
    }

    @Test fun keepsEight() {
        val hosts = (1..12).fold(RecentHosts()) { all, i -> all.remember(at("host$i"), "PC $i", i.toLong()) }
        assertEquals((12 downTo 5).map { "host$it" }, hosts.list.map { it.address.host })
    }

    @Test fun forgetsOnlyTheOneThatWasChosen() {
        val hosts = RecentHosts().remember(at("a"), "A", 1).remember(at("b"), "B", 2).remember(at("a:8000"), "A2", 3)
        assertEquals(listOf("A2", "B"), hosts.forget(at("a")).list.map { it.name })
        assertEquals(3, hosts.forget(at("c")).list.size)
    }

    /** 같은 컴퓨터의 포트를 잘못 넣어 실패했을 때 원래 로그인까지 지워지면 안 된다. */
    @Test fun anotherPortOfTheSamePcSharesItsCookies() {
        val hosts = RecentHosts().remember(at("192.168.0.2"), "A", 1)
        assertTrue(hosts.usesCookiesOf(at("192.168.0.2:8000")))
        assertTrue(hosts.usesCookiesOf(at("https://192.168.0.2")))
        assertFalse(hosts.usesCookiesOf(at("192.168.0.20")))
        assertFalse(hosts.forget(at("192.168.0.2")).usesCookiesOf(at("192.168.0.2")))
    }

    @Test fun readsBackWhatItSaves() {
        val hosts = RecentHosts().remember(at("192.168.0.2"), "거실 \"PC\"", 1).remember(at("desk.example.ts.net"), "Desk", 2)
        assertEquals(hosts.list, RecentHosts.fromJson(hosts.toJson()).list)
    }

    @Test fun survivesABrokenFile() {
        for (bad in listOf(null, "", "{", "3", "{}", "[3,null,{}]")) assertTrue(RecentHosts.fromJson(bad).list.isEmpty())
        val mixed = """[3,{"name":"no address"},{"address":"not an address"},{"address":"http://192.168.0.2:7444","name":"A"},
            {"address":"192.168.0.2","name":"twice"},{"address":"http://8.8.8.8:7444","name":"public"},{"address":"desk"}]"""
        assertEquals(listOf("192.168.0.2", "desk"), RecentHosts.fromJson(mixed).list.map { it.address.host })
    }

    @Test fun takesTheNameFromTheTitleOfTheConnectedPage() {
        assertEquals("DESK", RecentHosts.nameFromTitle("DESK · OptiRemote"))
        assertEquals("DESK", RecentHosts.nameFromTitle("DESK · Monitor 2 · OptiRemote"))
        for (notYet in listOf(null, "", "OptiRemote", "http://192.168.0.7:7444/", "about:blank"))
            assertNull(notYet, RecentHosts.nameFromTitle(notYet))
        val name = RecentHosts.nameFromTitle("A\u202E\n\u0007B" + "가".repeat(100) + " · OptiRemote")!!
        assertEquals("AB" + "가".repeat(62), name)
    }
}
