/*
  Copyright 2011  Jeff Abrahamson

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
#include <charconv>
#include <chrono>
#include <crypto++/base64.h>
#include <crypto++/filters.h>
#include <crypto++/osrng.h>
#include <crypto++/sha.h>
#include <errno.h>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sodium.h>
#include <sstream>
#include <stdexcept>

#include "srd.h"

using namespace srd;
using namespace std;

/*
  Compute hash (SHA-256) of a message.  Return base64-encoded string
  of hash.  We use this to generate pseudorandom filenames, in which
  case the filesystem_safe flag avoids embedded '/'.
*/
string srd::message_digest(string_view message, bool filesystem_safe) {
  string digest;
  CryptoPP::SHA256 hash;
  CryptoPP::StringSource(
      reinterpret_cast<const CryptoPP::byte *>(message.data()), message.size(),
      true,
      new CryptoPP::HashFilter(
          hash, new CryptoPP::Base64Encoder(new CryptoPP::StringSink(digest))));

  // Why does a LF get appended?  Just hack around it.
  if (*digest.rbegin() == '\n')
    digest.erase(digest.end() - 1);
  if (!filesystem_safe)
    return digest;

  string safe_name;
  replace_copy(digest.begin(), digest.end(), back_inserter(safe_name), '/',
               '_');
  return safe_name;
}

/*
  Return a string of length pseudo-random characters.
  Not necessarily human readable.
*/
string srd::pseudo_random_string(int length) {
  CryptoPP::AutoSeededRandomPool rng;
  string rand_str(length, '\0');
  rng.GenerateBlock(reinterpret_cast<CryptoPP::byte *>(rand_str.data()),
                    length);
  return rand_str;
}

/* ************************************************************ */
/* Format 2 primitives (libsodium) */

namespace {

// The first bytes of every format 2 encrypted file.
const string aead_magic("SRD2");

// Context for crypto_kdf.  Exactly crypto_kdf_CONTEXTBYTES long.
const char kdf_context[] = "srd-keys";
static_assert(sizeof(kdf_context) - 1 == crypto_kdf_CONTEXTBYTES);

// Bounds on Argon2id costs read from a database.  The floor stops a
// tampered header from making password guesses cheap; the ceiling
// stops it from making srd exhaust memory.
const uint64_t opslimit_floor = crypto_pwhash_argon2id_OPSLIMIT_INTERACTIVE;
const uint64_t memlimit_floor = crypto_pwhash_argon2id_MEMLIMIT_INTERACTIVE;
const uint64_t opslimit_ceiling = 16;
const uint64_t memlimit_ceiling = 4ULL << 30; // 4 GiB

void init_sodium() {
  static const bool ok = sodium_init() >= 0;
  if (!ok)
    throw(runtime_error("Failed to initialize libsodium."));
}

const unsigned char *bytes(const string &s) {
  return reinterpret_cast<const unsigned char *>(s.data());
}

const unsigned char *bytes(string_view s) {
  return reinterpret_cast<const unsigned char *>(s.data());
}

unsigned char *bytes(string &s) {
  return reinterpret_cast<unsigned char *>(s.data());
}

// The cost chosen with --kdf-cost for a new directory, if any.
optional<pair<uint64_t, uint64_t>> chosen_cost;
}

void srd::choose_kdf_cost(const string &cost) {
  uint64_t ops = 0, mib = 0;
  if ("interactive" == cost) {
    ops = crypto_pwhash_argon2id_OPSLIMIT_INTERACTIVE;
    mib = crypto_pwhash_argon2id_MEMLIMIT_INTERACTIVE >> 20;
  } else if ("moderate" == cost) {
    ops = crypto_pwhash_argon2id_OPSLIMIT_MODERATE;
    mib = crypto_pwhash_argon2id_MEMLIMIT_MODERATE >> 20;
  } else if ("sensitive" == cost) {
    ops = crypto_pwhash_argon2id_OPSLIMIT_SENSITIVE;
    mib = crypto_pwhash_argon2id_MEMLIMIT_SENSITIVE >> 20;
  } else {
    const char *end = cost.data() + cost.size();
    auto [comma, ec] = from_chars(cost.data(), end, ops);
    if (ec != errc() || comma == end || ',' != *comma ||
        from_chars(comma + 1, end, mib) != from_chars_result{end, errc()})
      throw(runtime_error("--kdf-cost takes interactive, moderate, "
                          "sensitive, or PASSES,MIB."));
  }
  // The same bounds as for a header someone else wrote, so that srd
  // can open what it creates.
  const uint64_t ops_min =
      mode(Testing) ? crypto_pwhash_argon2id_OPSLIMIT_MIN : opslimit_floor;
  const uint64_t mem_min =
      mode(Testing) ? crypto_pwhash_argon2id_MEMLIMIT_MIN : memlimit_floor;
  if (ops < ops_min || ops > opslimit_ceiling || mib > (memlimit_ceiling >> 20) ||
      (mib << 20) < mem_min)
    throw(runtime_error(
        "--kdf-cost must be between " + to_string(ops_min) + " and " +
        to_string(opslimit_ceiling) + " passes, and " +
        to_string((mem_min + (1 << 20) - 1) >> 20) + " and " +
        to_string(memlimit_ceiling >> 20) + " MiB."));
  chosen_cost = {ops, mib << 20};
}

