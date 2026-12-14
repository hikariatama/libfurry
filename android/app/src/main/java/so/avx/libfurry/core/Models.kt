package so.avx.libfurry.core

import kotlinx.serialization.Serializable
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonElement
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.booleanOrNull
import kotlinx.serialization.json.doubleOrNull
import kotlinx.serialization.json.intOrNull
import kotlinx.serialization.json.longOrNull

const val DEFAULT_SEARCH_QUERY = "order:hot"
const val SEARCH_PAGE_SIZE = 160
const val DEFAULT_COLUMNS = 3
const val MIN_COLUMNS = 2
const val MAX_COLUMNS = 5

@Serializable
enum class GridStyle { APPLE, SQUARE, MASONRY }

@Serializable
enum class ThemeMode { SYSTEM, DARK, LIGHT }

@Serializable
enum class RatingFilter { ALL, SAFE, QUESTIONABLE, EXPLICIT }

@Serializable
data class Post(
  val id: Long,
  val width: Int = 1,
  val height: Int = 1,
  val fileExt: String = "",
  val fileUrl: String = "",
  val fileMd5: String = "",
  val sampleUrl: String = "",
  val previewUrl: String = "",
  val previewWebp: String = "",
  val tags: String = "",
  val pools: String = "",
  val rating: String = "e",
  val score: Int = 0,
  val favCount: Int = 0,
  val size: Long = 0L,
  val uploaderId: Long = 0L,
  val uploader: String = "",
  val flags: String = "",
  val duration: Double = -1.0,
  val isFavorited: Boolean = false,
  val vote: Int = 0,
) {
  val ratio: Float
    get() = if (width > 0 && height > 0) (width.toFloat() / height.toFloat()).coerceIn(0.35f, 2.8f) else 1f

  val isVideo: Boolean
    get() = fileExt.lowercase() in setOf("webm", "mp4", "mkv", "mov")

  val isAnimation: Boolean
    get() = fileExt.lowercase() in setOf("gif", "apng")

  val isMotion: Boolean
    get() = isVideo || isAnimation

  val hasPreview: Boolean
    get() = previewWebp.isNotEmpty() || previewUrl.isNotEmpty() || sampleUrl.isNotEmpty()

  val bestThumbUrl: String
    get() = previewWebp.ifEmpty { previewUrl.ifEmpty { sampleUrl } }

  val bestSampleUrl: String
    get() = sampleUrl.ifEmpty { previewUrl.ifEmpty { fileUrl } }

  val isReacted: Boolean
    get() = vote == 1 || isFavorited

  companion object {
    fun fromApiJson(obj: JsonObject): Post? {
      val id = obj.long("id") ?: return null
      // Supports e621 v2 thumbnail mode (flat fields), v2 full post (`files`/`stats`), and legacy v1 (`file`/`sample`/`preview`).
      val filesV2 = obj["files"] as? JsonObject
      val metaV2 = filesV2?.get("meta") as? JsonObject
      val origV2 = filesV2?.get("original") as? JsonObject
      val sampleV2 = filesV2?.get("sample") as? JsonObject
      val previewV2 = filesV2?.get("preview") as? JsonObject
      val statsV2 = obj["stats"] as? JsonObject

      val fileV1 = obj["file"] as? JsonObject
      val sampleV1 = obj["sample"] as? JsonObject
      val previewV1 = obj["preview"] as? JsonObject
      val scoreObj = (statsV2?.get("score") as? JsonObject) ?: (obj["score"] as? JsonObject)

      val ext = obj.str("file_ext")
        .ifEmpty { metaV2?.str("ext").orEmpty() }
        .ifEmpty { fileV1?.str("ext").orEmpty() }
        .lowercase()
      val fileUrl = obj.str("file_url")
        .ifEmpty { origV2?.str("url").orEmpty() }
        .ifEmpty { fileV1?.str("url").orEmpty() }
      val fileMd5 = obj.str("md5")
        .ifEmpty { metaV2?.str("md5").orEmpty() }
        .ifEmpty { fileV1?.str("md5").orEmpty() }
      val width = obj.int("width")
        ?: origV2?.int("width")
        ?: fileV1?.int("width")
        ?: sampleV2?.int("width")
        ?: sampleV1?.int("width")
        ?: previewV2?.int("width")
        ?: previewV1?.int("width")
        ?: 1
      val height = obj.int("height")
        ?: origV2?.int("height")
        ?: fileV1?.int("height")
        ?: sampleV2?.int("height")
        ?: sampleV1?.int("height")
        ?: previewV2?.int("height")
        ?: previewV1?.int("height")
        ?: 1
      val size = obj.long("size") ?: metaV2?.long("size") ?: fileV1?.long("size") ?: 0L

      val sampleUrl = obj.str("sample_url")
        .ifEmpty { sampleV2?.str("jpg").orEmpty() }
        .ifEmpty { sampleV2?.str("webp").orEmpty() }
        .ifEmpty { sampleV1?.str("url").orEmpty() }
      val previewUrl = obj.str("preview_url")
        .ifEmpty { previewV2?.str("jpg").orEmpty() }
        .ifEmpty { previewV1?.str("url").orEmpty() }
      val alternatesV1 = sampleV1?.get("alternates") as? JsonObject
      val webpUrl = obj.str("preview_webp")
        .ifEmpty { previewV2?.str("webp").orEmpty() }
        .ifEmpty {
          (alternatesV1?.get("webp") as? JsonObject)?.str("url")
            ?: ((alternatesV1?.get("samples") as? JsonObject)?.get("webp") as? JsonObject)?.str("url")
            ?: ""
        }

      val allTags = when (val t = obj["tags"]) {
        is JsonPrimitive -> t.primitiveStr()
        is JsonArray -> t.mapNotNull { it.primitiveStr().takeIf(String::isNotEmpty) }.joinToString(" ")
        is JsonObject -> buildList {
          t.values.forEach { elem ->
            (elem as? JsonArray)?.forEach { item ->
              val s = item.primitiveStr()
              if (s.isNotEmpty()) add(s)
            }
          }
        }.joinToString(" ")
        else -> ""
      }

      val pools = when (val p = obj["pools"]) {
        is JsonArray -> p.mapNotNull { it.primitiveStr().takeIf(String::isNotEmpty) }.joinToString(" ")
        is JsonPrimitive -> p.primitiveStr()
        else -> ""
      }

      val flags = when (val f = obj["flags"]) {
        is JsonPrimitive -> f.primitiveStr()
        is JsonObject -> buildList {
          f.forEach { (k, v) ->
            if ((v as? JsonPrimitive)?.booleanOrNull == true) add(k)
          }
        }.joinToString(" ")
        else -> ""
      }

      val score = scoreObj?.int("total") ?: obj.int("score") ?: 0
      val favCount = statsV2?.int("fav_count") ?: obj.int("fav_count") ?: 0
      val rating = obj.str("rating").ifEmpty { "e" }.lowercase()
      val uploaderId = obj.long("uploader_id") ?: 0L
      val uploader = obj.str("uploader").ifEmpty { obj.str("uploader_name") }
      val duration = obj.double("duration") ?: metaV2?.double("duration") ?: -1.0
      val isFav = statsV2?.bool("is_favorited") ?: obj.bool("is_favorited") ?: false
      val vote = statsV2?.int("vote") ?: obj.int("vote") ?: 0

      return Post(
        id = id,
        width = width.coerceAtLeast(1),
        height = height.coerceAtLeast(1),
        fileExt = ext,
        fileUrl = fileUrl,
        fileMd5 = fileMd5,
        sampleUrl = sampleUrl,
        previewUrl = previewUrl,
        previewWebp = webpUrl,
        tags = allTags,
        pools = pools,
        rating = rating,
        score = score,
        favCount = favCount,
        size = size,
        uploaderId = uploaderId,
        uploader = uploader,
        flags = flags,
        duration = duration,
        isFavorited = isFav,
        vote = vote,
      )
    }
  }
}

