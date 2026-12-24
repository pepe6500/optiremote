package io.github.pepe6500.optiremote

/**
 * 호스트의 주소. 직접 연결은 암호화 없는 HTTP(기본 포트 7444), Tailscale은 HTTPS(기본 포트 7443)다.
 * 해석 규칙은 윈도우 접속 프로그램의 viewer/core/Address.cpp와 같아야 한다.
 */
data class Address(val https: Boolean, val host: String, val port: Int) {
    private val scheme get() = if (https) "https://" else "http://"

    /** Host, Origin 머리글에 쓰는 모양. 스킴의 기본 포트는 적지 않는다. */
    val authority get() = if (port == (if (https) 443 else 80)) host else "$host:$port"
    val origin get() = scheme + authority

    /** 저장할 때 쓰는 모양. 다시 읽어도 같은 주소가 되도록 포트를 늘 적는다. */
    val full get() = "$scheme$host:$port"

    /** 화면에 보여 주는 모양. 다시 읽었을 때 같은 주소가 되는 가장 짧은 글자다. */
    val brief get() = listOf(host, "$host:$port").firstOrNull { parse(it) == this } ?: full

    /** 암호화하지 않고 접속해도 되는 주소인지. HTTPS는 늘 된다. */
    val allowed get() = https || staysLocal(host)

    companion object {
        private const val DIRECT_PORT = 7444
        private const val TAILSCALE_PORT = 7443

        fun parse(text: String): Address? {
            // 로캘과 유니코드의 영향을 받지 않게 ASCII 글자만 소문자로 바꾼다.
            var s = text.trim { it == ' ' || it in '\t'..'\r' }
                .map { if (it in 'A'..'Z') it + ('a' - 'A') else it }.joinToString("")
            val scheme = listOf("https://", "http://").firstOrNull { s.startsWith(it) }
            s = s.removePrefix(scheme ?: "").substringBefore('/').substringBefore('?').substringBefore('#')

            var port = 0
            val colon = s.indexOf(':')
            if (colon >= 0) {
                val digits = s.substring(colon + 1)
                if (digits.length !in 1..5 || digits.any { it !in '0'..'9' }) return null
                port = digits.toInt()
                if (port !in 1..65535) return null
                s = s.substring(0, colon)
            }
            if (s.isEmpty() || s[0] == '.' || s[0] == '-') return null
            if (s.any { it !in 'a'..'z' && it !in '0'..'9' && it != '.' && it != '-' }) return null

            val internetName = ipv4(s) == null && '.' in s && !s.endsWith(".local")
            val https = scheme == "https://" || (scheme == null && internetName)
            if (port == 0) port = when {
                scheme == null && s.endsWith(".ts.net") -> TAILSCALE_PORT
                https -> 443
                scheme != null && internetName -> 80
                else -> DIRECT_PORT
            }
            return Address(https, s, port)
        }

        /** 192.168.0.300이나 192.168.05처럼 IP 주소를 쓰려다 틀린 글자인지. 규칙대로 읽으면 인터넷 이름이 된다. */
        fun looksLikeBrokenIp(host: String) = ipv4(host) == null && '.' in host && host.all { it in '0'..'9' || it == '.' }

        private fun ipv4(s: String): List<Int>? {
            val parts = s.split('.')
            if (parts.size != 4) return null
            return parts.map { part ->
                if (part.isEmpty() || part.any { it !in '0'..'9' }) return null
                part.trimStart('0').ifEmpty { "0" }.takeIf { it.length <= 3 }?.toInt()?.takeIf { it <= 255 } ?: return null
            }
        }

        private fun staysLocal(host: String): Boolean {
            val ip = ipv4(host)
            if (ip != null) {
                // 웹뷰는 010을 8진수로 읽는다. 여기서 본 주소와 실제로 가는 주소가 달라지는 글자는 받지 않는다.
                if (ip.joinToString(".") != host) return false
                val (a, b) = ip
                return a == 10 || a == 127 || (a == 172 && b in 16..31) || (a == 192 && b == 168) ||
                    (a == 169 && b == 254) ||
                    (a == 100 && b in 64..127) // Tailscale이 기기에 주는 주소. 호스트의 LAN / VPN 탭에도 나온다.
            }
            // 웹뷰는 134744072나 0x8080808 같은 이름도 IP 주소로 읽는다.
            val last = host.trimEnd('.').substringAfterLast('.')
            if (last.all { it in '0'..'9' } || last.startsWith("0x")) return false
            return host.endsWith(".local") || '.' !in host
        }
    }
}
