package com.lanvid.app

import android.content.Context
import android.content.Intent
import androidx.core.content.FileProvider
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.security.MessageDigest

/**
 * Quiet background Suite Auto-Updater for LanVid Camera (Android).
 *   - Offline LAN -> silent IDLE (0 error popups)
 *   - Quiet Show Mode: banner hidden when PGM/PVW Tally or Touch Lock is active
 *   - SHA-256 verification before launching FileProvider APK installer (deletes tampered file)
 */
object SuiteAutoUpdater {
    const val CURRENT_VERSION = "3.6.0"
    const val MANIFEST_URL = "https://github.com/Manul02-NDN/lanvid/releases/latest/download/suite_release.manifest"
    const val APK_URL = "https://github.com/Manul02-NDN/lanvid/releases/latest/download/LanVid-Camera-android.apk"
    private const val PREFS = "lanvid_updater_prefs"

    data class UpdateInfo(
        val available: Boolean = false,
        val latestVersion: String = CURRENT_VERSION,
        val apkSha256: String = "",
        val dismissed: Boolean = false
    ) {
        fun promptVisible(tallyActive: Boolean, touchLocked: Boolean, skippedVer: String): Boolean {
            if (tallyActive || touchLocked) return false
            if (!available || dismissed) return false
            return skippedVer != latestVersion
        }
    }

    fun skippedVersion(ctx: Context): String =
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).getString("skipped_version", "") ?: ""

    fun skipVersion(ctx: Context, ver: String) {
        ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE).edit().putString("skipped_version", ver).apply()
    }

    suspend fun checkSilent(): UpdateInfo = withContext(Dispatchers.IO) {
        try {
            val conn = (URL(MANIFEST_URL).openConnection() as HttpURLConnection).apply {
                connectTimeout = 4000; readTimeout = 6000; instanceFollowRedirects = true
            }
            if (conn.responseCode != 200) return@withContext UpdateInfo()
            val raw = conn.inputStream.bufferedReader().readText()
            val js = JSONObject(raw)
            val ver = js.optString("suite_version", CURRENT_VERSION)
            val apk = js.optJSONObject("artifacts")?.optJSONObject("android_apk")
            val sha = apk?.optString("sha256", "") ?: ""
            UpdateInfo(available = compareSemver(ver, CURRENT_VERSION) > 0, latestVersion = ver, apkSha256 = sha)
        } catch (_: Throwable) {
            UpdateInfo() // Silent IDLE on offline LAN
        }
    }

    suspend fun downloadVerifyAndInstall(ctx: Context, expectedSha256: String): Boolean = withContext(Dispatchers.IO) {
        val outFile = File(ctx.cacheDir, "LanVid-Camera-update.apk")
        try {
            val conn = (URL(APK_URL).openConnection() as HttpURLConnection).apply {
                connectTimeout = 5000; readTimeout = 30000; instanceFollowRedirects = true
            }
            if (conn.responseCode != 200) return@withContext false
            val md = MessageDigest.getInstance("SHA-256")
            conn.inputStream.use { inp ->
                outFile.outputStream().use { out ->
                    val buf = ByteArray(65536)
                    while (true) {
                        val n = inp.read(buf)
                        if (n <= 0) break
                        md.update(buf, 0, n)
                        out.write(buf, 0, n)
                    }
                }
            }
            val got = md.digest().joinToString("") { "%02x".format(it) }
            if (expectedSha256.isNotEmpty() && !got.equals(expectedSha256, ignoreCase = true)) {
                outFile.delete() // Tamper detected -> delete immediately!
                return@withContext false
            }
            val uri = FileProvider.getUriForFile(ctx, "${ctx.packageName}.fileprovider", outFile)
            val intent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(uri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_ACTIVITY_NEW_TASK)
            }
            ctx.startActivity(intent)
            true
        } catch (_: Throwable) {
            outFile.delete()
            false
        }
    }

    private fun compareSemver(a: String, b: String): Int {
        val pa = a.removePrefix("v").split(".").map { it.toIntOrNull() ?: 0 }
        val pb = b.removePrefix("v").split(".").map { it.toIntOrNull() ?: 0 }
        for (i in 0..2) {
            val d = (pa.getOrElse(i) { 0 }) - (pb.getOrElse(i) { 0 })
            if (d != 0) return d
        }
        return 0
    }
}