bool srd::kdf_cost_matches(const KdfParams &params) {
  return !chosen_cost || (chosen_cost->first == params.opslimit &&
                          chosen_cost->second == params.memlimit);
}

KdfParams srd::new_kdf_params() {
  init_sodium();
  KdfParams params;
  if (chosen_cost) {
    params.opslimit = chosen_cost->first;
    params.memlimit = chosen_cost->second;
  } else if (mode(Testing)) {
    // The test suite creates many databases; keep that fast.
    params.opslimit = crypto_pwhash_argon2id_OPSLIMIT_MIN;
    params.memlimit = crypto_pwhash_argon2id_MEMLIMIT_MIN;
  } else {
    params.opslimit = crypto_pwhash_argon2id_OPSLIMIT_MODERATE;
    params.memlimit = crypto_pwhash_argon2id_MEMLIMIT_MODERATE;
  }
  params.salt.resize(crypto_pwhash_argon2id_SALTBYTES);
  randombytes_buf(bytes(params.salt), params.salt.size());
  return params;
}

void srd::check_kdf_params(const KdfParams &params) {
  if (params.salt.size() != crypto_pwhash_argon2id_SALTBYTES)
    throw(runtime_error("Database header has a salt of the wrong size."));
  // Test databases use the minimum costs, so only test mode may
  // open them.
  const uint64_t ops_min =
      mode(Testing) ? crypto_pwhash_argon2id_OPSLIMIT_MIN : opslimit_floor;
  const uint64_t mem_min =
      mode(Testing) ? crypto_pwhash_argon2id_MEMLIMIT_MIN : memlimit_floor;
  if (params.opslimit < ops_min || params.memlimit < mem_min)
    throw(runtime_error("Database header asks for a password hash that is "
                        "too weak.  (Has it been tampered with?)"));
  if (params.opslimit > opslimit_ceiling || params.memlimit > memlimit_ceiling)
    throw(runtime_error("Database header asks for a password hash that is "
                        "too costly.  (Has it been tampered with?)"));
}

string srd::derive_master_key(const string &passphrase,
                              const KdfParams &params) {
  init_sodium();
  check_kdf_params(params);
  string key(crypto_kdf_KEYBYTES, '\0');
  const auto start = chrono::steady_clock::now();
  if (crypto_pwhash(bytes(key), key.size(), passphrase.data(),
                    passphrase.size(), bytes(params.salt), params.opslimit,
                    params.memlimit, crypto_pwhash_ALG_ARGON2ID13) != 0)
    throw(runtime_error("Password hashing failed (out of memory?)."));
  if (mode(Verbose)) {
    // So that the cost can be felt, and judged.
    const chrono::duration<double> took = chrono::steady_clock::now() - start;
    ostringstream line; // Not to leave cerr's formatting changed.
    line << "Argon2id (" << params.opslimit << " passes, "
         << (params.memlimit >> 20) << " MiB):  " << fixed
         << setprecision(2) << took.count() << " s.";
    cerr << line.str() << endl;
  }
  return key;
}

string srd::derive_subkey(const string &master_key, SubkeyId id) {
  init_sodium();
  if (master_key.size() != crypto_kdf_KEYBYTES)
    throw(runtime_error("Master key has the wrong size."));
  string subkey(crypto_aead_xchacha20poly1305_ietf_KEYBYTES, '\0');
  static_assert(crypto_aead_xchacha20poly1305_ietf_KEYBYTES >=
                    crypto_kdf_BYTES_MIN &&
                crypto_aead_xchacha20poly1305_ietf_KEYBYTES <=
                    crypto_kdf_BYTES_MAX);
  crypto_kdf_derive_from_key(bytes(subkey), subkey.size(), id, kdf_context,
                             bytes(master_key));
  return subkey;
}

