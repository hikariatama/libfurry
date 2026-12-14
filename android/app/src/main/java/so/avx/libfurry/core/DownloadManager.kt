package so.avx.libfurry.core

import android.content.ContentValues
import android.content.Context
import android.os.Build
import android.os.Environment
import android.provider.MediaStore
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull
import okhttp3.OkHttpClient
import okhttp3.Request
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.security.MessageDigest

/**
 * Validated media downloader:
 * - Validates every URL and redirect hop (max 5 hops) against NetworkPolicy before connecting.
 * - Uses Accept-Encoding: identity + streaming size & MD5 validation into a temporary .part file.
 * - Finalizes atomically into Android MediaStore (Pictures/libfurry or Movies/libfurry).
 */
class MediaDownloader(
  private val context: Context,
  private val client: OkHttpClient,
  private val policy: NetworkPolicy,
  private val userAgent: String,
) {
  companion object {
    private const val MAX_MEDIA_BYTES = 100L * 1024L * 1024L
  }

  suspend fun downloadPost(
    post: Post,
    onProgress: (received: Long, total: Long) -> Unit = { _, _ -> },
  ): Result<String> = withContext(Dispatchers.IO) {
    runCatching {
      val initialUrl = post.fileUrl.toHttpUrlOrNull()
        ?: throw IOException("Post has no downloadable file URL")
      if (!policy.isAllowedMediaUrl(initialUrl)) {
        throw SecurityException("Disallowed media URL")
      }

      val partFile = File.createTempFile("libfurry_${post.id}_", ".part", context.cacheDir)
      try {
        var currentUrl = initialUrl
        var hops = 0
        var received = 0L
        val md5 = MessageDigest.getInstance("MD5")

        while (true) {
          if (!policy.isAllowedMediaUrl(currentUrl)) {
            throw SecurityException("Disallowed media host: ${currentUrl.host}")
          }
          val req = Request.Builder()
            .url(currentUrl)
            .header("User-Agent", userAgent)
            .header("Accept-Encoding", "identity")
            .get()
            .build()

          var redirected = false
          client.newCall(req).execute().use { resp ->
            if (resp.code in setOf(301, 302, 303, 307, 308)) {
              currentUrl = policy.validateRedirect(
                fromUrl = currentUrl,
                locationHeader = resp.header("Location"),
                method = "GET",
                isMedia = true,
                hopCount = hops,
              ).getOrThrow()
              hops++
              redirected = true
              return@use
            }
            if (resp.code !in 200..299) {
              throw IOException("Download failed (HTTP ${resp.code})")
            }
            val body = resp.body ?: throw IOException("Empty download response")
            val contentLength = body.contentLength()
            val expectedSize = if (post.size > 0) post.size else contentLength
            if (contentLength > MAX_MEDIA_BYTES) {
              throw IOException("File exceeds 100 MB limit")
            }

            FileOutputStream(partFile).use { out ->
              body.byteStream().use { input ->
                val buf = ByteArray(64 * 1024)
                while (true) {
                  val n = input.read(buf)
                  if (n == -1) break
                  received += n
                  if (received > MAX_MEDIA_BYTES) {
                    throw IOException("File exceeded 100 MB limit")
                  }
                  md5.update(buf, 0, n)
                  out.write(buf, 0, n)
                  onProgress(received, expectedSize.coerceAtLeast(received))
                }
              }
            }
          }
          if (!redirected) break
        }

        if (post.size > 0 && received != post.size) {
          throw IOException("Size mismatch: got $received bytes, expected ${post.size}")
        }
        if (post.fileMd5.isNotBlank()) {
          val actualMd5 = md5.digest().joinToString("") { "%02x".format(it) }
          if (!actualMd5.equals(post.fileMd5, ignoreCase = true)) {
            throw IOException("MD5 checksum mismatch")
          }
        }

        val ext = post.fileExt.ifBlank { "bin" }.lowercase()
        val fileName = "e621_${post.id}.$ext"
        commitToMediaStore(partFile, fileName, ext)
        fileName
      } finally {
        partFile.delete()
      }
    }
  }

  private fun mimeTypeFor(ext: String): String = when (ext) {
    "jpg", "jpeg" -> "image/jpeg"
    "png" -> "image/png"
    "gif" -> "image/gif"
    "webp" -> "image/webp"
    "webm" -> "video/webm"
    "mp4", "m4v" -> "video/mp4"
    "mov" -> "video/quicktime"
    else -> "application/octet-stream"
  }

  private fun commitToMediaStore(partFile: File, fileName: String, ext: String) {
    val mime = mimeTypeFor(ext)
    val isVideo = mime.startsWith("video/")
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
      val collection = if (isVideo) {
        MediaStore.Video.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
      } else {
        MediaStore.Images.Media.getContentUri(MediaStore.VOLUME_EXTERNAL_PRIMARY)
      }
      val relDir = if (isVideo) "${Environment.DIRECTORY_MOVIES}/libfurry" else "${Environment.DIRECTORY_PICTURES}/libfurry"
      val values = ContentValues().apply {
        put(MediaStore.MediaColumns.DISPLAY_NAME, fileName)
        put(MediaStore.MediaColumns.MIME_TYPE, mime)
        put(MediaStore.MediaColumns.RELATIVE_PATH, relDir)
        put(MediaStore.MediaColumns.IS_PENDING, 1)
      }
      val resolver = context.contentResolver
      val uri = resolver.insert(collection, values) ?: throw IOException("Could not create MediaStore entry")
      try {
        resolver.openOutputStream(uri)?.use { out ->
          partFile.inputStream().use { input -> input.copyTo(out) }
        } ?: throw IOException("Could not open MediaStore stream")
        val done = ContentValues().apply { put(MediaStore.MediaColumns.IS_PENDING, 0) }
        resolver.update(uri, done, null, null)
      } catch (e: Exception) {
        resolver.delete(uri, null, null)
        throw e
      }
    } else {
      @Suppress("DEPRECATION")
      val base = Environment.getExternalStoragePublicDirectory(
        if (isVideo) Environment.DIRECTORY_MOVIES else Environment.DIRECTORY_PICTURES
      )
      val dir = File(base, "libfurry").apply { mkdirs() }
      val dest = File(dir, fileName)
      partFile.copyTo(dest, overwrite = true)
    }
  }
}
