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
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>

#include "srd.h"

using namespace srd;
using namespace std;

namespace {

/*
  The list is the EFF's, whole and in order:  binary search needs the
  order, and a short list would weaken every suggestion.
*/
int test_word_list() {
  int errors = 0;
  if (eff_words.front() != "abacus" || eff_words.back() != "zoom") {
    cout << "The word list doesn't run from abacus to zoom." << endl;
    errors++;
  }
  if (!is_sorted(eff_words.begin(), eff_words.end()) ||
      adjacent_find(eff_words.begin(), eff_words.end()) != eff_words.end()) {
    cout << "The word list isn't sorted, or has duplicates." << endl;
    errors++;
  }
  if (any_of(eff_words.begin(), eff_words.end(),
             [](string_view w) { return w.empty(); })) {
    cout << "The word list has an empty word." << endl;
    errors++;
  }
  return errors;
}

vector<string> split(const string &s) {
  vector<string> words;
  istringstream in(s);
  for (string w; in >> w;)
    words.push_back(w);
  return words;
}

int test_suggestions() {
  int errors = 0;
  for (int n : {1, default_suggested_words, max_suggested_words}) {
    const string p = suggest_passphrase(n);
    const vector<string> words = split(p);
    if (static_cast<int>(words.size()) != n) {
      cout << "Asked for " << n << " words, got " << words.size() << endl;
      errors++;
    }
    for (const auto &w : words)
      if (!binary_search(eff_words.begin(), eff_words.end(), w)) {
        cout << "Suggested a word not in the list." << endl;
        errors++;
      }
  }
  // 77 bits each:  a repeat means the randomness is broken.
  set<string> seen;
  for (int i = 0; i < 100; i++)
    seen.insert(suggest_passphrase(default_suggested_words));
  if (seen.size() != 100) {
    cout << "Suggestions repeated." << endl;
    errors++;
  }
  for (int n : {0, -1, max_suggested_words + 1})
    try {
      suggest_passphrase(n);
      cout << "Suggested a passphrase of " << n << " words." << endl;
      errors++;
    } catch (const runtime_error &) {
    }
  return errors;
}

bool has(const PassphraseStrength &s, const string &weakness) {
  return find(s.weaknesses.begin(), s.weaknesses.end(), weakness) !=
         s.weaknesses.end();
}

bool strong(const PassphraseStrength &s) {
  return s.verdict.starts_with("strong");
}

int test_assessment() {
  int errors = 0;
  // What zxcvbn finds weak is weak, with its figure and reasons.
  const PassphraseStrength weak = assess_passphrase("Password123!");
  if (weak.verdict != "weak" || !weak.shown_bits || weak.weaknesses.empty()) {
    cout << "Password123! wasn't judged weak, with reasons." << endl;
    errors++;
  }
  if (!has(assess_passphrase("mju7nhy6bgt5"),
           "it contains a keyboard pattern")) {
    cout << "mju7nhy6bgt5 wasn't found to be a keyboard pattern." << endl;
    errors++;
  }
  if (!has(assess_passphrase("zoom zoom zoom zoom zoom zoom"),
           "it repeats characters or groups of characters")) {
    cout << "Repeated list words weren't called repeats." << endl;
    errors++;
  }
  // List words are judged by how many there are, whatever their case
  // or separators, or run together.  (zxcvbn may find some run-together
  // words weak, which is fine.)
  const string six = suggest_passphrase(default_suggested_words);
  string four = suggest_passphrase(4);
  string run_together = four;
  erase(run_together, ' ');
  string shouting = four;
  for (char &c : shouting)
    c = ' ' == c ? '-' : toupper(c);
  if (!strong(assess_passphrase(six))) {
    cout << "Six suggested words weren't called strong." << endl;
    errors++;
  }
  for (const string &p : {four, run_together, shouting,
                          string("T-Shirt Yo-Yo abacus.zoom"),
                          string("TShirtYoYoAbacusZoom")}) {
    const PassphraseStrength s = assess_passphrase(p);
    if (strong(s)) {
      cout << "Four list words were called " << s.verdict << "." << endl;
      errors++;
    }
  }
  // Without a figure, which would give away how many words.
  const PassphraseStrength fair = assess_passphrase(four);
  if (fair.verdict != "fair" || fair.shown_bits) {
    cout << "Four suggested words weren't fair, without a figure." << endl;
    errors++;
  }
  // Nothing else is called strong:  not list words with a digit, a
  // symbol, an odd separator, a misspelling, substitutions or a
  // keyboard run, nor random characters.
  string tabbed = four;
  replace(tabbed.begin(), tabbed.end(), ' ', '\t');
  string leet = four;
  replace(leet.begin(), leet.end(), 'e', '3');
  for (const string &p :
       {four + "1", four + "!", "1" + four, tabbed, leet,
        four.substr(0, four.size() - 1), four + " qwertyuiop",
        string("abacus 1234567890123456 zoom"), string("IpDBgifTRN99"),
        string("radiaton confidant fineness sandstone")}) {
    if (strong(assess_passphrase(p))) {
      cout << "A passphrase srd can't judge was called strong." << endl;
      errors++;
    }
  }
  if (!has(assess_passphrase("zoom2024"), "it contains a date or a year")) {
    cout << "zoom2024 wasn't found to contain a year." << endl;
    errors++;
  }
  // Nothing a weakness says quotes the passphrase.
  const string secret = "correcthorsebatterystaple";
  for (const auto &w : assess_passphrase(secret).weaknesses)
    if (w.find("horse") != string::npos) {
      cout << "A weakness quotes the passphrase." << endl;
      errors++;
    }
  return errors;
}
}

int main() {
  cout << "Testing passphrase.cc" << endl;

  int errors = test_word_list();
  errors += test_suggestions();
  errors += test_assessment();

  if (errors)
    cout << "Errors (" << errors << ") in test!!" << endl;
  else
    cout << "All tests passed!" << endl;
  return 0 != errors;
}
