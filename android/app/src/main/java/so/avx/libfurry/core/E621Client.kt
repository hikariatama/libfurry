package so.avx.libfurry.core

import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.intOrNull
import okhttp3.Credentials as OkCredentials
import okhttp3.FormBody
import okhttp3.HttpUrl
import okhttp3.HttpUrl.Companion.toHttpUrl
import okhttp3.OkHttpClient
import okhttp3.Request
import okhttp3.RequestBody
import java.io.IOException
import java.time.ZonedDateTime
import java.time.format.DateTimeFormatter
import java.util.concurrent.TimeUnit
import kotlin.math.max

/**
 * Serial rate-limited e621 API client (1100 ms minimum interval including 429/503 retries),
 * strict origin & redirect validation, and bounded response reading.
 */
class E621Client(
  val policy: NetworkPolicy = NetworkPolicy(),
  private val appVersion: String = "1.0.0",
  private val rateIntervalMs: Long = 1100L,
  private val nowMs: () -> Long = { System.currentTimeMillis() },
) {
  companion object {
    private const val MAX_API_BODY_BYTES = 16L * 1024L * 1024L
    private const val MAX_RETRIES = 2
  }

  private val json = Json { ignoreUnknownKeys = true; isLenient = true }
  private val schedulerMutex = Mutex()
  private var lastRequestEndedAtMs = 0L

  @Volatile
  private var credentials: Credentials? = null

  val httpClient: OkHttpClient = OkHttpClient.Builder()
    .followRedirects(false)
    .followSslRedirects(false)
    .connectTimeout(15, TimeUnit.SECONDS)
    .readTimeout(25, TimeUnit.SECONDS)
    .writeTimeout(20, TimeUnit.SECONDS)
    .build()

  val userAgent: String = "libfurry/$appVersion (Android; by hikariatama)"

  fun setCredentials(creds: Credentials?) {
    credentials = creds?.takeIf { it.isValid }
  }

  private fun apiBaseUrl(): HttpUrl =
    policy.apiOriginOverride ?: NetworkPolicy.DEFAULT_API_BASE.toHttpUrl()

  suspend fun search(query: String, cursor: String = ""): Result<List<Post>> = runCatching {
    val builder = apiBaseUrl().newBuilder()
      .addPathSegment("posts.json")
      .addQueryParameter("limit", SEARCH_PAGE_SIZE.toString())
      .addQueryParameter("tags", query)
      .addQueryParameter("v2", "true")
      .addQueryParameter("mode", "thumbnail")
    if (cursor.isNotEmpty()) builder.addQueryParameter("page", cursor)
    val body = executeApi("GET", builder.build())
    val elem = json.parseToJsonElement(body)
    val arr = when (elem) {
      is JsonArray -> elem
      is JsonObject -> elem["posts"] as? JsonArray ?: error("Unexpected posts response from e621")
      else -> error("Unexpected posts response from e621")
    }
    arr.mapNotNull { (it as? JsonObject)?.let(Post::fromApiJson) }
  }

  suspend fun postDetail(postId: Long): Result<PostDetail> = runCatching {
    val url = apiBaseUrl().newBuilder()
      .addPathSegment("posts")
      .addPathSegment("$postId.json")
      .build()
    val body = executeApi("GET", url)
    val root = json.parseToJsonElement(body) as? JsonObject ?: error("Invalid post detail response")
    val postObj = root["post"] as? JsonObject ?: root
    PostDetail.fromApiJson(postObj) ?: error("Invalid post detail response")
  }

  suspend fun autocomplete(prefix: String): Result<List<TagSuggestion>> = runCatching {
    val url = apiBaseUrl().newBuilder()
      .addPathSegment("tags")
      .addPathSegment("autocomplete.json")
      .addQueryParameter("search[name_matches]", prefix)
      .build()
    val body = executeApi("GET", url)
    val elem = json.parseToJsonElement(body)
    val arr = when (elem) {
      is JsonArray -> elem
      is JsonObject -> elem["tags"] as? JsonArray ?: JsonArray(emptyList())
      else -> JsonArray(emptyList())
    }
    arr.mapNotNull { (it as? JsonObject)?.let(TagSuggestion::fromApiJson) }
  }

  suspend fun validateCredentials(creds: Credentials): Result<Profile> = runCatching {
    val url = apiBaseUrl().newBuilder()
      .addPathSegment("users")
      .addPathSegment("me.json")
      .build()
    val body = executeApi("GET", url, overrideCreds = creds)
    val root = json.parseToJsonElement(body) as? JsonObject ?: error("Invalid account response")
    val profile = Profile.fromApiJson(root) ?: error("Invalid account response")
    if (!profile.name.equals(creds.username, ignoreCase = true)) {
      error("Account username mismatch")
    }
    profile
  }

  suspend fun votePost(postId: Long, score: Int): Result<Int> = runCatching {
    val url = apiBaseUrl().newBuilder()
      .addPathSegment("posts")
      .addPathSegment("$postId")
      .addPathSegment("votes.json")
      .build()
    val form = FormBody.Builder()
      .add("score", score.toString())
      .add("no_unvote", "false")
      .build()
    val body = executeApi("POST", url, body = form)
    val obj = json.parseToJsonElement(body) as? JsonObject ?: return@runCatching 0
    (obj["our_score"] as? JsonPrimitive)?.intOrNull ?: 0
  }

  suspend fun favoritePost(postId: Long, favorite: Boolean): Result<Unit> = runCatching {
    if (favorite) {
      val url = apiBaseUrl().newBuilder().addPathSegment("favorites.json").build()
      val form = FormBody.Builder().add("post_id", postId.toString()).build()
      executeApi("POST", url, body = form)
    } else {
      val url = apiBaseUrl().newBuilder()
        .addPathSegment("favorites")
        .addPathSegment("$postId.json")
        .build()
      executeApi("DELETE", url)
    }
  }

  suspend fun updateBlacklist(userId: Long, activeBlacklistText: String): Result<Unit> = runCatching {
    val url = apiBaseUrl().newBuilder()
      .addPathSegment("users")
      .addPathSegment("$userId.json")
      .build()
    val form = FormBody.Builder()
      .add("user[blacklisted_tags]", activeBlacklistText)
      .build()
    executeApi("PATCH", url, body = form)
  }

  private suspend fun executeApi(
    method: String,
    initialUrl: HttpUrl,
    body: RequestBody? = null,
    overrideCreds: Credentials? = null,
  ): String = schedulerMutex.withLock {
    val creds = overrideCreds ?: credentials
    var attempt = 0
    while (true) {
      val elapsed = nowMs() - lastRequestEndedAtMs
      if (lastRequestEndedAtMs > 0 && elapsed < rateIntervalMs) {
        delay(rateIntervalMs - elapsed)
      }
      var currentUrl = initialUrl
      var hops = 0
      var responseCode = 0
      var retryAfterMs = 0L
      var responseText = ""
      var ioError: IOException? = null

      withContext(Dispatchers.IO) {
        while (true) {
          if (!policy.isAllowedApiUrl(currentUrl)) {
            throw SecurityException("Disallowed API URL: ${currentUrl.host}")
          }
          val reqBuilder = Request.Builder()
            .url(currentUrl)
            .header("User-Agent", userAgent)
            .header("Accept", "application/json")
          if (creds != null && creds.isValid) {
            reqBuilder.header("Authorization", OkCredentials.basic(creds.username, creds.apiKey))
          }
          when (method.uppercase()) {
            "GET" -> reqBuilder.get()
            "POST" -> reqBuilder.post(body ?: FormBody.Builder().build())
            "PATCH" -> reqBuilder.patch(body ?: FormBody.Builder().build())
            "DELETE" -> if (body != null) reqBuilder.delete(body) else reqBuilder.delete()
            else -> error("Unsupported HTTP method: $method")
          }
          try {
            httpClient.newCall(reqBuilder.build()).execute().use { resp ->
              responseCode = resp.code
              if (responseCode in setOf(301, 302, 303, 307, 308)) {
                val nextUrl = policy.validateRedirect(
                  fromUrl = currentUrl,
                  locationHeader = resp.header("Location"),
                  method = method,
                  isMedia = false,
                  hopCount = hops,
                ).getOrThrow()
                currentUrl = nextUrl
                hops++
                return@use
              }
              if (responseCode == 429 || responseCode == 503) {
                retryAfterMs = parseRetryAfterMs(resp.header("Retry-After"))
              }
              val source = resp.body?.source()
              if (source != null) {
                val buf = okio.Buffer()
                var total = 0L
                while (true) {
                  val read = source.read(buf, 8192L)
                  if (read == -1L) break
                  total += read
                  if (total > MAX_API_BODY_BYTES) {
                    throw IOException("API response exceeded size limit")
                  }
                }
                responseText = buf.readUtf8()
              }
              return@withContext
            }
          } catch (e: IOException) {
            ioError = e
            return@withContext
          }
        }
      }

      lastRequestEndedAtMs = nowMs()

      if (ioError != null) throw ioError!!
      if (responseCode in 200..299) return@withLock responseText
      if ((responseCode == 429 || responseCode == 503) && attempt < MAX_RETRIES) {
        attempt++
        val waitMs = max(rateIntervalMs, retryAfterMs)
        delay(waitMs)
        continue
      }
      if (responseCode == 401 || responseCode == 403) {
        throw IOException("Authentication failed (HTTP $responseCode)")
      }
      throw IOException("API request failed (HTTP $responseCode)")
    }
    @Suppress("UNREACHABLE_CODE")
    ""
  }

  internal fun parseRetryAfterMs(header: String?): Long {
    if (header.isNullOrBlank()) return rateIntervalMs
    val trimmed = header.trim()
    trimmed.toLongOrNull()?.let { secs ->
      return (secs.coerceIn(1L, 30L) * 1000L)
    }
    return runCatching {
      val parsed = ZonedDateTime.parse(trimmed, DateTimeFormatter.RFC_1123_DATE_TIME)
      val delta = parsed.toInstant().toEpochMilli() - nowMs()
      delta.coerceIn(rateIntervalMs, 30_000L)
    }.getOrDefault(rateIntervalMs)
  }
}