string srd::keyed_hash(string_view key, const string &message) {
  init_sodium();
  if (key.size() < crypto_generichash_KEYBYTES_MIN ||
      key.size() > crypto_generichash_KEYBYTES_MAX)
    throw(logic_error("Hash key has the wrong size."));
  unsigned char hash[32];
  crypto_generichash(hash, sizeof(hash), bytes(message), message.size(),
                     bytes(key), key.size());
  char hex[2 * sizeof(hash) + 1];
  sodium_bin2hex(hex, sizeof(hex), hash, sizeof(hash));
  return hex;
}

/*
  Format:  magic | nonce | ciphertext and tag.  The magic and the
  context are the associated data.
*/
string srd::aead_encrypt(const string &plain_text, string_view key,
                         const string &context) {
  init_sodium();
  if (key.size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES)
    throw(runtime_error("Encryption key has the wrong size."));
  const size_t nonce_len = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
  string cipher_text(aead_magic.size() + nonce_len + plain_text.size() +
                         crypto_aead_xchacha20poly1305_ietf_ABYTES,
                     '\0');
  copy(aead_magic.begin(), aead_magic.end(), cipher_text.begin());
  unsigned char *nonce = bytes(cipher_text) + aead_magic.size();
  randombytes_buf(nonce, nonce_len);
  const string ad = aead_magic + context;
  unsigned long long body_len;
  crypto_aead_xchacha20poly1305_ietf_encrypt(
      nonce + nonce_len, &body_len, bytes(plain_text), plain_text.size(),
      bytes(ad), ad.size(), nullptr, nonce, bytes(key));
  assert(aead_magic.size() + nonce_len + body_len == cipher_text.size());
  return cipher_text;
}

string srd::aead_decrypt(const string &cipher_text, string_view key,
                         const string &context) {
  init_sodium();
  if (key.size() != crypto_aead_xchacha20poly1305_ietf_KEYBYTES)
    throw(runtime_error("Encryption key has the wrong size."));
  const size_t nonce_len = crypto_aead_xchacha20poly1305_ietf_NPUBBYTES;
  const size_t overhead =
      aead_magic.size() + nonce_len + crypto_aead_xchacha20poly1305_ietf_ABYTES;
  if (cipher_text.size() < overhead || !cipher_text.starts_with(aead_magic))
    throw(runtime_error("Not an srd file, or truncated."));
  const unsigned char *nonce = bytes(cipher_text) + aead_magic.size();
  const size_t body_len = cipher_text.size() - aead_magic.size() - nonce_len;
  string plain_text(cipher_text.size() - overhead, '\0');
  const string ad = aead_magic + context;
  unsigned long long plain_len;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          bytes(plain_text), &plain_len, nullptr, nonce + nonce_len, body_len,
          bytes(ad), ad.size(), nonce, bytes(key)) != 0)
    throw(runtime_error("Decryption failed:  the file is damaged or has "
                        "been changed."));
  assert(plain_len == plain_text.size());
  return plain_text;
}

/* ************************************************************ */
/* Keys */

Key::Key(string_view secret) : m_secret(nullptr), m_size(secret.size()) {
  init_sodium();
  if (secret.empty())
    throw(logic_error("Empty key."));
  m_secret = static_cast<unsigned char *>(sodium_malloc(m_size));
  if (!m_secret)
    throw(runtime_error("Failed to allocate protected memory for a key."));
  memcpy(m_secret, secret.data(), m_size);
  sodium_mprotect_readonly(m_secret);
}

// sodium_free() wipes the memory before releasing it.
Key::~Key() { sodium_free(m_secret); }

string_view Key::secret() const {
  return string_view(reinterpret_cast<const char *>(m_secret), m_size);
}

string Key::keyed_hash(const string &message) const {
  // Roots written before checksum keys existed derive theirs with
  // this, so changing it would change their checksums.
  unsigned char key[32];
  crypto_generichash(key, sizeof(key), m_secret, m_size, nullptr, 0);
  string hash = srd::keyed_hash(
      string_view(reinterpret_cast<const char *>(key), sizeof(key)), message);
  sodium_memzero(key, sizeof(key));
  return hash;
}

string Key::encrypt(const string &plain_text, const string &context) const {
  return aead_encrypt(plain_text, secret(), context);
}

string Key::decrypt(const string &cipher_text, const string &context) const {
  return aead_decrypt(cipher_text, secret(), context);
}
