package io.github.pepe6500.optiremote

import com.google.zxing.BarcodeFormat
import com.google.zxing.qrcode.QRCodeWriter
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Test

class AccessCodeTest {
    @Test fun readsACodeTheWayTheHostDoes() {
        assertEquals("ABC123", AccessCode.parse("abc123"))
        assertEquals("ABC123", AccessCode.parse(" ABC-123\n"))
        assertEquals("0011AB", AccessCode.parse("OoIlab"))
        for (bad in listOf("", "ABC12", "ABC1234", "ABCDEU", "ABC12!", "ＡBC123", "가나다라마바"))
            assertNull(bad, AccessCode.parse(bad))
    }

    @Test fun readsTheQrOfTheHostWindow() {
        val link = QrLink.parse("HTTP://192.168.0.7:7444/T/ABC123")!!
        assertEquals("http://192.168.0.7:7444", link.address.origin)
        assertEquals("ABC123", link.code)
        assertEquals(link, QrLink.parse("http://192.168.0.7:7444/t/abc123"))
        assertEquals("http://100.64.0.9:8000", QrLink.parse("HTTP://100.64.0.9:8000/T/ABC123")!!.address.origin)
        assertFalse(link.toString().contains("ABC123"))
    }

    @Test fun refusesEveryOtherQr() {
        for (bad in listOf(
            "", "ABC123", "https://example.com", "WIFI:S:home;T:WPA;P:secret;;",
            "HTTPS://192.168.0.7:7444/T/ABC123",
            "HTTP://192.168.0.7/T/ABC123",
            "HTTP://192.168.0.7:7444/",
            "HTTP://192.168.0.7:7444/T/ABC12",
            "HTTP://192.168.0.7:7444/T/ABC1234",
            "HTTP://192.168.0.7:7444/T/ABCDEU",
            "HTTP://192.168.0.7:7444/T/ABC123/",
            "HTTP://192.168.0.7:7444/T/ABC123?x=1",
            "HTTP://192.168.0.7:7444/T/ABC123\n",
            " HTTP://192.168.0.7:7444/T/ABC123",
            "HTTP://192.168.0.7:7444@8.8.8.8/T/ABC123",
            "HTTP://192.168.0.300:7444/T/ABC123",
            "HTTP://192.168.0.7:0/T/ABC123",
            "HTTP://192.168.0.7:99999/T/ABC123",
            "HTTP://8.8.8.8:7444/T/ABC123",
            "HTTP://010.0.0.1:7444/T/ABC123",
            "HTTP://EVIL.EXAMPLE:7444/T/ABC123",
            "HTTP://192.168.0.7:7444/?token=ABC123",
            "HTTP://192.168.0.7:7444/T/AB\u212A123",
        )) assertNull(bad, QrLink.parse(bad))
    }

    /** 카메라가 주는 밝기 그림(줄 끝에 남는 칸이 있다)에서 QR을 읽는다. */
    @Test fun findsTheQrInACameraFrame() {
        val text = "HTTP://192.168.100.200:7444/T/Z9Y8X7"
        val qr = QRCodeWriter().encode(text, BarcodeFormat.QR_CODE, 260, 260)
        val width = 640
        val height = 480
        val stride = 704
        for (upsideDown in listOf(false, true)) for (dark in listOf(false, true)) {
            val luma = ByteArray(stride * height) { 0x40 }
            for (y in 0 until 260) for (x in 0 until 260) {
                val black = if (upsideDown) qr[259 - x, 259 - y] else qr[x, y]
                luma[(y + 100) * stride + x + 180] = (if (black != dark) 0x20 else 0xD0).toByte()
            }
            assertEquals("$upsideDown $dark", text, QrReader().read(luma, stride, width, height))
        }
        assertNull(QrReader().read(ByteArray(stride * height) { (it * 31).toByte() }, stride, width, height))
    }
}
