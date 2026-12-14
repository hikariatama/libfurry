package so.avx.libfurry.core

object SearchLogic {
  private val WS_RE = Regex("""\s+""")
  private val RATING_TOKEN_RE = Regex("""(^|\s)-?~?rating:\S+""", RegexOption.IGNORE_CASE)
  private val ORDER_TOKEN_RE = Regex("""(^|\s)order:\S+""", RegexOption.IGNORE_CASE)
  private val REACTED_RE = Regex("""(^|\s)~?(fav|favoritedby|voted|votedup|voteddown):""", RegexOption.IGNORE_CASE)

  fun composeSearchQuery(input: String, rating: RatingFilter): String {
    val trimmed = input.trim().replace(WS_RE, " ")
    val base = if (trimmed.isEmpty()) DEFAULT_SEARCH_QUERY else trimmed
    val ratingTag = when (rating) {
      RatingFilter.ALL -> ""
      RatingFilter.SAFE -> "rating:s"
      RatingFilter.QUESTIONABLE -> "rating:q"
      RatingFilter.EXPLICIT -> "rating:e"
    }
    if (ratingTag.isEmpty() || RATING_TOKEN_RE.containsMatchIn(base)) {
      return base.take(1000).trim()
    }
    val maxBase = (1000 - ratingTag.length - 1).coerceAtLeast(0)
    val clipped = base.take(maxBase).trimEnd()
    return if (clipped.isEmpty()) ratingTag else "$clipped $ratingTag"
  }

  fun requestsReactedPosts(query: String): Boolean = REACTED_RE.containsMatchIn(query)

  fun shouldDimReactedSlot(slotReacted: Boolean, submittedQuery: String): Boolean =
    slotReacted && !requestsReactedPosts(submittedQuery)

  fun cursorAfter(query: String, currentCursor: String, rawPosts: List<Post>): String? {
    if (rawPosts.size < SEARCH_PAGE_SIZE) return null
    val usesNumbered = ORDER_TOKEN_RE.containsMatchIn(query)
    if (usesNumbered) {
      val pageNum = if (currentCursor.isEmpty()) 1 else currentCursor.toIntOrNull() ?: return null
      val next = pageNum + 1
      return if (next in 2..750) next.toString() else null
    }
    val minId = rawPosts.minOfOrNull { it.id } ?: return null
    if (currentCursor.startsWith("b")) {
      val prevBound = currentCursor.substring(1).toLongOrNull() ?: return null
      if (minId >= prevBound) return null
    }
    return "b$minId"
  }

  data class FilterResult(
    val visible: List<Post>,
    val rawCount: Int,
    val availableCount: Int,
    val blacklistedCount: Int,
    val reactedHiddenCount: Int,
  )

  fun filterSearchPosts(
    rawPosts: List<Post>,
    blacklist: CompiledBlacklist,
    submittedQuery: String,
    seenRawIds: MutableSet<Long>? = null,
  ): FilterResult {
    val allowReacted = requestsReactedPosts(submittedQuery)
    val visible = ArrayList<Post>(rawPosts.size)
    var available = 0
    var blacklisted = 0
    var reactedHidden = 0
    for (p in rawPosts) {
      if (seenRawIds != null && !seenRawIds.add(p.id)) continue
      if (!p.hasPreview) continue
      available++
      if (!blacklist.isAllowed(p)) {
        blacklisted++
        continue
      }
      if (!allowReacted && p.isReacted) {
        reactedHidden++
        continue
      }
      visible.add(p)
    }
    return FilterResult(
      visible = visible,
      rawCount = rawPosts.size,
      availableCount = available,
      blacklistedCount = blacklisted,
      reactedHiddenCount = reactedHidden,
    )
  }

  fun parsePoolIds(poolsString: String): List<Long> =
    poolsString.split(' ', ',', ';', '\t').mapNotNull { it.trim().toLongOrNull() }.distinct()
}
