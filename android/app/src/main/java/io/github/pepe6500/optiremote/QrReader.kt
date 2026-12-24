package io.github.pepe6500.optiremote

import com.google.zxing.BinaryBitmap
import com.google.zxing.DecodeHintType
import com.google.zxing.LuminanceSource
import com.google.zxing.PlanarYUVLuminanceSource
import com.google.zxing.ReaderException
import com.google.zxing.common.HybridBinarizer
import com.google.zxing.qrcode.QRCodeReader

/** 카메라 그림의 밝기 값에서 QR 코드의 글자를 읽는다. 기울거나 뒤집힌 그림도 그대로 읽힌다. */
class QrReader {
    private val reader = QRCodeReader()

    fun read(luma: ByteArray, stride: Int, width: Int, height: Int): String? {
        val source = PlanarYUVLuminanceSource(luma, stride, height, 0, 0, width, height, false)
        return read(source) ?: read(source.invert()) // 어두운 바탕에 밝게 그린 QR
    }

    private fun read(source: LuminanceSource): String? = try {
        reader.decode(BinaryBitmap(HybridBinarizer(source)), mapOf(DecodeHintType.TRY_HARDER to true)).text
    } catch (_: ReaderException) {
        null
    }
}
