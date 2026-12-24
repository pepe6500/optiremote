package io.github.pepe6500.optiremote

import org.json.JSONArray
import org.json.JSONException
import org.json.JSONObject

data class RecentHost(val address: Address, val name: String, val connectedAt: Long)

/** 접속에 성공한 PC의 목록. 최근 것이 앞에 온다. 비밀번호와 코드는 여기에 없다. */
class RecentHosts(val list: List<RecentHost> = emptyList()) {
    fun remember(address: Address, name: String, now: Long) =
        RecentHosts((listOf(RecentHost(address, shownName(name), now)) + forget(address).list).take(MAX))

    fun forget(address: Address) = RecentHosts(list.filter { it.address != address })

    /** 쿠키는 포트와 스킴을 가리지 않고 컴퓨터마다 하나다. 같은 컴퓨터가 목록에 있으면 그 쿠키는 아직 쓰인다. */
    fun usesCookiesOf(address: Address) = list.any { it.address.host == address.host }

    fun toJson(): String = JSONArray(list.map {
        JSONObject().put("name", it.name).put("address", it.address.full).put("connectedAt", it.connectedAt)
    }).toString()

    companion object {
        const val MAX = 8
        private const val MAX_NAME = 64
        private const val SEPARATOR = " · "

        fun fromJson(text: String?): RecentHosts {
            val array = try { JSONArray(text ?: "[]") } catch (_: JSONException) { JSONArray() }
            val hosts = (0 until array.length()).mapNotNull { i ->
                val entry = array.optJSONObject(i) ?: return@mapNotNull null
                val address = Address.parse(entry.optString("address"))?.takeIf { it.allowed } ?: return@mapNotNull null
                RecentHost(address, shownName(entry.optString("name")), entry.optLong("connectedAt"))
            }
            return RecentHosts(hosts.distinctBy { it.address }.take(MAX))
        }

        /**
         * 접속 페이지는 로그인이 끝나고 화면을 고른 뒤에만 제목을 "PC 이름 · OptiRemote"나
         * "PC 이름 · 모니터 이름 · OptiRemote"로 바꾼다. 그 제목에서 PC 이름을 꺼내고, 아직이면 null이다.
         */
        fun nameFromTitle(title: String?): String? =
            title?.takeIf { SEPARATOR in it }?.let { shownName(it.substringBefore(SEPARATOR)) }

        /** 이름은 호스트가 보낸 글자라서 알맞은 길이의 한 줄로 줄인다. */
        private fun shownName(name: String): String {
            val line = name.filterNot { it.isISOControl() || it in '\u200b'..'\u200f' || it in '\u2028'..'\u202e' }.trim()
            val end = if (line.length > MAX_NAME && line[MAX_NAME - 1].isHighSurrogate()) MAX_NAME - 1 else MAX_NAME
            return line.take(end)
        }
    }
}
