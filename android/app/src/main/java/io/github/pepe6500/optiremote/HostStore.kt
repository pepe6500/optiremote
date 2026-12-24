package io.github.pepe6500.optiremote

import android.content.Context
import android.webkit.CookieManager
import androidx.core.content.edit

/**
 * 최근 접속 목록과 그 PC들의 로그인 쿠키. 목록에는 이름, 주소, 접속 시각만 있고, 로그인은 웹뷰가 가진 쿠키뿐이다.
 * 목록에 없는 PC의 쿠키는 남기지 않는다.
 */
class HostStore(context: Context) {
    private val file = context.getSharedPreferences("hosts", Context.MODE_PRIVATE)

    val hosts get() = RecentHosts.fromJson(file.getString(KEY, null))

    fun remember(address: Address, name: String) {
        val before = hosts
        save(before.remember(address, name, System.currentTimeMillis()))
        before.list.forEach { signOutIfUnknown(it.address) }
    }

    fun forget(address: Address) {
        save(hosts.forget(address))
        signOut(address)
    }

    /** 로그인만 되고 화면은 한 번도 보지 못한 PC는 목록에 없다. 사람이 지울 방법이 없는 쿠키를 남기지 않는다. */
    fun signOutIfUnknown(address: Address) {
        if (!hosts.usesCookiesOf(address)) signOut(address)
    }

    private fun save(hosts: RecentHosts) = file.edit { putString(KEY, hosts.toJson()) }

    companion object {
        private const val KEY = "list"

        fun signIn(address: Address, cookies: List<String>, done: () -> Unit) {
            val manager = CookieManager.getInstance()
            cookies.dropLast(1).forEach { manager.setCookie(address.origin, it) }
            manager.setCookie(address.origin, cookies.last()) { done() }
        }

        private fun signOut(address: Address) {
            val manager = CookieManager.getInstance()
            // 하나씩 지우는 기능이 없어서, 이름마다 이미 끝난 쿠키로 덮어쓴다.
            manager.getCookie(address.origin)?.split(';')?.map { it.substringBefore('=').trim() }?.forEach { name ->
                manager.setCookie(address.origin, "$name=; Max-Age=0; Path=/" + if (address.https) "; Secure" else "")
            }
            manager.flush()
        }
    }
}
