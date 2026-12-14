package so.avx.libfurry.core

/**
 * Pre-compiled e621 blacklist engine with full parity with desktop/core/src/blacklist.cpp:
 * - Wildcards (* and ?) with linear-memory two-pointer glob matching (zero ReDoS)
 * - Negation (-tag), OR-optional (~tag), inline # comments
 * - Metatags (rating, type, status, user/uploader/userid, pool, score, favcount, width, height, id, filesize, tagcount, fav)
 * - Inactive-rule compilation & rule matching for highlighting bypassed tiles when paused or rules disabled.
 */
class CompiledBlacklist private constructor(
  private val rules: List<Rule>,
) {
  enum class TermKind(val cost: Int) {
    RATING(0), TYPE(0), SCORE(0), FAV_COUNT(0), WIDTH(0), HEIGHT(0), ID(0), FILE_SIZE(0), USER_ID(0), FAV_BOOL(0), TAG_COUNT(0),
    USER_NAME(1), STATUS(1), POOL(1),
    TAG(2),
    WILDCARD_PREFIX(3), WILDCARD_SUFFIX(3), WILDCARD_CONTAINS(3),
    WILDCARD(4),
  }

  data class NumericExpr(
    val op: Op = Op.INVALID,
    val low: Double = 0.0,
    val high: Double = 0.0,
    val hasLow: Boolean = false,
    val hasHigh: Boolean = false,
  ) {
    enum class Op { INVALID, EQ, GT, LT, GE, LE, RANGE }

    fun matches(actual: Double): Boolean = when (op) {
      Op.INVALID -> false
      Op.EQ -> actual == low
      Op.GT -> actual > low
      Op.LT -> actual < low
      Op.GE -> actual >= low
      Op.LE -> actual <= low
      Op.RANGE -> (!hasLow || actual >= low) && (!hasHigh || actual <= high)
    }
  }

  data class Term(
    val kind: TermKind,
    val negated: Boolean = false,
    val optional: Boolean = false,
    val literal: String = "",
    val numExpr: NumericExpr = NumericExpr(),
    val boolExpected: Boolean = false,
  )

  data class Rule(
    val rawText: String,
    val terms: List<Term>,
  )

  val isEmpty: Boolean get() = rules.isEmpty()

  fun isAllowed(post: Post): Boolean {
    if (rules.isEmpty()) return true
    val tags = tokenizeTags(post.tags)
    val lowerExt = post.fileExt.lowercase()
    for (rule in rules) {
      if (ruleMatches(rule, post, tags, lowerExt)) return false
    }
    return true
  }

  fun matchingRules(post: Post): List<String> {
    if (rules.isEmpty()) return emptyList()
    val tags = tokenizeTags(post.tags)
    val lowerExt = post.fileExt.lowercase()
    val out = ArrayList<String>()
    for (rule in rules) {
      if (ruleMatches(rule, post, tags, lowerExt)) out.add(rule.rawText)
    }
    return out
  }

  companion object {
    val EMPTY = CompiledBlacklist(emptyList())
    private val COMMENT_RE = Regex("""\s+#""")
    private val WS_RE = Regex("""\s+""")

    fun compile(rules: List<BlacklistRule>): CompiledBlacklist =
      compileFiltered(rules, includeEnabled = true, includeDisabled = false)

    fun compileInactive(rules: List<BlacklistRule>, blacklistPaused: Boolean): CompiledBlacklist =
      compileFiltered(rules, includeEnabled = blacklistPaused, includeDisabled = true)

    private fun compileFiltered(
      rules: List<BlacklistRule>,
      includeEnabled: Boolean,
      includeDisabled: Boolean,
    ): CompiledBlacklist {
      val compiledRules = ArrayList<Rule>()
      for (r in rules) {
        if (if (r.enabled) !includeEnabled else !includeDisabled) continue
        var expr = r.text
        val cm = COMMENT_RE.find(expr)
        if (cm != null) expr = expr.substring(0, cm.range.first)
        expr = expr.trim()
        if (expr.isEmpty() || expr.startsWith("#")) continue

        val seen = HashSet<String>()
        val terms = ArrayList<Term>()
        for (raw in expr.split(WS_RE)) {
          if (raw.isEmpty()) continue
          val norm = raw.lowercase()
          if (!seen.add(norm)) continue
          var p = 0
          var negated = false
          var optional = false
          while (p < norm.length && (norm[p] == '-' || norm[p] == '~')) {
            if (norm[p] == '-') negated = true
            if (norm[p] == '~') optional = true
            p++
          }
          val value = norm.substring(p)
          if (value.isEmpty()) continue
          terms.add(compileTerm(value, negated, optional))
        }
        if (terms.isNotEmpty()) {
          terms.sortWith(compareBy<Term> { it.optional }.thenBy { it.kind.cost })
          compiledRules.add(Rule(rawText = r.text.trim(), terms = terms))
        }
      }
      return CompiledBlacklist(compiledRules)
    }

    private fun parseMetric(raw: String, allowUnits: Boolean): Double? {
      var s = raw.trim().lowercase()
      if (s.isEmpty()) return null
      var mult = 1.0
      when {
        s.endsWith("kb") -> {
          if (!allowUnits) return null
          mult = 1024.0
          s = s.dropLast(2)
        }
        s.endsWith("mb") -> {
          if (!allowUnits) return null
          mult = 1024.0 * 1024.0
          s = s.dropLast(2)
        }
        s.endsWith("b") -> {
          if (!allowUnits) return null
          s = s.dropLast(1)
        }
      }
      val num = s.toDoubleOrNull() ?: return null
      val scaled = num * mult
      return scaled.takeIf { it.isFinite() }
    }

    private fun parseNumericExpr(expr: String, allowUnits: Boolean): NumericExpr {
      val dots = expr.indexOf("..")
      if (dots >= 0) {
        if (expr.indexOf("..", dots + 2) >= 0) return NumericExpr()
        val left = expr.substring(0, dots)
        val right = expr.substring(dots + 2)
        var hasLow = false
        var low = 0.0
        var hasHigh = false
        var high = 0.0
        if (left.isNotEmpty()) {
          low = parseMetric(left, allowUnits) ?: return NumericExpr()
          hasLow = true
        }
        if (right.isNotEmpty()) {
          high = parseMetric(right, allowUnits) ?: return NumericExpr()
          hasHigh = true
        }
        if (!hasLow && !hasHigh) return NumericExpr()
        return NumericExpr(NumericExpr.Op.RANGE, low, high, hasLow, hasHigh)
      }
      val (op, rest) = when {
        expr.startsWith(">=") || expr.startsWith("=>") -> NumericExpr.Op.GE to expr.substring(2)
        expr.startsWith("<=") || expr.startsWith("=<") -> NumericExpr.Op.LE to expr.substring(2)
        expr.startsWith(">") -> NumericExpr.Op.GT to expr.substring(1)
        expr.startsWith("<") -> NumericExpr.Op.LT to expr.substring(1)
        expr.startsWith("=") -> NumericExpr.Op.EQ to expr.substring(1)
        else -> NumericExpr.Op.EQ to expr
      }
      val v = parseMetric(rest, allowUnits) ?: return NumericExpr()
      return NumericExpr(op = op, low = v, hasLow = true)
    }

    private fun collapseStars(pat: String): String {
      val sb = StringBuilder(pat.length)
      var prevStar = false
      for (ch in pat) {
        if (ch == '*') {
          if (!prevStar) sb.append(ch)
          prevStar = true
        } else {
          sb.append(ch)
          prevStar = false
        }
      }
      return sb.toString()
    }

    private fun matchGlob(text: String, pat: String): Boolean {
      var ti = 0
      var pi = 0
      var starIdx = -1
      var matchIdx = 0
      val tn = text.length
      val pn = pat.length
      while (ti < tn) {
        when {
          pi < pn && (pat[pi] == '?' || pat[pi] == text[ti]) -> { ti++; pi++ }
          pi < pn && pat[pi] == '*' -> { starIdx = pi++; matchIdx = ti }
          starIdx >= 0 -> { pi = starIdx + 1; ti = ++matchIdx }
          else -> return false
        }
      }
      while (pi < pn && pat[pi] == '*') pi++
      return pi == pn
    }

    private fun compileTerm(value: String, negated: Boolean, optional: Boolean): Term {
      val sep = value.indexOf(':')
      if (sep >= 0) {
        val field = value.substring(0, sep)
        val wanted = value.substring(sep + 1)
        when (field) {
          "rating" -> {
            val lit = when (wanted) {
              "safe" -> "s"
              "questionable" -> "q"
              "explicit" -> "e"
              else -> wanted
            }
            return Term(TermKind.RATING, negated, optional, literal = lit)
          }
          "type" -> return Term(TermKind.TYPE, negated, optional, literal = wanted)
          "status" -> return Term(TermKind.STATUS, negated, optional, literal = wanted)
          "user", "username", "uploader" -> return if (wanted.startsWith("!")) {
            Term(TermKind.USER_ID, negated, optional, numExpr = parseNumericExpr(wanted.substring(1), false))
          } else {
            Term(TermKind.USER_NAME, negated, optional, literal = wanted)
          }
          "userid" -> return Term(TermKind.USER_ID, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "pool" -> return Term(TermKind.POOL, negated, optional, literal = wanted)
          "score" -> return Term(TermKind.SCORE, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "favcount" -> return Term(TermKind.FAV_COUNT, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "width" -> return Term(TermKind.WIDTH, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "height" -> return Term(TermKind.HEIGHT, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "id" -> return Term(TermKind.ID, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "filesize" -> return Term(TermKind.FILE_SIZE, negated, optional, numExpr = parseNumericExpr(wanted, true))
          "tagcount" -> return Term(TermKind.TAG_COUNT, negated, optional, numExpr = parseNumericExpr(wanted, false))
          "fav" -> if (wanted in setOf("me", "true", "false")) {
            return Term(TermKind.FAV_BOOL, negated, optional, boolExpected = wanted != "false")
          }
        }
      }
      if (value == "fav") {
        return Term(TermKind.FAV_BOOL, negated, optional, boolExpected = true)
      }
      if ('*' in value || '?' in value) {
        val collapsed = collapseStars(value)
        if ('?' !in collapsed) {
          val firstStar = collapsed.indexOf('*')
          val lastStar = collapsed.lastIndexOf('*')
          if (firstStar == collapsed.length - 1) {
            return Term(TermKind.WILDCARD_PREFIX, negated, optional, literal = collapsed.dropLast(1))
          }
          if (firstStar == 0 && lastStar == 0) {
            return Term(TermKind.WILDCARD_SUFFIX, negated, optional, literal = collapsed.substring(1))
          }
          if (firstStar == 0 && lastStar == collapsed.length - 1 && collapsed.indexOf('*', 1) == lastStar) {
            return Term(TermKind.WILDCARD_CONTAINS, negated, optional, literal = collapsed.substring(1, collapsed.length - 1))
          }
        }
        return Term(TermKind.WILDCARD, negated, optional, literal = collapsed)
      }
      return Term(TermKind.TAG, negated, optional, literal = value)
    }

    private fun tokenizeTags(raw: String): List<String> {
      if (raw.isEmpty()) return emptyList()
      return raw.lowercase().split(WS_RE).filter { it.isNotEmpty() }
    }

    private fun hasPoolToken(haystack: String, needle: String): Boolean {
      if (haystack.isEmpty()) return false
      return haystack.split(' ', ',', ';', '\t', '\n').any { it == needle }
    }

    private fun matchTerm(term: Term, post: Post, tags: List<String>, lowerExt: String): Boolean = when (term.kind) {
      TermKind.TAG -> tags.any { it == term.literal }
      TermKind.WILDCARD_PREFIX -> tags.any { it.startsWith(term.literal) }
      TermKind.WILDCARD_SUFFIX -> tags.any { it.endsWith(term.literal) }
      TermKind.WILDCARD_CONTAINS -> tags.any { it.contains(term.literal) }
      TermKind.WILDCARD -> tags.any { matchGlob(it, term.literal) }
      TermKind.RATING -> post.rating.equals(term.literal, ignoreCase = true)
      TermKind.TYPE -> when (term.literal) {
        "video" -> lowerExt in setOf("mp4", "webm", "mkv", "mov")
        "animation" -> lowerExt in setOf("gif", "apng")
        "image" -> lowerExt.isNotEmpty() && lowerExt !in setOf("swf", "mp4", "webm", "mkv", "mov", "gif", "apng")
        else -> lowerExt == term.literal
      }
      TermKind.STATUS -> post.flags.split(WS_RE).any { it.equals(term.literal, ignoreCase = true) }
      TermKind.USER_NAME -> post.uploader.equals(term.literal, ignoreCase = true)
      TermKind.USER_ID -> term.numExpr.matches(post.uploaderId.toDouble())
      TermKind.POOL -> hasPoolToken(post.pools, term.literal)
      TermKind.SCORE -> term.numExpr.matches(post.score.toDouble())
      TermKind.FAV_COUNT -> term.numExpr.matches(post.favCount.toDouble())
      TermKind.WIDTH -> term.numExpr.matches(post.width.toDouble())
      TermKind.HEIGHT -> term.numExpr.matches(post.height.toDouble())
      TermKind.ID -> term.numExpr.matches(post.id.toDouble())
      TermKind.FILE_SIZE -> term.numExpr.matches(post.size.toDouble())
      TermKind.TAG_COUNT -> term.numExpr.matches(tags.size.toDouble())
      TermKind.FAV_BOOL -> post.isFavorited == term.boolExpected
    }

    private fun ruleMatches(rule: Rule, post: Post, tags: List<String>, lowerExt: String): Boolean {
      var optCount = 0
      var optMatches = 0
      for (term in rule.terms) {
        val m = matchTerm(term, post, tags, lowerExt) != term.negated
        if (term.optional) {
          optCount++
          if (m) optMatches++
        } else if (!m) {
          return false
        }
      }
      return optCount == 0 || optMatches > 0
    }
  }
}

fun parseBlacklist(profileText: String, disabled: List<String>): List<BlacklistRule> {
  val active = ArrayList<String>()
  val activeSet = HashSet<String>()
  for (line in profileText.split('\n', '\r')) {
    val t = line.trim()
    val key = t.lowercase()
    if (t.isNotEmpty() && activeSet.add(key)) active.add(t)
  }
  val disabledSet = disabled.map { it.trim().lowercase() }.filter { it.isNotEmpty() }.toSet()
  val out = ArrayList<BlacklistRule>(active.size + disabled.size)
  for (t in active) {
    out.add(BlacklistRule(text = t, enabled = t.lowercase() !in disabledSet))
  }
  val addedDisabled = HashSet<String>()
  for (d in disabled) {
    val t = d.trim()
    val key = t.lowercase()
    if (t.isNotEmpty() && key !in activeSet && addedDisabled.add(key)) {
      out.add(BlacklistRule(text = t, enabled = false))
    }
  }
  return out
}

fun serializeActiveBlacklist(rules: List<BlacklistRule>): String =
  rules.filter { it.enabled && it.text.isNotBlank() }.joinToString("\n") { it.text.trim() }

fun disabledBlacklistTexts(rules: List<BlacklistRule>): List<String> =
  rules.filter { !it.enabled && it.text.isNotBlank() }.map { it.text.trim() }
