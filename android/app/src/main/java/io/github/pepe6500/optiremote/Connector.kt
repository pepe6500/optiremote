package io.github.pepe6500.optiremote

import android.app.Activity
import java.util.concurrent.Executors

/** 코드로 로그인하고, 되면 접속 화면으로 넘어간다. QR과 주소 입력이 함께 쓴다. */
class Connector(private val activity: Activity, private val onFailure: (String) -> Unit) {
    private val worker = Executors.newSingleThreadExecutor()

    fun connect(address: Address, code: String) {
        worker.execute {
            val result = HostClient().login(address, code)
            activity.runOnUiThread { if (!gone()) finish(address, result) }
        }
    }

    private fun finish(address: Address, result: Login) {
        if (result !is Login.Ok) return onFailure(activity.explain(result, address))
        HostStore.signIn(address, result.cookies) {
            if (gone()) HostStore(activity).signOutIfUnknown(address) else open(address)
        }
    }

    fun open(address: Address) {
        activity.startActivity(RemoteActivity.intent(activity, address))
        activity.finish()
    }

    fun close() = worker.shutdownNow()

    private fun gone() = activity.isFinishing || activity.isDestroyed
}
