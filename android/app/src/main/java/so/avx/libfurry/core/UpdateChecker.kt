package so.avx.libfurry.core

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import okhttp3.OkHttpClient
import okhttp3.Request

data class ReleaseUpdateInfo(
  val latestVersion: String,
  val htmlUrl: String,
  val apkDownloadUrl: String?,
)

object UpdateChecker {
  private val json = Json { ignoreUnknownKeys = true }
  private const val LATEST_API = "https://api.github.com/repos/hikariatama/libfurry/releases/latest"

  suspend fun check(client: OkHttpClient, currentVersion: String, userAgent: String): ReleaseUpdateInfo? =
    withContext(Dispatchers.IO) {
      runCatching {
        val req = Request.Builder()
          .url(LATEST_API)
          .header("User-Agent", userAgent)
          .header("Accept", "application/vnd.github+json")
          .get()
          .build()
        client.newCall(req).execute().use { resp ->
          if (resp.code !in 200..299) return@withContext null
          val body = resp.body?.string() ?: return@withContext null
          val obj = json.parseToJsonElement(body) as? JsonObject ?: return@withContext null
          val tag = (obj["tag_name"] as? JsonPrimitive)?.content?.removePrefix("v").orEmpty()
          if (tag.isEmpty() || !isNewerSemver(tag, currentVersion)) return@withContext null
          val htmlUrl = (obj["html_url"] as? JsonPrimitive)?.content
            ?: "https://github.com/hikariatama/libfurry/releases/latest"
          val apkUrl = (obj["assets"] as? JsonArray)
            ?.mapNotNull { it as? JsonObject }
            ?.firstOrNull { (it["name"] as? JsonPrimitive)?.content?.endsWith(".apk") == true }
            ?.let { (it["browser_download_url"] as? JsonPrimitive)?.content }
          ReleaseUpdateInfo(tag, htmlUrl, apkUrl)
        }
      }.getOrNull()
    }

  fun isNewerSemver(candidate: String, current: String): Boolean {
    val a = candidate.split('.').map { it.toIntOrNull() ?: 0 }
    val b = current.split('.').map { it.toIntOrNull() ?: 0 }
    for (i in 0 until 3) {
      val av = a.getOrElse(i) { 0 }
      val bv = b.getOrElse(i) { 0 }
      if (av != bv) return av > bv
    }
    return false
  }
}
