/*
  Copyright 2026  Jeff Abrahamson

  This file is part of srd.

  srd is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  srd is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with srd.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <algorithm>
#include <cmath>
#include <limits>
#include <sodium.h>
#include <set>
#include <stdexcept>
#include <zxcvbn.h>

#include "srd.h"

using namespace srd;
using namespace std;

double srd::bits_per_word() { return log2(eff_words.size()); }

string srd::suggest_passphrase(int words) {
  if (words < 1 || words > max_suggested_words)
    throw(runtime_error("A passphrase needs between 1 and " +
                        to_string(max_suggested_words) + " words."));
  if (sodium_init() < 0)
    throw(runtime_error("Failed to initialise libsodium."));
  // Room for the longest words up front, so that the string never
  // moves, leaving an unwiped copy of part of it behind.
  size_t longest = 0;
  for (const auto &w : eff_words)
    longest = max(longest, w.size());
  string passphrase;
  passphrase.reserve(words * (longest + 1));
  for (int i = 0; i < words; i++) {
    if (i)
      passphrase += ' ';
    // Uniform, without modulo bias.
    passphrase += eff_words[randombytes_uniform(eff_words.size())];
  }
  return passphrase;
}

namespace {
/*
  Whether word is in eff_words, allowing for its hyphenated words
  (t-shirt, yo-yo, ...) to be written without the hyphen.
*/
bool in_list(string_view word) {
  if (binary_search(eff_words.begin(), eff_words.end(), word))
    return true;
  static const vector<string> unhyphenated = [] {
    vector<string> words;
    for (const auto &w : eff_words)
      if (w.find('-') != string_view::npos) {
        string joined(w);
        erase(joined, '-');
        words.push_back(joined);
      }
    return words;
  }();
  return ranges::find(unhyphenated, word) != unhyphenated.end();
}

// What may stand between words without adding meaningful strength.
bool is_separator(char c) {
  return ' ' == c || '-' == c || '.' == c || '_' == c || ',' == c;
}

/*
  If passphrase is nothing but words from eff_words, in any case, run
  together or separated by is_separator() characters, return the
  fewest words it splits into; else 0.  Anything else (a digit, other
  punctuation, a misspelling) puts it beyond what srd can judge.
*/
int count_list_words(const string &passphrase) {
  string text;
  text.reserve(passphrase.size());
  for (char c : passphrase)
    text += tolower(static_cast<unsigned char>(c));
  size_t longest = 0;
  for (const auto &w : eff_words)
    longest = max(longest, w.size());
  // fewest[i]:  the fewest words that cover text's first i characters.
  const int none = numeric_limits<int>::max();
  vector<int> fewest(text.size() + 1, none);
  fewest[0] = 0;
  for (size_t i = 1; i <= text.size(); i++) {
    if (is_separator(text[i - 1]))
      fewest[i] = fewest[i - 1];
    for (size_t k = 1; k <= min(longest, i); k++)
      if (fewest[i - k] != none &&
          in_list(string_view(text).substr(i - k, k)))
        fewest[i] = min(fewest[i], fewest[i - k] + 1);
  }
  sodium_memzero(text.data(), text.size());
  return none == fewest.back() ? 0 : fewest.back();
}

/*
  The kinds of weakness zxcvbn found, without the text matched, so
  that they can be printed.
*/
vector<string> zxcvbn_weaknesses(const ZxcMatch_t *info) {
  const string repeats = "it repeats characters or groups of characters";
  vector<string> weaknesses;
  set<string> seen;
  auto add = [&](const string &kind) {
    if (seen.insert(kind).second)
      weaknesses.push_back(kind);
  };
  for (const ZxcMatch_t *m = info; m; m = m->Next) {
    // zxcvbn marks a part that repeats an earlier one.
    if (m->Type >= MULTIPLE_MATCH)
      add(repeats);
    switch (m->Type % MULTIPLE_MATCH) {
    case DICTIONARY_MATCH:
    case USER_MATCH:
      add("it contains common words or names");
      break;
    case DICT_LEET_MATCH:
    case USER_LEET_MATCH:
      add("it contains common words with predictable substitutions "
          "(such as 0 for o)");
      break;
    case SPATIAL_MATCH:
      add("it contains a keyboard pattern");
      break;
    case REPEATS_MATCH:
      add(repeats);
      break;
    case SEQUENCE_MATCH:
      add("it contains a sequence (such as abc or 123)");
      break;
    case DATE_MATCH:
    case YEAR_MATCH:
      add("it contains a date or a year");
      break;
    default:
      break;
    }
  }
  return weaknesses;
}
}

/*
  Estimating strength is easily fooled:  zxcvbn doesn't know the EFF
  list, so rates a passphrase of its words far above its worth, and
  any fix-up for that (counting misspelt words, digits, keyboard runs,
  ...) can itself be fooled, either way.  So srd vouches only for what
  it can judge.  zxcvbn errs high, so when it finds a passphrase weak,
  it is.  A passphrase of nothing but list words is worth at most 12.9
  bits a word, the worth of a word chosen at random.  Anything else,
  srd won't call strong.

  zxcvbn (and count_list_words(), in the strings it builds) copies
  parts of the passphrase into memory that isn't wiped.  Core dumps
  are disabled and the process is short-lived, so we accept that, but
  only when asked (-v).
*/
PassphraseStrength srd::assess_passphrase(const string &passphrase) {
  PassphraseStrength strength;
  ZxcMatch_t *info = nullptr;
  const double estimate = ZxcvbnMatch(passphrase.c_str(), nullptr, &info);
  const vector<string> found = zxcvbn_weaknesses(info);
  ZxcvbnFreeInfo(info);
  if (estimate < weak_passphrase_bits) {
    strength.verdict = "weak";
    strength.shown_bits = static_cast<int>(estimate);
    strength.weaknesses = found;
    return strength;
  }
  if (const int words = count_list_words(passphrase)) {
    // No figure, and no count:  either would tell whoever sees this
    // the size of the search.
    const double bits = words * bits_per_word();
    if (bits >= strong_passphrase_bits) {
      strength.verdict = "strong, if its words were chosen at random";
      return strength;
    }
    strength.verdict = bits < weak_passphrase_bits ? "weak" : "fair";
    strength.weaknesses.push_back(
        "it has too few words, at about 12.9 bits each even if chosen "
        "at random");
    return strength;
  }
  strength.verdict = "unknown:  srd can vouch only for a passphrase of "
                     "random words from its list";
  strength.weaknesses = found;
  return strength;
}
