package io.github.pepe6500.optiremote

import java.io.IOException
import java.net.ConnectException
import java.net.HttpURLConnection
import java.net.InetSocketAddress
import java.net.NoRouteToHostException
import java.net.Proxy
import java.net.Socket
import java.net.SocketTimeoutException
import java.net.URL
import java.net.UnknownHostException

sealed interface Login {
    /** 웹뷰에 그대로 넘겨줄 Set-Cookie 머리글. */
    class Ok(val cookies: List<String>) : Login
    class Limited(val seconds: Int) : Login
    data object WrongCode : Login
    data object NotOptiRemote : Login
    data object DirectOff : Login
    data object NoAnswer : Login
    data object Refused : Login
    data object UnknownName : Login
}

/**
 * 직접 연결에 코드로 로그인한다. 웹뷰를 열기 전에 앱이 직접 물어서, 틀린 것이 주소인지 코드인지 나눠 알려 준다.
 * 이미 설치된 0.4.0 호스트에도 있는 POST /api/auth만 쓴다.
 */
class HostClient(private val timeoutMs: Int = 6000) {
    fun login(address: Address, code: String): Login {
        require(address.allowed && AccessCode.valid(code))
        // 와이파이에 프록시가 설정되어 있어도 코드를 거기로 보내지 않는다.
        val connection = URL(address.origin + "/api/auth").openConnection(Proxy.NO_PROXY) as HttpURLConnection
        return try {
            connection.connectTimeout = timeoutMs
            connection.readTimeout = timeoutMs
            connection.instanceFollowRedirects = false
            connection.useCaches = false
            connection.requestMethod = "POST"
            connection.doOutput = true
            connection.setRequestProperty("Origin", address.origin)
            connection.setRequestProperty("Content-Type", "application/json")
            connection.setRequestProperty("Connection", "close")
            connection.outputStream.use { it.write("""{"token":"$code"}""".toByteArray()) }
            read(connection)
        } catch (e: IOException) {
            reason(e, address)
        } finally {
            connection.disconnect()
        }
    }

    private fun read(connection: HttpURLConnection): Login = when (connection.responseCode) {
        200 -> connection.headerFields.entries
            .filter { it.key.equals("Set-Cookie", ignoreCase = true) }.flatMap { it.value }
            .filter { it.startsWith("$COOKIE=") }
            .let { if (it.isEmpty()) Login.NotOptiRemote else Login.Ok(it) }
        401 -> if (body(connection).contains("authRequired")) Login.WrongCode else Login.NotOptiRemote
        403 -> Login.DirectOff
        429 -> Login.Limited(connection.getHeaderFieldInt("Retry-After", 60).coerceIn(1, 60))
        else -> Login.NotOptiRemote
    }

    private fun body(connection: HttpURLConnection): String {
        val buffer = ByteArray(1024)
        var length = 0
        connection.errorStream?.use { stream ->
            while (length < buffer.size) {
                val read = stream.read(buffer, length, buffer.size - length)
                if (read < 0) break
                length += read
            }
        }
        return String(buffer, 0, length)
    }

    private fun reason(error: IOException, address: Address): Login = when (error) {
        is UnknownHostException -> Login.UnknownName
        is ConnectException -> if (refused(address)) Login.Refused else Login.NoAnswer
        is SocketTimeoutException, is NoRouteToHostException -> Login.NoAnswer
        else -> Login.NotOptiRemote
    }

    // 안드로이드의 HttpURLConnection은 PC가 거절한 것과 PC가 없는 것을 같은 글로 알린다. 소켓으로 한 번 더 두드리면 나뉜다.
    private fun refused(address: Address) = try {
        Socket().use { it.connect(InetSocketAddress(address.host, address.port), 3000) }
        false
    } catch (e: IOException) {
        e.message.orEmpty().contains("refused", ignoreCase = true)
    }

    private companion object {
        const val COOKIE = "tr_direct"
    }
}
