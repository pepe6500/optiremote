package io.github.pepe6500.optiremote

import org.json.JSONException
import org.json.JSONObject
import java.math.BigInteger
import java.security.GeneralSecurityException
import java.security.KeyFactory
import java.security.Signature
import java.security.spec.X509EncodedKeySpec

/**
 * 믿는 업데이트의 출처. 키는 P-256 공개 키의 X와 Y를 이어 쓴 16진수 128글자다.
 * 목록과 앱 파일은 모두 [downloads]로 시작하는 주소에서만 받는다.
 */
class UpdateSource(val key: String, val downloads: String) {
    val manifest get() = "$downloads$TAG/$MANIFEST"
    val signature get() = "$manifest.sig"

    private companion object {
        /** 앱의 버전과 상관없이 늘 같은 자리. releases/latest는 윈도우 프로그램이 쓴다. */
        const val TAG = "android-latest"
        const val MANIFEST = "android-update.json"
    }
}

/** 배포된 앱 하나. 목록은 scripts/sign-update.ps1이 만들고, 윈도우와 같은 키로 서명한다. */
data class Release(
    val version: String,
    val versionCode: Long,
    val minSdk: Int,
    val size: Long,
    val sha256: String,
    val url: String,
    val notes: String,
) {
    companion object {
        /** 같은 키로 서명한 윈도우 목록을 앱이 받지 않게 한다. 윈도우 목록에는 이 이름이 없다. */
        const val PRODUCT = "optiremote-android"
        const val MAX_MANIFEST = 64 * 1024
        private const val MAX_SIZE = 64L * 1024 * 1024
        private const val MAX_NOTES = 1000

        /** 서명이 맞고 이 앱의 것일 때만 읽는다. 아니면 null이다. */
        fun open(manifest: ByteArray, signature: ByteArray, source: UpdateSource): Release? {
            if (!signed(manifest, signature, source.key)) return null
            return try {
                val json = JSONObject(manifest.decodeToString())
                Release(
                    version = json.getString("version"),
                    versionCode = json.getLong("versionCode"),
                    minSdk = json.getInt("minSdk"),
                    size = json.getLong("size"),
                    sha256 = json.getString("sha256"),
                    url = json.getString("url"),
                    notes = json.getString("notes"),
                ).takeIf { json.getString("product") == PRODUCT && it.valid(source) }
            } catch (_: JSONException) {
                null
            }
        }

        private fun signed(data: ByteArray, signature: ByteArray, key: String): Boolean = try {
            val spec = X509EncodedKeySpec((P256_PUBLIC_KEY + key).hexToByteArray())
            signature.size == 64 && Signature.getInstance("SHA256withECDSA").run {
                initVerify(KeyFactory.getInstance("EC").generatePublic(spec))
                update(data)
                verify(der(signature))
            }
        } catch (_: GeneralSecurityException) {
            false
        }

        /** 윈도우는 서명을 r과 s를 이어 붙인 64바이트로 쓰고, 자바는 그 둘을 ASN.1로 싼 것을 읽는다. */
        private fun der(raw: ByteArray): ByteArray {
            val body = listOf(raw.copyOfRange(0, 32), raw.copyOfRange(32, 64))
                .map { BigInteger(1, it).toByteArray() }
                .fold(ByteArray(0)) { all, number -> all + byteArrayOf(2, number.size.toByte()) + number }
            return byteArrayOf(0x30, body.size.toByte()) + body
        }

        /** X.509로 적은 P-256 공개 키에서 X와 Y 앞에 늘 오는 부분. */
        private const val P256_PUBLIC_KEY = "3059301306072a8648ce3d020106082a8648ce3d03010703420004"
    }

    private fun valid(source: UpdateSource) =
        Regex("""\d{1,5}(\.\d{1,5}){2}""").matches(version) && versionCode > 0 && size in 1..MAX_SIZE &&
            Regex("[0-9a-f]{64}").matches(sha256) && notes.length <= MAX_NOTES &&
            url.length < 1024 && url.startsWith(source.downloads) && ".." !in url.removePrefix(source.downloads) &&
            Regex("[0-9A-Za-z._/-]+").matches(url.removePrefix(source.downloads))

    /** 지금 앱보다 새것이고 이 휴대폰에서 도는지. 낮은 버전으로는 돌아가지 않는다. */
    fun suits(installed: Long, sdk: Int) = versionCode > installed && minSdk <= sdk
}

/** 받은 파일이나 설치된 앱이 누구인지. [signers]는 서명 인증서다. */
class ApkIdentity(val packageName: String, val versionCode: Long, val signers: Set<String>) {
    /** 안드로이드도 설치할 때 확인하지만, 어긋난 파일로 설치 창을 띄우지 않으려고 먼저 본다. */
    fun updates(installed: ApkIdentity, release: Release) =
        packageName == installed.packageName && versionCode == release.versionCode && versionCode > installed.versionCode &&
            signers.isNotEmpty() && signers == installed.signers
}
