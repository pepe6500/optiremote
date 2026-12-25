package io.github.pepe6500.optiremote

import android.app.AlertDialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.text.format.DateUtils
import android.text.format.Formatter
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.core.net.toUri

/** 첫 화면. 최근 접속한 PC를 누르면 바로 접속한다. */
class MainActivity : ComponentActivity(), Updater.Screen {
    private val store by lazy { HostStore(this) }
    private val updater by lazy { Updater.get(this) }

    /** 업데이트를 누르고 앱 설치를 허용하러 갔다. 허용하면 안드로이드가 앱을 다시 시작하기도 해서 저장해 둔다. */
    private var allowing = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // 설치 화면의 열기로 시작하면 홈의 아이콘을 누를 때 접속 화면 위에 첫 화면이 하나 더 쌓인다. 있던 화면으로 돌아간다.
        if (!isTaskRoot && intent.hasCategory(Intent.CATEGORY_LAUNCHER) && intent.action == Intent.ACTION_MAIN) {
            finish()
            return
        }
        drawBehindBars()
        setContentView(R.layout.activity_main)
        findViewById<View>(R.id.root).keepClearOfBars()
        findViewById<View>(R.id.scan).setOnClickListener { startActivity(Intent(this, ScanActivity::class.java)) }
        findViewById<View>(R.id.type).setOnClickListener { startActivity(Intent(this, AddressActivity::class.java)) }
        findViewById<View>(R.id.update_button).setOnClickListener { if (updater.mayInstall()) updater.update() else askToAllow() }
        allowing = savedInstanceState?.getBoolean(ALLOWING) ?: false
    }

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        outState.putBoolean(ALLOWING, allowing)
    }

    override fun onResume() {
        super.onResume()
        if (isFinishing) return
        showHosts()
        updater.resume(this)
        if (allowing && updater.mayInstall()) updater.update()
        allowing = false
    }

    override fun onPause() {
        super.onPause()
        updater.pause()
    }

    override fun show(offer: Updater.Offer?) {
        findViewById<View>(R.id.update).visibility = if (offer == null) View.GONE else View.VISIBLE
        val release = offer?.release ?: return
        findViewById<TextView>(R.id.update_text).text = when (offer.step) {
            Updater.Step.FOUND -> getString(R.string.update_found, release.version, Formatter.formatShortFileSize(this, release.size))
            Updater.Step.DOWNLOADING -> getString(R.string.update_downloading)
            Updater.Step.READY -> getString(R.string.update_ready, release.version)
            Updater.Step.INSTALLING -> getString(R.string.update_installing)
        }
        findViewById<TextView>(R.id.update_notes).text = release.notes
        val waiting = offer.step == Updater.Step.FOUND || offer.step == Updater.Step.READY
        findViewById<View>(R.id.update_button).visibility = if (waiting) View.VISIBLE else View.GONE
        findViewById<TextView>(R.id.update_problem).run {
            visibility = if (waiting && offer.problem != null) View.VISIBLE else View.GONE
            text = when (offer.problem) {
                Updater.Problem.DOWNLOAD -> getString(R.string.update_not_downloaded)
                Updater.Problem.INSTALL -> withSamsungHint(R.string.update_not_installed)
                null -> ""
            }
        }
    }

    override fun confirm(question: Intent) = startActivity(question)

    private fun askToAllow() {
        AlertDialog.Builder(this)
            .setTitle(R.string.update_allow)
            .setMessage(withSamsungHint(R.string.update_allow_explained))
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.update_open_settings) { _, _ ->
                try {
                    startActivity(Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, "package:$packageName".toUri()))
                    allowing = true
                } catch (_: ActivityNotFoundException) {
                    updater.update() // 이런 기기에서는 설치 창이 직접 묻는다.
                }
            }
            .show()
    }

    /** 삼성의 보안 위험 자동 차단은 스토어 밖에서 받은 앱의 업데이트도 막는다. */
    private fun withSamsungHint(text: Int) =
        if (Build.MANUFACTURER.equals("samsung", ignoreCase = true)) "${getString(text)}\n\n${getString(R.string.update_samsung)}" else getString(text)

    private fun showHosts() {
        val hosts = store.hosts.list
        val list = findViewById<ViewGroup>(R.id.list)
        list.removeAllViews()
        findViewById<View>(R.id.list_title).visibility = if (hosts.isEmpty()) View.GONE else View.VISIBLE
        findViewById<View>(R.id.empty).visibility = if (hosts.isEmpty()) View.VISIBLE else View.GONE
        for (host in hosts) {
            val row = layoutInflater.inflate(R.layout.item_host, list, false)
            val name = host.name.ifEmpty { host.address.brief }
            row.findViewById<TextView>(R.id.name).text = name
            row.findViewById<TextView>(R.id.details).text =
                getString(R.string.host_details, host.address.brief, ago(host.connectedAt))
            row.setOnClickListener { startActivity(RemoteActivity.intent(this, host.address)) }
            row.setOnLongClickListener { askToDelete(host.address, name); true }
            row.findViewById<View>(R.id.delete).run {
                contentDescription = getString(R.string.delete_host, name)
                setOnClickListener { askToDelete(host.address, name) }
            }
            list.addView(row)
        }
    }

    private fun ago(time: Long): CharSequence {
        val now = System.currentTimeMillis()
        return if (now - time in 0 until DateUtils.MINUTE_IN_MILLIS) getString(R.string.just_now)
        else DateUtils.getRelativeTimeSpanString(time, now, DateUtils.MINUTE_IN_MILLIS)
    }

    private fun askToDelete(address: Address, name: String) {
        AlertDialog.Builder(this)
            .setTitle(getString(R.string.delete_question, name))
            .setMessage(R.string.delete_explained)
            .setNegativeButton(R.string.cancel, null)
            .setPositiveButton(R.string.delete) { _, _ ->
                store.forget(address)
                showHosts()
            }
            .show()
    }

    private companion object {
        const val ALLOWING = "allowing"
    }
}
