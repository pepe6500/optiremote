package io.github.pepe6500.optiremote

import android.annotation.SuppressLint
import android.content.Context
import android.content.Intent
import android.content.pm.PackageInfo
import android.content.pm.PackageInstaller
import android.content.pm.PackageInstaller.SessionParams
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.util.Log
import androidx.core.content.edit
import androidx.core.content.pm.PackageInfoCompat
import java.io.File
import java.io.IOException
import java.util.concurrent.Executors

/**
 * 새 버전을 찾아 받고, 사람이 누르면 설치한다. 첫 화면이 앞에 있는 동안에만 일하므로 원격 화면을 보는 중에는 아무것도 하지 않는다.
 *
 * 안드로이드 12부터는 앱을 쓰지 않을 때 묻지 않고 설치할 수도 있지만 일부러 하지 않는다. 갓 만든 앱은 구글이 처음 보는 것이라서
 * Play 프로텍트가 그때 쓰고 있는 다른 앱 위에 검사하겠냐는 창을 띄운다.
 */
class Updater private constructor(private val context: Context) {
    enum class Step { FOUND, DOWNLOADING, READY, INSTALLING }
    enum class Problem { DOWNLOAD, INSTALL }

    /** 첫 화면에 알릴 것. */
    class Offer(val release: Release, val step: Step, val problem: Problem?)

    interface Screen {
        /** 알릴 것이 없으면 null이다. */
        fun show(offer: Offer?)

        /** 시스템의 설치 확인 창을 띄운다. */
        fun confirm(question: Intent)
    }

    private val source = UpdateSource(BuildConfig.UPDATE_KEY, BuildConfig.UPDATE_DOWNLOADS)
    private val client = UpdateClient(source)
    private val store = UpdateStore(File(context.noBackupFilesDir, "update"), source)
    private val memory = context.getSharedPreferences("update", Context.MODE_PRIVATE)
    private val worker = Executors.newSingleThreadExecutor()
    private val main = Handler(Looper.getMainLooper())

    /** 앞에 있는 첫 화면. 다른 화면으로 가면 null이고, 받던 것도 그만둔다. */
    @Volatile private var screen: Screen? = null

    /** 사람이 업데이트를 눌렀다. 화면을 떠나면 잊는다. 돌아왔을 때 앱이 갑자기 닫히면 안 된다. */
    @Volatile private var wanted = false
    @Volatile private var problem: Problem? = null
    @Volatile private var installingUntil = 0L
    private var downloadAfter = 0L

    fun resume(on: Screen) {
        screen = on
        work()
    }

    fun pause() {
        screen = null
        wanted = false
    }

    /** 데이터 요금이 드는 연결이어도 받아서 설치한다. */
    fun update() {
        wanted = true
        problem = null
        work()
    }

    fun mayInstall() = context.packageManager.canRequestPackageInstalls()

    private fun work() = background {
        if (screen == null || source.downloads.isEmpty()) return@background
        val release = look() ?: return@background show(null)
        if (System.currentTimeMillis() < installingUntil) return@background show(release, Step.INSTALLING)
        if (!store.holds(release)) {
            if (!wanted && System.currentTimeMillis() < downloadAfter) return@background show(null)
            if (!wanted && metered()) return@background show(release, Step.FOUND)
            if (!download(release)) return@background
        }
        if (wanted) {
            wanted = false
            show(release, Step.INSTALLING)
            install(release)
        } else {
            show(release, Step.READY)
        }
    }

    /** 확인할 때가 됐으면 새 목록을 받고, 이 휴대폰에 설치할 새 버전을 돌려준다. */
    private fun look(): Release? {
        val now = System.currentTimeMillis()
        if (UpdateStore.due(now, memory.getLong(NEXT_CHECK, 0))) {
            val wait = try {
                store.save(client.manifest())
                UpdateStore.CHECK_EVERY
            } catch (_: IOException) {
                UpdateStore.RETRY_AFTER
            }
            memory.edit { putLong(NEXT_CHECK, now + wait) }
        }
        val release = store.release()?.takeIf { it.suits(BuildConfig.VERSION_CODE.toLong(), Build.VERSION.SDK_INT) }
        if (release == null) store.clear()
        return release
    }

    private fun download(release: Release): Boolean {
        if (wanted) show(release, Step.DOWNLOADING)
        val apk = store.apk(release)
        try {
            client.download(release, apk) { screen == null }
            if (!identity(apk).updates(identity(), release)) throw IOException("Not an update of this app")
            return true
        } catch (_: IOException) {
            apk.delete()
            if (screen == null) return false
            downloadAfter = System.currentTimeMillis() + UpdateStore.RETRY_AFTER
            if (wanted) problem = Problem.DOWNLOAD
            if (wanted) show(release, Step.FOUND) else show(null)
            wanted = false
            return false
        }
    }

