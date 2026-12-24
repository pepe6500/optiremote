package io.github.pepe6500.optiremote

import android.app.AlertDialog
import android.content.Intent
import android.os.Bundle
import android.text.format.DateUtils
import android.view.View
import android.view.ViewGroup
import android.widget.TextView
import androidx.activity.ComponentActivity

/** 첫 화면. 최근 접속한 PC를 누르면 바로 접속한다. */
class MainActivity : ComponentActivity() {
    private val store by lazy { HostStore(this) }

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
    }

    override fun onResume() {
        super.onResume()
        if (!isFinishing) showHosts()
    }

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
}
