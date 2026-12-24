package io.github.pepe6500.optiremote

import android.annotation.SuppressLint
import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.media.AudioManager
import android.net.Uri
import android.net.http.SslError
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager.LayoutParams
import android.webkit.ConsoleMessage
import android.webkit.CookieManager
import android.webkit.RenderProcessGoneDetail
import android.webkit.SslErrorHandler
import android.webkit.WebChromeClient
import android.webkit.WebResourceError
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.addCallback
import androidx.core.content.ContextCompat
import androidx.core.graphics.Insets
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsCompat.Type
import androidx.core.view.WindowInsetsControllerCompat
import androidx.core.view.updatePadding
import androidx.lifecycle.Lifecycle
import java.io.ByteArrayInputStream

/**
 * 접속 화면. 호스트가 주는 접속 페이지를 화면 가득 띄운다. 터치, 화상 키보드, 재접속은 페이지가 한다.
 * 영상이 늦어지지 않게, 접속된 동안에는 웹뷰 위에 아무것도 겹쳐 그리지 않는다.
 */
class RemoteActivity : ComponentActivity() {
    private val store by lazy { HostStore(this) }
    private val timer = Handler(Looper.getMainLooper())
    private lateinit var address: Address
    private lateinit var root: FrameLayout
    private lateinit var notice: View
    private var web: WebView? = null
    private var question: AlertDialog? = null