    private fun install(release: Release) {
        val installer = context.packageManager.packageInstaller
        try {
            // 확인 창에서 답하지 않고 떠나면 세션이 남는다.
            installer.mySessions.forEach { installer.abandonSession(it.sessionId) }
            val params = SessionParams(SessionParams.MODE_FULL_INSTALL).apply {
                setAppPackageName(context.packageName)
                setSize(release.size)
                // 안드로이드 12부터는 앱이 자기 자신을 바꿀 때 시스템의 확인 창이 나오지 않는다.
                if (Build.VERSION.SDK_INT >= 31) setRequireUserAction(SessionParams.USER_ACTION_NOT_REQUIRED)
            }
            installer.openSession(installer.createSession(params)).use { session ->
                session.openWrite("app", 0, release.size).use { out ->
                    // 받은 뒤에 파일이 바뀌지 않았는지 설치기에 넘기면서 한 번 더 본다.
                    store.apk(release).inputStream().use { it.copyChecked(release, out) }
                    session.fsync(out)
                }
                if (screen == null) return session.abandon() // 그사이 접속하러 갔다.
                installingUntil = System.currentTimeMillis() + INSTALL_TIME_MS
                main.postDelayed(::work, INSTALL_TIME_MS)
                session.commit(UpdateReceiver.sender(context))
            }
        } catch (e: Exception) {
            Log.w(TAG, "Could not install", e)
            store.apk(release).delete()
            failed()
        }
    }

    /** 시스템이 설치의 결과를 알려 왔다. 성공했으면 앱은 이미 새 버전으로 다시 시작되어 있다. */
    fun answered(status: Int, question: Intent?) {
        when (status) {
            PackageInstaller.STATUS_SUCCESS -> background { store.clear() }
            // 그사이 첫 화면을 떠났으면 묻지 않는다. 남은 세션은 다음에 설치할 때 버린다.
            PackageInstaller.STATUS_PENDING_USER_ACTION -> question?.let { screen?.confirm(it) }
            // 사용자가 취소한 것과 Play 프로텍트나 삼성의 자동 차단이 막은 것을 가릴 수 없어서 똑같이 알린다.
            else -> failed()
        }
    }

    private fun failed() {
        installingUntil = 0
        problem = Problem.INSTALL
        work()
    }

    private fun metered() = context.getSystemService(ConnectivityManager::class.java).isActiveNetworkMetered

    private fun identity(apk: File? = null): ApkIdentity {
        // 이름은 낡았지만 안드로이드 8부터 지금까지, 설치된 앱과 설치하지 않은 파일에 똑같이 쓸 수 있는 것은 이것뿐이다.
        @Suppress("DEPRECATION") @SuppressLint("PackageManagerGetSignatures")
        val flags = PackageManager.GET_SIGNATURES
        val manager = context.packageManager
        val info: PackageInfo = (if (apk == null) manager.getPackageInfo(context.packageName, flags)
        else manager.getPackageArchiveInfo(apk.path, flags)) ?: throw IOException("Not an app")
        @Suppress("DEPRECATION")
        return ApkIdentity(
            info.packageName, PackageInfoCompat.getLongVersionCode(info),
            info.signatures.orEmpty().map { it.toCharsString() }.toSet())
    }

    private fun show(release: Release, step: Step) = show(Offer(release, step, problem))

    private fun show(offer: Offer?) {
        main.post { screen?.show(offer) }
    }

    // 업데이트가 잘못되어도 앱은 돌아야 한다. 여기서 앱이 죽으면 고친 버전을 받을 길도 막힌다.
    private fun background(work: () -> Unit) = worker.execute {
        try {
            work()
        } catch (e: RuntimeException) {
            Log.w(TAG, "Update failed", e)
        }
    }

    companion object {
        private const val TAG = "OptiRemote"
        private const val NEXT_CHECK = "nextCheck"

        /** 결과가 오지 않으면(확인 창에서 답하지 않고 떠났을 때) 다시 누를 수 있게 한다. Play 프로텍트의 검사는 수십 초 걸리기도 한다. */
        private const val INSTALL_TIME_MS = 60_000L

        @SuppressLint("StaticFieldLeak") // 앱과 수명이 같은 context만 넣는다.
        private var instance: Updater? = null

        fun get(context: Context): Updater = instance ?: Updater(context.applicationContext).also { instance = it }
    }
}
