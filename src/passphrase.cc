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
#include <sodium.h>
#include <stdexcept>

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
