package io.github.pepe6500.optiremote

import java.io.File
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

/** 업데이트 목록과 앱 파일을 받는다. 받지 못하거나 믿을 수 없으면 IOException을 던진다. */
class UpdateClient(private val source: UpdateSource, private val timeoutMs: Int = 15_000) {
    class Manifest(val bytes: ByteArray, val signature: ByteArray, val release: Release)

    fun manifest(): Manifest {
        // 두 파일을 받는 사이에 새 버전이 올라올 수 있어서 한 번 더 해 본다.
        repeat(2) {
            val bytes = fetch(source.manifest)
            val signature = fetch(source.signature)
            Release.open(bytes, signature, source)?.let { return Manifest(bytes, signature, it) }
        }
        throw IOException("The update list is not signed for this app")
    }

    /** [cancelled]가 true가 되면 그만두고 IOException을 던진다. 끝까지 받아 크기와 해시가 맞은 파일만 남는다. */
    fun download(release: Release, to: File, cancelled: () -> Boolean) {
        val part = File(to.path + ".part")
        try {
            open(release.url) { input -> part.outputStream().use { input.copyChecked(release, it, cancelled) } }
            if (!part.renameTo(to)) throw IOException("Cannot keep the file")
        } finally {
            part.delete()
        }
    }

    private fun fetch(url: String): ByteArray = open(url) { input ->
        val buffer = ByteArray(Release.MAX_MANIFEST + 1)
        var length = 0
        while (length < buffer.size) {
            val read = input.read(buffer, length, buffer.size - length)
            if (read < 0) break
            length += read
        }
        if (length == buffer.size) throw IOException("Too long")
        buffer.copyOf(length)
    }

    private fun <T> open(url: String, read: (InputStream) -> T): T {
        val connection = URL(url).openConnection() as HttpURLConnection
        try {
            connection.connectTimeout = timeoutMs
            connection.readTimeout = timeoutMs
            connection.useCaches = false
            // 정하지 않으면 안드로이드 버전과 휴대폰 모델이 들어간다.
            connection.setRequestProperty("User-Agent", "OptiRemote-Updater")
            connection.setRequestProperty("Accept-Encoding", "identity")
            connection.setRequestProperty("Cache-Control", "no-cache")
            if (connection.responseCode != 200) throw IOException("HTTP ${connection.responseCode}")
            return connection.inputStream.use(read)
        } finally {
            connection.disconnect()
        }
    }
}

/** 크기와 해시가 [release]와 같은지 보면서 옮긴다. 다르면 IOException을 던진다. */
fun InputStream.copyChecked(release: Release, to: OutputStream, cancelled: () -> Boolean = { false }) {
    val digest = MessageDigest.getInstance("SHA-256")
    val buffer = ByteArray(64 * 1024)
    var size = 0L
    while (true) {
        if (cancelled()) throw IOException("Cancelled")
        val read = read(buffer)
        if (read < 0) break
        size += read
        if (size > release.size) break
        digest.update(buffer, 0, read)
        to.write(buffer, 0, read)
    }
    if (size != release.size || digest.digest().toHexString() != release.sha256) throw IOException("The file is damaged")
}