data class PostDetail(
  val id: Long,
  val fileUrl: String = "",
  val fileExt: String = "",
  val fileSize: Long = 0L,
  val fileMd5: String = "",
  val sampleUrl: String = "",
  val previewUrl: String = "",
  val tagsByCategory: Map<String, List<String>> = emptyMap(),
  val pools: List<Long> = emptyList(),
  val uploader: String = "",
  val createdAt: String = "",
  val favCount: Int = 0,
  val commentCount: Int = 0,
  val score: Int = 0,
  val duration: Double = -1.0,
  val sources: List<String> = emptyList(),
) {
  companion object {
    fun fromApiJson(obj: JsonObject): PostDetail? {
      val id = obj.long("id") ?: return null
      val filesV2 = obj["files"] as? JsonObject
      val metaV2 = filesV2?.get("meta") as? JsonObject
      val origV2 = filesV2?.get("original") as? JsonObject
      val sampleV2 = filesV2?.get("sample") as? JsonObject
      val previewV2 = filesV2?.get("preview") as? JsonObject
      val statsV2 = obj["stats"] as? JsonObject

      val fileV1 = obj["file"] as? JsonObject
      val sampleV1 = obj["sample"] as? JsonObject
      val previewV1 = obj["preview"] as? JsonObject
      val scoreObj = (statsV2?.get("score") as? JsonObject) ?: (obj["score"] as? JsonObject)

      val tagsMap = linkedMapOf<String, List<String>>()
      when (val t = obj["tags"]) {
        is JsonObject -> t.forEach { (cat, elem) ->
          val list = (elem as? JsonArray)?.mapNotNull { it.primitiveStr().takeIf(String::isNotEmpty) }.orEmpty()
          if (list.isNotEmpty()) tagsMap[cat] = list
        }
        is JsonArray -> {
          val list = t.mapNotNull { it.primitiveStr().takeIf(String::isNotEmpty) }
          if (list.isNotEmpty()) tagsMap["general"] = list
        }
        else -> Unit
      }
      val pools = (obj["pools"] as? JsonArray)?.mapNotNull { it.primitiveStr().toLongOrNull() }.orEmpty()
      val sources = (obj["sources"] as? JsonArray)?.mapNotNull { it.primitiveStr().takeIf(String::isNotEmpty) }.orEmpty()

      return PostDetail(
        id = id,
        fileUrl = origV2?.str("url").orEmpty().ifEmpty { fileV1?.str("url").orEmpty() },
        fileExt = metaV2?.str("ext").orEmpty().ifEmpty { fileV1?.str("ext").orEmpty() }.lowercase(),
        fileSize = metaV2?.long("size") ?: fileV1?.long("size") ?: 0L,
        fileMd5 = metaV2?.str("md5").orEmpty().ifEmpty { fileV1?.str("md5").orEmpty() },
        sampleUrl = sampleV2?.str("jpg").orEmpty()
          .ifEmpty { sampleV2?.str("webp").orEmpty() }
          .ifEmpty { sampleV1?.str("url").orEmpty() },
        previewUrl = previewV2?.str("jpg").orEmpty()
          .ifEmpty { previewV2?.str("webp").orEmpty() }
          .ifEmpty { previewV1?.str("url").orEmpty() },
        tagsByCategory = tagsMap,
        pools = pools,
        uploader = obj.str("uploader_name").ifEmpty { obj.str("uploader") },
        createdAt = obj.str("created_at"),
        favCount = statsV2?.int("fav_count") ?: obj.int("fav_count") ?: 0,
        commentCount = statsV2?.int("comment_count") ?: obj.int("comment_count") ?: 0,
        score = scoreObj?.int("total") ?: obj.int("score") ?: 0,
        duration = metaV2?.double("duration") ?: obj.double("duration") ?: -1.0,
        sources = sources,
      )
    }
  }
}

