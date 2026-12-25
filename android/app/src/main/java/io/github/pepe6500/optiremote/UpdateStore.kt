package io.github.pepe6500.optiremote

import java.io.File
import java.io.IOException

/** 받아 둔 업데이트. 앱만 읽고 쓰는 폴더에 새 버전 하나만 두고, 쓸모가 없어지면 지운다. */
class UpdateStore(private val folder: File, private val source: UpdateSource) {
    private val manifest = File(folder, "android-update.json")
    private val signature = File(folder, "android-update.json.sig")

    fun apk(release: Release) = File(folder, "${release.versionCode}.apk")

    fun holds(release: Release) = apk(release).length() == release.size

    /** 앱을 다시 켰을 때도 서명부터 확인한다. */
    fun release(): Release? = try {
        Release.open(manifest.readBytes(), signature.readBytes(), source)
    } catch (_: IOException) {
        null
    }

    fun save(found: UpdateClient.Manifest) {
        if (release() == found.release) return
        clear()
        folder.mkdirs()
        manifest.writeBytes(found.bytes)
        signature.writeBytes(found.signature)
    }

    fun clear() {
        folder.deleteRecursively()
    }

    companion object {
        const val CHECK_EVERY = 6 * 60 * 60 * 1000L
        const val RETRY_AFTER = 30 * 60 * 1000L

        /** 휴대폰의 시계를 뒤로 돌렸으면 다음 확인이 너무 멀어진다. 그때는 바로 확인한다. */
        fun due(now: Long, next: Long) = now >= next || next - now > CHECK_EVERY
    }
}
