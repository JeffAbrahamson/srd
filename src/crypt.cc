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
#include <chrono>
#include <crypto++/base64.h>
#include <crypto++/filters.h>
#include <crypto++/osrng.h>
#include <crypto++/sha.h>
#include <errno.h>
#include <iomanip>
#include <iostream>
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
}

KdfParams srd::new_kdf_params() {
  init_sodium();
  KdfParams params;
  if (mode(Testing)) {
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
    // So that the cost of each unlock, which is also the cost of each
    // guess, can be seen.
    const chrono::duration<double> took = chrono::steady_clock::now() - start;
    const bool whole_mib = 0 == params.memlimit % (1 << 20);
    ostringstream line; // Not to leave cerr's formatting changed.
    line << "Argon2id (" << params.opslimit
         << (1 == params.opslimit ? " pass, " : " passes, ")
         << (whole_mib ? params.memlimit >> 20 : params.memlimit >> 10)
         << (whole_mib ? " MiB):  " : " KiB):  ") << fixed << setprecision(2)
         << took.count() << " s.";
    cerr << line.str() << endl;
  }
  return key;
}

RootKeys::~RootKeys() {
  sodium_memzero(encryption_key.data(), encryption_key.size());
  sodium_memzero(root_name.data(), root_name.size());
}

void srd::derive_root_keys(const string &passphrase, const KdfParams &params,
                           RootKeys &keys) {
  string master_key = derive_master_key(passphrase, params);
  string name_key = derive_subkey(master_key, RootNameSubkey);
  keys.encryption_key = derive_subkey(master_key, EncryptionSubkey);
  keys.root_name = keyed_hash(name_key, "root");
  sodium_memzero(master_key.data(), master_key.size());
  sodium_memzero(name_key.data(), name_key.size());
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

LocalKey::LocalKey(string_view secret)
    : m_secret(nullptr), m_size(secret.size()) {
  init_sodium();
  if (secret.empty())
    throw(logic_error("Empty key."));
  m_secret = static_cast<unsigned char *>(sodium_malloc(m_size));
  if (!m_secret)
    throw(runtime_error("Failed to allocate protected memory for a key."));
  memcpy(m_secret, secret.data(), m_size);
  sodium_mprotect_noaccess(m_secret);
}

// sodium_free() makes the memory writable, and wipes it, before
// releasing it.
LocalKey::~LocalKey() { sodium_free(m_secret); }

LocalKey::Access::Access(const LocalKey &key) : m_key(key) {
  sodium_mprotect_readonly(m_key.m_secret);
}

LocalKey::Access::~Access() { sodium_mprotect_noaccess(m_key.m_secret); }

string_view LocalKey::secret() const {
  return string_view(reinterpret_cast<const char *>(m_secret), m_size);
}

string LocalKey::keyed_hash(const string &message) const {
  // Roots written before checksum keys existed derive theirs with
  // this, so changing it would change their checksums.
  unsigned char key[32];
  {
    Access access(*this);
    crypto_generichash(key, sizeof(key), m_secret, m_size, nullptr, 0);
  }
  string hash = srd::keyed_hash(
      string_view(reinterpret_cast<const char *>(key), sizeof(key)), message);
  sodium_memzero(key, sizeof(key));
  return hash;
}

string LocalKey::encrypt(const string &plain_text,
                         const string &context) const {
  Access access(*this);
  return aead_encrypt(plain_text, secret(), context);
}

string LocalKey::decrypt(const string &cipher_text,
                         const string &context) const {
  Access access(*this);
  return aead_decrypt(cipher_text, secret(), context);
}
