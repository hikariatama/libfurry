package so.avx.libfurry.core

import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrlOrNull

/**
 * Security boundary matching desktop/core/src/network.cpp:
 * - API requests stay strictly on https://e621.net (or explicit test override).
 * - Account mutations (POST/PATCH/DELETE) never redirect.
 * - Media requests & redirects stay on https://(static\d*\.)?(e621|e926).net/data/... with max 5 hops.
 */
data class NetworkPolicy(
  val apiOriginOverride: HttpUrl? = null,
  val mediaOriginOverride: HttpUrl? = null,
) {
  companion object {
    const val MAX_REDIRECTS = 5
    const val DEFAULT_API_BASE = "https://e621.net"
    private val ALLOWED_MEDIA_HOST = Regex("""^(static\d*\.)?(e621|e926)\.net$""", RegexOption.IGNORE_CASE)
  }

  fun isAllowedApiUrl(url: HttpUrl): Boolean {
    if (url.username.isNotEmpty() || url.password.isNotEmpty()) return false
    val override = apiOriginOverride
    if (override != null) {
      return url.scheme == override.scheme &&
        url.host.equals(override.host, ignoreCase = true) &&
        url.port == override.port
    }
    return url.scheme == "https" &&
      url.host.equals("e621.net", ignoreCase = true) &&
      url.port == 443
  }

  fun isAllowedMediaUrl(url: HttpUrl): Boolean {
    if (url.username.isNotEmpty() || url.password.isNotEmpty()) return false
    if (!hasSafeMediaPath(url.encodedPath)) return false
    val override = mediaOriginOverride
    if (override != null) {
      return url.scheme == override.scheme &&
        url.host.equals(override.host, ignoreCase = true) &&
        url.port == override.port
    }
    return url.scheme == "https" &&
      url.port == 443 &&
      ALLOWED_MEDIA_HOST.matches(url.host)
  }

  fun isAllowedMediaUrl(raw: String): Boolean {
    val parsed = raw.toHttpUrlOrNull() ?: return false
    return isAllowedMediaUrl(parsed)
  }

  fun validateRedirect(
    fromUrl: HttpUrl,
    locationHeader: String?,
    method: String,
    isMedia: Boolean,
    hopCount: Int,
  ): Result<HttpUrl> {
    if (hopCount >= MAX_REDIRECTS) {
      return Result.failure(SecurityException("Too many redirects (max $MAX_REDIRECTS)"))
    }
    val upperMethod = method.uppercase()
    if (!isMedia && upperMethod in setOf("POST", "PATCH", "DELETE", "PUT")) {
      return Result.failure(SecurityException("Redirect refused for $upperMethod request"))
    }
    if (locationHeader.isNullOrBlank()) {
      return Result.failure(SecurityException("Redirect missing Location header"))
    }
    val resolved = fromUrl.resolve(locationHeader.trim())
      ?: return Result.failure(SecurityException("Invalid redirect target"))
    val allowed = if (isMedia) isAllowedMediaUrl(resolved) else isAllowedApiUrl(resolved)
    if (!allowed) {
      return Result.failure(SecurityException("Disallowed redirect target: ${resolved.host}"))
    }
    return Result.success(resolved)
  }

  private fun hasSafeMediaPath(encodedPath: String): Boolean {
    if (!encodedPath.startsWith("/data/")) return false
    val lower = encodedPath.lowercase()
    if (".." in lower || "%2e" in lower || "%5c" in lower || "\\" in lower || "%2f" in lower) {
      return false
    }
    return true
  }
}