data class TagSuggestion(
  val id: Long,
  val name: String,
  val postCount: Long,
  val category: Int,
) {
  companion object {
    fun fromApiJson(obj: JsonObject): TagSuggestion? {
      val name = obj.str("name")
      if (name.isEmpty()) return null
      return TagSuggestion(
        id = obj.long("id") ?: 0L,
        name = name,
        postCount = obj.long("post_count") ?: 0L,
        category = obj.int("category") ?: 0,
      )
    }
  }
}

@Serializable
data class Credentials(
  val username: String,
  val apiKey: String,
) {
  val isValid: Boolean get() = username.isNotBlank() && apiKey.isNotBlank()
}

data class Profile(
  val id: Long,
  val name: String,
  val blacklistedTags: String,
) {
  val isValid: Boolean get() = id > 0L && name.isNotEmpty()

  companion object {
    fun fromApiJson(obj: JsonObject): Profile? {
      val id = obj.long("id") ?: return null
      val name = obj.str("name")
      if (name.isEmpty()) return null
      return Profile(
        id = id,
        name = name,
        blacklistedTags = obj.str("blacklisted_tags"),
      )
    }
  }
}

@Serializable
data class BlacklistRule(
  val text: String,
  val enabled: Boolean = true,
)

@Serializable
data class WatchedTag(
  val name: String,
  val unseen: List<Long> = emptyList(),
  val seen: List<Long> = emptyList(),
  val checkpoint: Long = 0L,
)

@Serializable
data class AppSettings(
  val columns: Int = DEFAULT_COLUMNS,
  val gridStyle: GridStyle = GridStyle.MASONRY,
  val themeMode: ThemeMode = ThemeMode.SYSTEM,
  val ratingFilter: RatingFilter = RatingFilter.ALL,
  val blacklistPaused: Boolean = false,
  val disabledBlacklist: List<String> = emptyList(),
  val history: List<String> = emptyList(),
  val watched: List<WatchedTag> = emptyList(),
  val autoCheckUpdates: Boolean = true,
)

enum class DownloadStatus { WAITING, RUNNING, COMPLETE, FAILED, CANCELLED }

data class DownloadJob(
  val id: String,
  val postId: Long,
  val combined: Boolean = false,
  val status: DownloadStatus = DownloadStatus.WAITING,
  val fraction: Float = 0f,
  val receivedBytes: Long = 0L,
  val totalBytes: Long = 0L,
  val message: String = "",
)

data class GallerySlot(
  val post: Post,
  val bypassedBlacklistRules: List<String> = emptyList(),
)

private fun JsonObject.str(key: String): String = this[key]?.primitiveStr().orEmpty()
private fun JsonObject.int(key: String): Int? = (this[key] as? JsonPrimitive)?.intOrNull
private fun JsonObject.long(key: String): Long? = (this[key] as? JsonPrimitive)?.longOrNull
private fun JsonObject.double(key: String): Double? = (this[key] as? JsonPrimitive)?.doubleOrNull
private fun JsonObject.bool(key: String): Boolean? = (this[key] as? JsonPrimitive)?.booleanOrNull
private fun JsonElement.primitiveStr(): String {
  val p = this as? JsonPrimitive ?: return ""
  return if (p.isString) p.content else p.content.takeIf { it != "null" }.orEmpty()
}
