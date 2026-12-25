package io.github.pepe6500.optiremote

import android.os.Bundle
import android.view.View
import android.view.inputmethod.EditorInfo
import android.widget.EditText
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.core.widget.doAfterTextChanged

/** 주소와 접속 코드를 직접 넣는 화면. 무엇이 틀렸는지 여기서 알려 준다. */
class AddressActivity : ComponentActivity() {
    private val connector = Connector(this) { showError(it) }
    private val address by lazy { findViewById<EditText>(R.id.address) }
    private val code by lazy { findViewById<EditText>(R.id.code) }
    private val message by lazy { findViewById<TextView>(R.id.message) }
    private val connect by lazy { findViewById<View>(R.id.connect) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        drawBehindBars()
        setContentView(R.layout.activity_address)
        findViewById<View>(R.id.root).keepClearOfBars()
        address.doAfterTextChanged { text ->
            // Tailscale과 인터넷 주소로는 코드가 아니라 원격 비밀번호로 로그인하고, 그것은 접속 페이지가 물어본다.
            val https = Address.parse(text.toString())?.let { it.https && !Address.looksLikeBrokenIp(it.host) } == true
            findViewById<View>(R.id.code_part).visibility = if (https) View.GONE else View.VISIBLE
            findViewById<View>(R.id.password_later).visibility = if (https) View.VISIBLE else View.GONE
            message.visibility = View.GONE
        }
        code.doAfterTextChanged { message.visibility = View.GONE }
        code.setOnEditorActionListener { _, action, _ -> (action == EditorInfo.IME_ACTION_GO).also { if (it) submit() } }
        connect.setOnClickListener { submit() }
        if (savedInstanceState == null) address.requestFocus()
    }

    override fun onDestroy() {
        super.onDestroy()
        connector.close()
    }

    private fun submit() {
        if (!connect.isEnabled) return
        val typed = address.text.toString()
        val target = Address.parse(typed)
        when {
            typed.isBlank() -> return showError(getString(R.string.address_missing), address)
            target == null -> return showError(getString(R.string.address_malformed), address)
            Address.looksLikeBrokenIp(target.host) -> return showError(getString(R.string.address_broken_ip), address)
            !target.allowed -> return showError(getString(R.string.address_public), address)
            target.https -> return connector.open(target)
        }
        val typedCode = code.text.toString()
        if (typedCode.isBlank()) return showError(getString(R.string.code_missing), code)
        val checked = AccessCode.parse(typedCode) ?: return showError(getString(R.string.code_malformed), code)
        busy(true)
        show(getString(R.string.signing_in, target!!.brief), R.color.text_dim)
        connector.connect(target, checked)
    }

    private fun showError(text: String, field: EditText? = null) {
        busy(false)
        show(text, R.color.text_error)
        field?.requestFocus()
    }

    private fun show(text: String, color: Int) {
        message.text = text
        message.setTextColor(getColor(color))
        message.visibility = View.VISIBLE
    }

    private fun busy(now: Boolean) {
        for (view in listOf(connect, address, code)) view.isEnabled = !now
        connect.alpha = if (now) 0.5f else 1f
    }
}