    /** 접속 페이지가 화면에 나와 있다. 접속하는 중이거나 접속하지 못했으면 false고 notice가 보인다. */
    private var pageShown = false
    private var failed = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val target = intent.getStringExtra(EXTRA_ADDRESS)?.let(Address::parse)
        if (target == null || !target.allowed) {
            finish()
            return
        }
        address = target
        setContentView(R.layout.activity_remote)
        root = findViewById(android.R.id.content)
        notice = findViewById(R.id.notice)
        findViewById<View>(R.id.retry).setOnClickListener { connect() }
        findViewById<View>(R.id.back).setOnClickListener { finish() }
        fillTheScreen()
        volumeControlStream = AudioManager.STREAM_MUSIC
        onBackPressedDispatcher.addCallback(this) { if (pageShown) askToLeave() else finish() }
    }

    override fun onStart() {
        super.onStart()
        if (isFinishing) return
        // 처음이거나, 다른 앱을 쓰는 동안 시스템이 웹뷰의 프로세스를 정리했다.
        if (web == null && !failed) connect() else web?.onResume()
    }

    override fun onStop() {
        super.onStop()
        web?.onPause()
        CookieManager.getInstance().flush()
    }

    override fun onDestroy() {
        super.onDestroy()
        timer.removeCallbacksAndMessages(null)
        question?.dismiss()
        dropWeb()
        if (isFinishing && ::address.isInitialized) store.signOutIfUnknown(address)
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideBars()
    }

    private fun connect() {
        failed = false
        pageShown = false
        showNotice(getString(R.string.connecting, address.brief), buttons = false)
        val view = web ?: createWeb().also {
            web = it
            root.addView(it, 0, ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        }
        // 응답이 없는 주소를 크로미움은 2분 넘게 기다린다.
        timer.removeCallbacksAndMessages(null)
        timer.postDelayed({ fail(explain(Login.NoAnswer, address)) }, LOAD_TIMEOUT_MS)
        view.loadUrl(address.origin + "/")
    }

    private fun fail(reason: String) {
        timer.removeCallbacksAndMessages(null)
        failed = true
        pageShown = false
        question?.dismiss()
        dropWeb()
        showNotice(reason, buttons = true)
    }

    private fun showNotice(text: String, buttons: Boolean) {
        notice.findViewById<TextView>(R.id.message).text = text
        for (id in listOf(R.id.retry, R.id.back)) notice.findViewById<View>(id).visibility = if (buttons) View.VISIBLE else View.GONE
        notice.visibility = View.VISIBLE
    }

    private fun showPage(view: WebView) {
        if (pageShown) return
        timer.removeCallbacksAndMessages(null)
        pageShown = true
        notice.visibility = View.GONE
        view.requestFocus()
    }

    private fun askToLeave() {
        if (question?.isShowing == true) return
        question = AlertDialog.Builder(this)
            .setTitle(R.string.leave_question)
            .setNegativeButton(R.string.stay, null)
            .setPositiveButton(R.string.leave) { _, _ -> leave() }
            .show()
    }

    private fun leave() {
        // 페이지가 닫히는 것을 알아채고 호스트에 연결이 끝났다고 알리게 한다.
        web?.loadUrl("about:blank")
        finish()
    }

    private fun dropWeb() {
        val old = web ?: return
        web = null
        root.removeView(old)
        // 웹뷰가 자기 일을 알리는 중에 불릴 때가 많다. 그 일이 끝난 다음에 없앤다.
        Handler(Looper.getMainLooper()).post { old.destroy() }
    }

    @SuppressLint("SetJavaScriptEnabled") // 접속 페이지가 자바스크립트로 되어 있다. 고른 호스트의 페이지만 연다.
    private fun createWeb() = WebView(this).apply {
        settings.run {
            javaScriptEnabled = true
            domStorageEnabled = true
            allowFileAccess = false
            allowContentAccess = false
            setGeolocationEnabled(false)
            useWideViewPort = true
            // 다시 접속했을 때 소리를 켜 둔 PC의 소리가 화면을 누르지 않아도 나오게 한다.
            mediaPlaybackRequiresUserGesture = false
            // 접속 페이지는 브라우저의 글자 크기에 맞춰져 있다.
            textZoom = 100
        }
        setBackgroundColor(Color.BLACK)
        overScrollMode = View.OVER_SCROLL_NEVER
        isHorizontalScrollBarEnabled = false
        isVerticalScrollBarEnabled = false
        defaultFocusHighlightEnabled = false
        // 비밀번호 관리 앱이 원격 비밀번호를 저장하겠다고 묻지 않게 한다.
        importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO_EXCLUDE_DESCENDANTS
        webViewClient = Client()
        webChromeClient = Chrome()
    }

    private inner class Client : WebViewClient() {
        override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest): Boolean {
            when (WebPolicy.move(request.url.toString(), address, request.isForMainFrame, request.hasGesture())) {
                WebPolicy.Move.STAY -> return false
                WebPolicy.Move.BROWSER -> openInBrowser(request.url)
                WebPolicy.Move.BLOCK -> {}
            }
            return true
        }

        override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? =
            if (WebPolicy.mayLoad(request.url.toString(), address)) null
            else WebResourceResponse("text/plain", null, 403, "Blocked", emptyMap(), ByteArrayInputStream(ByteArray(0)))

        override fun onPageCommitVisible(view: WebView, url: String) {
            if (view === web && WebPolicy.sameOrigin(url, address)) showPage(view)
        }

        override fun onReceivedError(view: WebView, request: WebResourceRequest, error: WebResourceError) {
            if (view !== web || !request.isForMainFrame || isFinishing) return
            val result = when {
                error.errorCode == ERROR_HOST_LOOKUP -> Login.UnknownName
                "REFUSED" in error.description -> Login.Refused
                "INVALID_HTTP_RESPONSE" in error.description || "EMPTY_RESPONSE" in error.description -> Login.NotOptiRemote
                else -> Login.NoAnswer
            }
            fail(explain(result, address))
        }

        override fun onReceivedHttpError(view: WebView, request: WebResourceRequest, response: WebResourceResponse) {
            if (view !== web || !request.isForMainFrame) return
            val wait = response.responseHeaders?.entries?.firstOrNull { it.key.equals("Retry-After", ignoreCase = true) }
            fail(when (response.statusCode) {
                403 -> if (address.https) getString(R.string.error_server, address.brief, 403) else explain(Login.DirectOff, address)
                404 -> explain(Login.NotOptiRemote, address)
                429 -> explain(Login.Limited(wait?.value?.toIntOrNull()?.coerceIn(1, 60) ?: 60), address)
                else -> getString(R.string.error_server, address.brief, response.statusCode)
            })
        }

        override fun onReceivedSslError(view: WebView, handler: SslErrorHandler, error: SslError) {
            handler.cancel()
            if (view === web) fail(getString(R.string.error_certificate, address.brief))
        }

        override fun onRenderProcessGone(view: WebView, detail: RenderProcessGoneDetail): Boolean {
            if (view !== web) return true
            // 메모리가 모자라 정리된 것이면 돌아왔을 때 다시 접속한다. 고장으로 죽었으면 되풀이하지 않게 사람에게 묻는다.
            if (detail.didCrash()) fail(getString(R.string.error_page_stopped))
            else {
                dropWeb()
                if (lifecycle.currentState.isAtLeast(Lifecycle.State.STARTED)) connect()
            }
            return true
        }
    }

    private inner class Chrome : WebChromeClient() {
        override fun onReceivedTitle(view: WebView, title: String?) {
            val name = RecentHosts.nameFromTitle(title) ?: return
            if (view === web && pageShown && WebPolicy.sameOrigin(view.url.orEmpty(), address)) store.remember(address, name)
        }

        // 페이지가 남기는 글이 휴대폰의 로그로 나가지 않게 한다.
        override fun onConsoleMessage(message: ConsoleMessage) = !BuildConfig.DEBUG
    }

    private fun openInBrowser(uri: Uri) = try {
        startActivity(Intent(Intent.ACTION_VIEW, uri).addCategory(Intent.CATEGORY_BROWSABLE))
    } catch (_: ActivityNotFoundException) {
        // 브라우저가 없는 기기다. 링크를 열지 못할 뿐 접속에는 영향이 없다.
    }

    private fun fillTheScreen() {
        WindowCompat.setDecorFitsSystemWindows(window, false)
        window.addFlags(LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.attributes = window.attributes.apply {
            if (Build.VERSION.SDK_INT >= 30) layoutInDisplayCutoutMode = LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
            else if (Build.VERSION.SDK_INT >= 28) layoutInDisplayCutoutMode = LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
            // 화면이 자주 바뀔수록 받은 영상이 덜 기다린다. 같은 해상도에서 가장 빠른 주사율을 부탁한다.
            val display = ContextCompat.getDisplayOrDefault(this@RemoteActivity)
            val now = display.mode
            preferredDisplayModeId = display.supportedModes
                .filter { it.physicalWidth == now.physicalWidth && it.physicalHeight == now.physicalHeight }
                .maxByOrNull { it.refreshRate }?.modeId ?: 0
        }
        // 화상 키보드가 나오면 그만큼 웹뷰를 줄인다. 웹뷰마다 키보드를 다루는 법이 달라서 앱이 맡고 웹뷰에는 알리지 않는다.
        ViewCompat.setOnApplyWindowInsetsListener(root) { view, insets ->
            val keyboard = insets.getInsets(Type.ime()).bottom
            view.updatePadding(bottom = keyboard)
            if (keyboard == 0) insets
            else WindowInsetsCompat.Builder(insets).setInsets(Type.ime(), Insets.NONE).setInsets(Type.navigationBars(), Insets.NONE).build()
        }
        hideBars()
    }

    private fun hideBars() = WindowCompat.getInsetsController(window, window.decorView).run {
        systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        hide(Type.systemBars())
    }

    companion object {
        private const val EXTRA_ADDRESS = "address"
        private const val LOAD_TIMEOUT_MS = 10_000L

        fun intent(context: Context, address: Address): Intent =
            Intent(context, RemoteActivity::class.java).putExtra(EXTRA_ADDRESS, address.full)
    }
}
