package io.github.pepe6500.optiremote

/** 직접 연결의 접속 코드. 헷갈리는 글자(I, L, O, U)를 뺀 숫자와 영문 6글자다. */
object AccessCode {
    private const val LETTERS = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"
    private const val LENGTH = 6

    /** 사람이 친 글자를 호스트와 같은 방식으로 다듬는다. 코드가 될 수 없으면 null이다. */
    fun parse(typed: String): String? {
        val code = typed.filterNot { it == ' ' || it == '-' || it == '\t' || it == '\r' || it == '\n' }.map {
            when (val c = if (it in 'a'..'z') it - ('a' - 'A') else it) {
                'O' -> '0'
                'I', 'L' -> '1'
                else -> c
            }
        }.joinToString("")
        return code.takeIf(::valid)
    }

    fun valid(code: String) = code.length == LENGTH && code.all { it in LETTERS }
}

/** PC 창에 나오는 QR 코드의 내용. HTTP://192.168.0.7:7444/T/ABC123 모양이다. */
data class QrLink(val address: Address, val code: String) {
    // 주소와 코드가 글자로 남으면 로그나 오류 보고에 섞여 나갈 수 있다.
    override fun toString() = "QrLink"

    companion object {
        private val SHAPE = Regex("(HTTP://[0-9.]{7,15}:[0-9]{1,5})/T/([0-9A-Z]{6})")

        fun parse(text: String): QrLink? {
            // 호스트는 QR을 작게 만들려고 모두 대문자로 적는다. 같은 주소를 소문자로 적은 것도 받는다.
            val upper = text.map { if (it in 'a'..'z') it - ('a' - 'A') else it }.joinToString("")
            val (link, code) = SHAPE.matchEntire(upper)?.destructured ?: return null
            val address = Address.parse(link)?.takeIf { it.allowed && !Address.looksLikeBrokenIp(it.host) } ?: return null
            return if (AccessCode.valid(code)) QrLink(address, code) else null
        }
    }
}
