package io.github.pepe6500.optiremote

import org.json.JSONObject
import java.math.BigInteger
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.Signature
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec

/** 시험할 때마다 새로 만드는 키로 목록에 서명한다. 서명의 모양은 scripts/sign-update.ps1이 만드는 것과 같다. */
class UpdateFixture(private val downloads: String = "https://github.com/pepe6500/optiremote/releases/download/") {
    private val pair = KeyPairGenerator.getInstance("EC").run {
        initialize(ECGenParameterSpec("secp256r1"))
        generateKeyPair()
    }
    val source = UpdateSource((pair.public as ECPublicKey).w.run { hex(affineX) + hex(affineY) }, downloads)
    val apk = ByteArray(200_000) { (it * 7).toByte() }

    fun manifest(change: JSONObject.() -> Unit = {}) = JSONObject()
        .put("product", "optiremote-android").put("version", "0.6.1").put("versionCode", 601).put("minSdk", 26)
        .put("size", apk.size).put("sha256", MessageDigest.getInstance("SHA-256").digest(apk).toHexString())
        .put("url", "${downloads}android-v0.6.1/OptiRemote-0.6.1-android.apk").put("notes", "바뀐 점")
        .apply(change).toString().toByteArray()

    fun sign(data: ByteArray): ByteArray = Signature.getInstance("SHA256withECDSAinP1363Format").run {
        initSign(pair.private)
        update(data)
        sign()
    }

    fun open(change: JSONObject.() -> Unit = {}) = manifest(change).let { Release.open(it, sign(it), source) }

    fun signed(change: JSONObject.() -> Unit = {}) =
        manifest(change).let { UpdateClient.Manifest(it, sign(it), Release.open(it, sign(it), source)!!) }

    private fun hex(number: BigInteger) = number.toString(16).padStart(64, '0')
}
