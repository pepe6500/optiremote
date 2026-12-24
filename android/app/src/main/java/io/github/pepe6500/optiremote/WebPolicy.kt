package io.github.pepe6500.optiremote

/** 웹뷰가 어디까지 갈 수 있는지 정한다. */
object WebPolicy {
    enum class Move { STAY, BROWSER, BLOCK }

    /**
     * 웹뷰가 넘겨주는 주소는 크로미움이 이미 정리한 모양이라, 앞부분이 글자 그대로 같으면 스킴·호스트·포트가 같다.
     * 뒤에 /가 있어야 하므로 http://host:7444@evil/ 이나 http://host:74440/ 은 걸리지 않는다.
     */
    fun sameOrigin(url: String, host: Address) = url == host.origin || url.startsWith(host.origin + "/")

    /** 다른 곳으로 가는 링크는 사람이 직접 눌렀을 때만 바깥 브라우저로 연다. */
    fun move(url: String, host: Address, mainFrame: Boolean, byUser: Boolean) = when {
        sameOrigin(url, host) -> Move.STAY
        mainFrame && byUser && (url.startsWith("https://") || url.startsWith("http://")) -> Move.BROWSER
        else -> Move.BLOCK
    }

    /** 고른 호스트가 아닌 곳에서 암호화 없이 내려받는 것을 막는다. */
    fun mayLoad(url: String, host: Address) = !url.startsWith("http://") || sameOrigin(url, host)
}
