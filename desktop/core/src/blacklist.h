#pragma once

#include "types.h"
#include <QString>
#include <QVector>
#include <optional>
#include <vector>

namespace libfurry {

// Pre-compiled blacklist rule engine.
// Fixes JS perf bottleneck #30 (recompiling RegExp per post) and bug #27 (webp matching both animation and image).
class CompiledBlacklist {
public:
  enum class TermKind {
    Tag,
    WildcardPrefix,
    WildcardSuffix,
    WildcardContains,
    Wildcard,
    Rating,
    Type,
    Status,
    UserName,
    UserId,
    Pool,
    Score,
    FavCount,
    Width,
    Height,
    Id,
    FileSize,
    TagCount,
    FavBool,
  };

  struct NumericExpr {
    enum class Op { Invalid, Eq, Gt, Lt, Ge, Le, Range };
    Op op = Op::Invalid;
    double low = 0.0;
    double high = 0.0;
    bool hasLow = false;
    bool hasHigh = false;
    bool matches(double actual) const;
  };

  struct Term {
    TermKind kind = TermKind::Tag;
    bool negated = false;
    bool optional = false;
    QString literal;
    NumericExpr numExpr;
    bool boolExpected = false;
  };

  struct Rule {
    QString rawText;
    std::vector<Term> terms;
  };

  static CompiledBlacklist compile(const QVector<BlacklistRule> &rules);
  // Compiles rules that are currently inactive: all rules when paused, or only disabled rules otherwise.
  static CompiledBlacklist compileInactive(const QVector<BlacklistRule> &rules, bool blacklistPaused);

  bool isEmpty() const { return rules_.empty(); }
  bool isAllowed(const Post &post) const;
  QStringList matchingRules(const Post &post) const;

private:
  static CompiledBlacklist compileFiltered(const QVector<BlacklistRule> &rules, bool includeEnabled, bool includeDisabled);
  std::vector<Rule> rules_;
};

QVector<BlacklistRule> parseBlacklist(const QString &profileText, const QStringList &disabled);
QString serializeActiveBlacklist(const QVector<BlacklistRule> &rules);
QStringList disabledBlacklistTexts(const QVector<BlacklistRule> &rules);
bool allowedPost(const Post &post, const QVector<BlacklistRule> &rules);

}  // namespace libfurry
