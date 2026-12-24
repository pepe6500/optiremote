package io.github.pepe6500.optiremote

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.util.Size
import android.view.View
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.ImageProxy
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import java.util.concurrent.Executors

/** PC 창의 QR 코드를 찍어 주소와 코드를 넣지 않고 접속한다. 그림은 저장하지 않고 QR을 찾은 뒤 버린다. */
class ScanActivity : ComponentActivity() {
    private val connector = Connector(this) { stopped(it) }
    private val message by lazy { findViewById<TextView>(R.id.message) }
    private val again by lazy { findViewById<View>(R.id.again) }
    private val analysisThread = Executors.newSingleThreadExecutor()
    private val reader = QrReader()

    /** 분석 스레드도 본다. QR을 하나 찾으면 결과가 나올 때까지 다음 그림은 보지 않는다. */
    @Volatile private var looking = true

    private val permission = registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
        if (granted) startCamera() else message.setText(R.string.scan_denied)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        drawBehindBars()
        setContentView(R.layout.activity_scan)
        findViewById<View>(R.id.root).keepClearOfBars(top = false)
        findViewById<View>(R.id.type).setOnClickListener {
            startActivity(Intent(this, AddressActivity::class.java))
            finish()
        }
        again.setOnClickListener {
            again.visibility = View.GONE
            message.setText(R.string.scan_help)
            looking = true
        }
        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) startCamera()
        else if (savedInstanceState == null) permission.launch(Manifest.permission.CAMERA)
    }

    override fun onDestroy() {
        super.onDestroy()
        connector.close()
        analysisThread.shutdown()
    }

    private fun startCamera() {
        val provider = ProcessCameraProvider.getInstance(this)
        provider.addListener({
            if (isDestroyed) return@addListener
            try {
                val preview = Preview.Builder().build()
                preview.surfaceProvider = findViewById<PreviewView>(R.id.preview).surfaceProvider
                val size = ResolutionStrategy(Size(1280, 720), ResolutionStrategy.FALLBACK_RULE_CLOSEST_HIGHER_THEN_LOWER)
                val analysis = ImageAnalysis.Builder()
                    .setResolutionSelector(ResolutionSelector.Builder().setResolutionStrategy(size).build())
                    .build()
                analysis.setAnalyzer(analysisThread, ::look)
                val cameras = provider.get()
                val back = CameraSelector.DEFAULT_BACK_CAMERA
                val camera = if (cameras.hasCamera(back)) back else CameraSelector.DEFAULT_FRONT_CAMERA
                cameras.bindToLifecycle(this, camera, preview, analysis)
            } catch (_: Exception) {
                // 카메라가 없거나 다른 앱이 쓰는 중이거나 기기 정책으로 막혀 있다. 종류가 여럿이라 한꺼번에 받는다.
                message.setText(R.string.scan_no_camera)
            }
        }, ContextCompat.getMainExecutor(this))
    }

    private fun look(image: ImageProxy) {
        val text = image.use {
            if (!looking) return
            val plane = it.planes[0]
            val luma = ByteArray(plane.buffer.remaining()).also(plane.buffer::get)
            reader.read(luma, plane.rowStride, it.width, it.height)
        } ?: return
        val link = QrLink.parse(text)
        if (link != null) looking = false
        runOnUiThread { if (!isDestroyed) found(link) }
    }

    private fun found(link: QrLink?) {
        if (link == null) {
            if (looking) message.setText(R.string.scan_other)
            return
        }
        message.text = getString(R.string.signing_in, link.address.brief)
        connector.connect(link.address, link.code)
    }

    private fun stopped(reason: String) {
        message.text = reason
        again.visibility = View.VISIBLE
    }
}
