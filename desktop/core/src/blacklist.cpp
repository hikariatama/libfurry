#include "blacklist.h"

#include <QRegularExpression>
#include <QSet>
#include <QStringView>
#include <QVarLengthArray>
#include <algorithm>
#include <cmath>

namespace libfurry {

static std::optional<double> parseMetric(QStringView value, bool allowUnits) {
  QString s = value.toString().trimmed().toLower();
  if (s.isEmpty()) return std::nullopt;
  double mult = 1.0;
  if (s.endsWith(QLatin1String("kb"))) {
    if (!allowUnits) return std::nullopt;
    mult = 1024.0;
    s.chop(2);
  } else if (s.endsWith(QLatin1String("mb"))) {
    if (!allowUnits) return std::nullopt;
    mult = 1024.0 * 1024.0;
    s.chop(2);
  } else if (s.endsWith(QLatin1Char('b'))) {
    if (!allowUnits) return std::nullopt;
    s.chop(1);
  }
  bool ok = false;
  const double num = s.toDouble(&ok);
  const double scaled = num * mult;
  if (!ok || !std::isfinite(scaled)) return std::nullopt;
  return scaled;
}

static CompiledBlacklist::NumericExpr parseNumericExpr(const QString &expr, bool allowUnits) {
  CompiledBlacklist::NumericExpr out;
  const int dots = expr.indexOf(QLatin1String(".."));
  if (dots >= 0) {
    if (expr.indexOf(QLatin1String(".."), dots + 2) >= 0) return out;
    const QString left = expr.left(dots);
    const QString right = expr.mid(dots + 2);
    if (!left.isEmpty()) {
      auto v = parseMetric(left, allowUnits);
      if (!v) return out;
      out.hasLow = true;
      out.low = *v;
    }
    if (!right.isEmpty()) {
      auto v = parseMetric(right, allowUnits);
      if (!v) return out;
      out.hasHigh = true;
      out.high = *v;
    }
    if (!out.hasLow && !out.hasHigh) return out;
    out.op = CompiledBlacklist::NumericExpr::Op::Range;
    return out;
  }
  using Op = CompiledBlacklist::NumericExpr::Op;
  Op op = Op::Eq;
  QStringView rest(expr);
  if (expr.startsWith(QLatin1String(">=")) || expr.startsWith(QLatin1String("=>"))) {
    op = Op::Ge;
    rest = rest.mid(2);
  } else if (expr.startsWith(QLatin1String("<=")) || expr.startsWith(QLatin1String("=<"))) {
    op = Op::Le;
    rest = rest.mid(2);
  } else if (expr.startsWith(QLatin1Char('>'))) {
    op = Op::Gt;
    rest = rest.mid(1);
  } else if (expr.startsWith(QLatin1Char('<'))) {
    op = Op::Lt;
    rest = rest.mid(1);
  } else if (expr.startsWith(QLatin1Char('='))) {
    op = Op::Eq;
    rest = rest.mid(1);
  }
  auto v = parseMetric(rest, allowUnits);
  if (!v) return out;
  out.op = op;
  out.low = *v;
  out.hasLow = true;
  return out;
}

bool CompiledBlacklist::NumericExpr::matches(double actual) const {
  switch (op) {
    case Op::Invalid: return false;
    case Op::Eq: return actual == low;
    case Op::Gt: return actual > low;
    case Op::Lt: return actual < low;
    case Op::Ge: return actual >= low;
    case Op::Le: return actual <= low;
    case Op::Range:
      return (!hasLow || actual >= low) && (!hasHigh || actual <= high);
  }
  return false;
}

static QString collapseStars(const QString &pattern) {
  QString out;
  out.reserve(pattern.size());
  bool prevStar = false;
  for (QChar ch : pattern) {
    if (ch == QLatin1Char('*')) {
      if (!prevStar) out.append(ch);
      prevStar = true;
    } else {
      out.append(ch);
      prevStar = false;
    }
  }
  return out;
}

// Iterative two-pointer glob matcher supporting '*' and '?' in guaranteed O(N*M) worst-case (zero backtracking ReDoS).
static bool matchGlob(QStringView text, QStringView pat) {
  qsizetype ti = 0, pi = 0;
  qsizetype starIdx = -1, matchIdx = 0;
  const qsizetype tn = text.size(), pn = pat.size();
  while (ti < tn) {
    if (pi < pn && (pat[pi] == QLatin1Char('?') || pat[pi] == text[ti])) {
      ++ti;
      ++pi;
    } else if (pi < pn && pat[pi] == QLatin1Char('*')) {
      starIdx = pi++;
      matchIdx = ti;
    } else if (starIdx >= 0) {
      pi = starIdx + 1;
      ti = ++matchIdx;
    } else {
      return false;
    }
  }
  while (pi < pn && pat[pi] == QLatin1Char('*')) ++pi;
  return pi == pn;
}

static CompiledBlacklist::Term compileTerm(const QString &value, bool negated, bool optional) {
  CompiledBlacklist::Term t;
  t.negated = negated;
  t.optional = optional;
  const int sep = value.indexOf(QLatin1Char(':'));
  if (sep >= 0) {
    const QString field = value.left(sep);
    const QString wanted = value.mid(sep + 1);
    if (field == QLatin1String("rating")) {
      t.kind = CompiledBlacklist::TermKind::Rating;
      if (wanted == QLatin1String("safe")) t.literal = QStringLiteral("s");
      else if (wanted == QLatin1String("questionable")) t.literal = QStringLiteral("q");
      else if (wanted == QLatin1String("explicit")) t.literal = QStringLiteral("e");
      else t.literal = wanted;
      return t;
    }
    if (field == QLatin1String("type")) {
      t.kind = CompiledBlacklist::TermKind::Type;
      t.literal = wanted;
      return t;
    }
    if (field == QLatin1String("status")) {
      t.kind = CompiledBlacklist::TermKind::Status;
      t.literal = wanted;
      return t;
    }
    if (field == QLatin1String("user") || field == QLatin1String("username") || field == QLatin1String("uploader")) {
      if (wanted.startsWith(QLatin1Char('!'))) {
        t.kind = CompiledBlacklist::TermKind::UserId;
        t.numExpr = parseNumericExpr(wanted.mid(1), false);
      } else {
        t.kind = CompiledBlacklist::TermKind::UserName;
        t.literal = wanted;
      }
      return t;
    }
    if (field == QLatin1String("userid")) {
      t.kind = CompiledBlacklist::TermKind::UserId;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("pool")) {
      t.kind = CompiledBlacklist::TermKind::Pool;
      t.literal = wanted;
      return t;
    }
    if (field == QLatin1String("score")) {
      t.kind = CompiledBlacklist::TermKind::Score;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("favcount")) {
      t.kind = CompiledBlacklist::TermKind::FavCount;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("width")) {
      t.kind = CompiledBlacklist::TermKind::Width;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("height")) {
      t.kind = CompiledBlacklist::TermKind::Height;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("id")) {
      t.kind = CompiledBlacklist::TermKind::Id;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("filesize")) {
      t.kind = CompiledBlacklist::TermKind::FileSize;
      t.numExpr = parseNumericExpr(wanted, true);
      return t;
    }
    if (field == QLatin1String("tagcount")) {
      t.kind = CompiledBlacklist::TermKind::TagCount;
      t.numExpr = parseNumericExpr(wanted, false);
      return t;
    }
    if (field == QLatin1String("fav") && (wanted == QLatin1String("me") || wanted == QLatin1String("true") || wanted == QLatin1String("false"))) {
      t.kind = CompiledBlacklist::TermKind::FavBool;
      t.boolExpected = (wanted != QLatin1String("false"));
      return t;
    }
  }
  if (value == QLatin1String("fav")) {
    t.kind = CompiledBlacklist::TermKind::FavBool;
    t.boolExpected = true;
    return t;
  }
  if (value.contains(QLatin1Char('*')) || value.contains(QLatin1Char('?'))) {
    const QString collapsed = collapseStars(value);
    // Fast paths for common prefix (foo*), suffix (*foo), and substring (*foo*) wildcards.
    if (!collapsed.contains(QLatin1Char('?'))) {
      const int firstStar = collapsed.indexOf(QLatin1Char('*'));
      const int lastStar = collapsed.lastIndexOf(QLatin1Char('*'));
      if (firstStar == collapsed.size() - 1) {
        t.kind = CompiledBlacklist::TermKind::WildcardPrefix;
        t.literal = collapsed.left(collapsed.size() - 1);
        return t;
      }
      if (firstStar == 0 && lastStar == 0) {
        t.kind = CompiledBlacklist::TermKind::WildcardSuffix;
        t.literal = collapsed.mid(1);
        return t;
      }
      if (firstStar == 0 && lastStar == collapsed.size() - 1 && collapsed.indexOf(QLatin1Char('*'), 1) == lastStar) {
        t.kind = CompiledBlacklist::TermKind::WildcardContains;
        t.literal = collapsed.mid(1, collapsed.size() - 2);
        return t;
      }
    }
    t.kind = CompiledBlacklist::TermKind::Wildcard;
    t.literal = collapsed;
    return t;
  }
  t.kind = CompiledBlacklist::TermKind::Tag;
  t.literal = value;
  return t;
}

static int termCost(CompiledBlacklist::TermKind k);

CompiledBlacklist CompiledBlacklist::compileFiltered(const QVector<BlacklistRule> &rules, bool includeEnabled, bool includeDisabled) {
  CompiledBlacklist out;
  static const QRegularExpression kCommentRe(QStringLiteral("\\s+#"), QRegularExpression::UseUnicodePropertiesOption);
  static const QRegularExpression kWsRe(QStringLiteral("\\s+"), QRegularExpression::UseUnicodePropertiesOption);
  for (const auto &r : rules) {
    if (r.enabled ? !includeEnabled : !includeDisabled) continue;
    QString expr = r.text;
    const auto cm = kCommentRe.match(expr);
    if (cm.hasMatch()) expr = expr.left(cm.capturedStart());
    expr = expr.trimmed();
    if (expr.isEmpty() || expr.startsWith(QLatin1Char('#'))) continue;

    QSet<QString> seen;
    CompiledBlacklist::Rule compiled;
    compiled.rawText = r.text.trimmed();
    const QStringList tokens = expr.split(kWsRe, Qt::SkipEmptyParts);
    for (const QString &raw : tokens) {
      const QString norm = raw.toLower();
      if (seen.contains(norm)) continue;
      seen.insert(norm);
      int p = 0;
      bool negated = false, optional = false;
      while (p < norm.size() && (norm[p] == QLatin1Char('-') || norm[p] == QLatin1Char('~'))) {
        if (norm[p] == QLatin1Char('-')) negated = true;
        if (norm[p] == QLatin1Char('~')) optional = true;
        ++p;
      }
      const QString val = norm.mid(p);
      if (val.isEmpty()) continue;
      compiled.terms.push_back(compileTerm(val, negated, optional));
    }
    if (!compiled.terms.empty()) {
      // Order required cheap scalar terms before expensive wildcard/tag scans for early short-circuit!
      std::stable_sort(compiled.terms.begin(), compiled.terms.end(),
                       [](const CompiledBlacklist::Term &a, const CompiledBlacklist::Term &b) {
                         if (a.optional != b.optional) return !a.optional;
                         return termCost(a.kind) < termCost(b.kind);
                       });
      out.rules_.push_back(std::move(compiled));
    }
  }
  return out;
}

CompiledBlacklist CompiledBlacklist::compile(const QVector<BlacklistRule> &rules) {
  return compileFiltered(rules, true, false);
}

CompiledBlacklist CompiledBlacklist::compileInactive(const QVector<BlacklistRule> &rules, bool blacklistPaused) {
  return compileFiltered(rules, blacklistPaused, true);
}

static bool hasToken(QStringView haystack, const QString &needle) {
  const qsizetype n = haystack.size();
  qsizetype i = 0;
  while (i < n) {
    while (i < n && haystack[i].isSpace()) ++i;
    const qsizetype start = i;
    while (i < n && !haystack[i].isSpace()) ++i;
    if (i > start && haystack.sliced(start, i - start).compare(needle, Qt::CaseInsensitive) == 0) {
      return true;
    }
  }
  return false;
}

static bool hasPoolToken(QStringView haystack, const QString &needle) {
  const qsizetype n = haystack.size();
  qsizetype i = 0;
  auto isSep = [](QChar c) { return c.isSpace() || c == QLatin1Char(',') || c == QLatin1Char(';'); };
  while (i < n) {
    while (i < n && isSep(haystack[i])) ++i;
    const qsizetype start = i;
    while (i < n && !isSep(haystack[i])) ++i;
    if (i > start && haystack.sliced(start, i - start) == needle) return true;
  }
  return false;
}

static int termCost(CompiledBlacklist::TermKind k) {
  using K = CompiledBlacklist::TermKind;
  switch (k) {
    case K::Rating:
    case K::Type:
    case K::Score:
    case K::FavCount:
    case K::Width:
    case K::Height:
    case K::Id:
    case K::FileSize:
    case K::UserId:
    case K::FavBool:
    case K::TagCount:
      return 0;  // O(1) scalar check first
    case K::UserName:
    case K::Status:
    case K::Pool:
      return 1;
    case K::Tag:
      return 2;
    case K::WildcardPrefix:
    case K::WildcardSuffix:
    case K::WildcardContains:
      return 3;
    case K::Wildcard:
      return 4;
  }
  return 2;
}

static bool matchTerm(const CompiledBlacklist::Term &term, const Post &post,
                      const QVarLengthArray<QStringView, 64> &tags, const QString &lowerExt) {
  using K = CompiledBlacklist::TermKind;
  switch (term.kind) {
    case K::Tag:
      for (const auto &tag : tags) {
        if (tag == term.literal) return true;
      }
      return false;
    case K::WildcardPrefix:
      for (const auto &tag : tags) {
        if (tag.startsWith(term.literal)) return true;
      }
      return false;
    case K::WildcardSuffix:
      for (const auto &tag : tags) {
        if (tag.endsWith(term.literal)) return true;
      }
      return false;
    case K::WildcardContains:
      for (const auto &tag : tags) {
        if (tag.contains(term.literal)) return true;
      }
      return false;
    case K::Wildcard:
      for (const auto &tag : tags) {
        if (matchGlob(tag, term.literal)) return true;
      }
      return false;
    case K::Rating:
      return post.rating.compare(term.literal, Qt::CaseInsensitive) == 0;
    case K::Type:
      if (term.literal == QLatin1String("video")) {
        return lowerExt == QLatin1String("mp4") || lowerExt == QLatin1String("webm") ||
               lowerExt == QLatin1String("mkv") || lowerExt == QLatin1String("mov");
      }
      if (term.literal == QLatin1String("animation")) {
        return lowerExt == QLatin1String("gif") || lowerExt == QLatin1String("apng");
      }
      if (term.literal == QLatin1String("image")) {
        return !lowerExt.isEmpty() && lowerExt != QLatin1String("swf") &&
               lowerExt != QLatin1String("mp4") && lowerExt != QLatin1String("webm") &&
               lowerExt != QLatin1String("mkv") && lowerExt != QLatin1String("mov") &&
               lowerExt != QLatin1String("gif") && lowerExt != QLatin1String("apng");
      }
      return lowerExt == term.literal;
    case K::Status:
      return hasToken(post.flags, term.literal);
    case K::UserName:
      return post.uploader.compare(term.literal, Qt::CaseInsensitive) == 0;
    case K::UserId:
      return term.numExpr.matches(double(post.uploaderId));
    case K::Pool:
      return hasPoolToken(post.pools, term.literal);
    case K::Score:
      return term.numExpr.matches(double(post.score));
    case K::FavCount:
      return term.numExpr.matches(double(post.favCount));
    case K::Width:
      return term.numExpr.matches(double(post.width));
    case K::Height:
      return term.numExpr.matches(double(post.height));
    case K::Id:
      return term.numExpr.matches(double(post.id));
    case K::FileSize:
      return term.numExpr.matches(double(post.size));
    case K::TagCount:
      return term.numExpr.matches(double(tags.size()));
    case K::FavBool:
      return post.isFavorited == term.boolExpected;
  }
  return false;
}

static bool ruleMatchesPost(const CompiledBlacklist::Rule &rule, const Post &post,
                            const QVarLengthArray<QStringView, 64> &tags, const QString &lowerExt) {
  int optCount = 0;
  int optMatches = 0;
  for (const auto &term : rule.terms) {
    const bool m = matchTerm(term, post, tags, lowerExt) != term.negated;
    if (term.optional) {
      ++optCount;
      if (m) ++optMatches;
    } else if (!m) {
      return false;
    }
  }
  return optCount == 0 || optMatches > 0;
}

template <typename Fn>
static void withPreparedPost(const Post &post, Fn &&fn) {
  // Stack-allocated ASCII fast lowercase & zero-heap tag tokenization!
  const QChar *srcData = post.tags.constData();
  const qsizetype n = post.tags.size();
  QVarLengthArray<QChar, 512> lowerBuf(n);
  bool hasUpper = false;
  for (qsizetype k = 0; k < n; ++k) {
    const ushort u = srcData[k].unicode();
    if (u >= 'A' && u <= 'Z') {
      lowerBuf[k] = QChar(u + 32);
      hasUpper = true;
    } else if (u < 128) {
      lowerBuf[k] = srcData[k];
    } else {
      lowerBuf[k] = srcData[k].toLower();
      hasUpper = true;
    }
  }
  const QStringView tv = hasUpper ? QStringView(lowerBuf.constData(), n) : QStringView(srcData, n);

  QVarLengthArray<QStringView, 64> tags;
  qsizetype i = 0;
  while (i < n) {
    while (i < n && tv[i].isSpace()) ++i;
    const qsizetype start = i;
    while (i < n && !tv[i].isSpace()) ++i;
    if (i > start) tags.push_back(tv.sliced(start, i - start));
  }
  const QString lowerExt = post.fileExt.toLower();
  fn(tags, lowerExt);
}

bool CompiledBlacklist::isAllowed(const Post &post) const {
  if (rules_.empty()) return true;
  bool allowed = true;
  withPreparedPost(post, [&](const QVarLengthArray<QStringView, 64> &tags, const QString &lowerExt) {
    for (const auto &rule : rules_) {
      if (ruleMatchesPost(rule, post, tags, lowerExt)) {
        allowed = false;
        return;
      }
    }
  });
  return allowed;
}

QStringList CompiledBlacklist::matchingRules(const Post &post) const {
  QStringList matched;
  if (rules_.empty()) return matched;
  withPreparedPost(post, [&](const QVarLengthArray<QStringView, 64> &tags, const QString &lowerExt) {
    for (const auto &rule : rules_) {
      if (ruleMatchesPost(rule, post, tags, lowerExt)) {
        matched.push_back(rule.rawText);
      }
    }
  });
  return matched;
}

QVector<BlacklistRule> parseBlacklist(const QString &profileText, const QStringList &disabled) {
  QStringList active;
  QSet<QString> activeSet;
  for (const QString &line : profileText.split(QRegularExpression(QStringLiteral("\\r?\\n")))) {
    const QString t = line.trimmed();
    const QString key = t.toLower();
    if (!t.isEmpty() && !activeSet.contains(key)) {
      activeSet.insert(key);
      active.push_back(t);
    }
  }
  QSet<QString> disabledSet;
  for (const QString &d : disabled) {
    const QString t = d.trimmed().toLower();
    if (!t.isEmpty()) disabledSet.insert(t);
  }
  QVector<BlacklistRule> out;
  out.reserve(active.size() + disabled.size());
  for (const QString &t : active) {
    out.push_back({t, !disabledSet.contains(t.toLower())});
  }
  QSet<QString> addedDisabled;
  for (const QString &d : disabled) {
    const QString t = d.trimmed();
    const QString key = t.toLower();
    if (!t.isEmpty() && !activeSet.contains(key) && !addedDisabled.contains(key)) {
      addedDisabled.insert(key);
      out.push_back({t, false});
    }
  }
  return out;
}

QString serializeActiveBlacklist(const QVector<BlacklistRule> &rules) {
  QStringList lines;
  for (const auto &r : rules) {
    if (r.enabled && !r.text.trimmed().isEmpty()) lines.push_back(r.text.trimmed());
  }
  return lines.join(QLatin1Char('\n'));
}

QStringList disabledBlacklistTexts(const QVector<BlacklistRule> &rules) {
  QStringList out;
  for (const auto &r : rules) {
    if (!r.enabled && !r.text.trimmed().isEmpty()) out.push_back(r.text.trimmed());
  }
  return out;
}

bool allowedPost(const Post &post, const QVector<BlacklistRule> &rules) {
  return CompiledBlacklist::compile(rules).isAllowed(post);
}

}  // namespace libfurry
