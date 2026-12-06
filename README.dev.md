# About the srd code

This is a quick tour of the srd source code.

## Functional overview

From a functional viewpoint, srd manages a set of text fragments.
Think of them as text on sticky (PostIt(TM)) notes.  Each text
fragment has a name, which is also text.  Text may be retrieved from a
single note or from multiple notes and is searchable.  We'll refer to
the name and the note as key and payload.

## Implementation overview

A database is a directory holding an index (called the root) and one
file per record (called a leaf).  Each leaf holds a record's key and
payload, and has a random file name that never changes.  The root
lists the leaves' file names, with each leaf's key cached so that
searching on keys needn't open every leaf.

The root doesn't store the password or a hash of it.  Instead, the
root's file name is derived from the password, so the password both
finds the root and decrypts it.  An incorrect password finds no root.
This is also how one directory can hold several databases:  each
password names a different root.

Every file is serialized with protobuf (`root.proto`, `leaf.proto`),
compressed, and then encrypted.

### File formats

Format 2 (`header.cc` and `crypt.cc`):

* The directory's header, `srd.header`, holds the Argon2id costs and a
  random salt.  It's written when the first format 2 database in the
  directory is created and never changes, so the databases in a
  directory share it.  It isn't authenticated, and needn't be:
  changing it changes every key derived from it, so no root can be
  found.  srd refuses costs below libsodium's "interactive" level
  (except in test mode), so a header planted before a database is
  created can't make guessing cheap, and above 16 passes or 4 GiB, so
  that it can't exhaust memory.  The costs are libsodium's "moderate"
  level (3 passes, 256 MiB) unless `--kdf-cost` chooses others, within
  the same bounds, when the header is created; since the header is
  shared, `--kdf-cost` is refused for a directory that already has
  one at another cost.  Under `-v`, srd times each Argon2id run, so
  that the cost can be felt and judged.  If the header goes missing (by
  a partial sync or restore, say) while a root remains, srd says so
  and refuses to create a database:  a new header's salt could
  replace the lost one in a sync, leaving every database in the
  directory unreadable.  A root is recognised by its name, 64 hex
  digits.

* Argon2id turns the passphrase and salt into a master key, from which
  `crypto_kdf` derives an encryption key and a root-naming key.  The
  root's name is a keyed hash, so a directory listing doesn't let
  anyone test password guesses without paying for Argon2id.

* Each file is `SRD2`, a random 24-byte nonce, and the
  XChaCha20-Poly1305 ciphertext.  The authenticated context is the
  file's role and name (`root:<name>`, `leaf:<name>`), so a file that
  is changed, truncated, or copied over another doesn't decrypt.

* `--checksum` and `--checksum-by-key` print keyed hashes, under a
  random key stored in the root, so the output can't be used to test
  guesses at records' contents.  Password changes keep the key, so
  checksums stay comparable across them.  The cost:  an old copy of
  the database and its old password reveal the key, and so let
  someone test guesses against later checksum output.  (Roots from before the key
  existed get one derived from the database key.)

* What isn't detected:  replacing a file with an older version of
  itself, or the whole directory with an older copy.  Detecting that
  would need state outside the directory or a root that changes on
  every edit, which the design criteria below rule out.

* What isn't hidden:  anyone who can list the directory (a sync
  service, say) sees how many records there are, roughly how large
  each is (files aren't padded), and when each was last written.
  Hiding that would mean padding files or rewriting more of them on
  each edit.

Format 1, retired in December 2026 and no longer read:  the key was
50 rounds of unsalted SHA-256 of the passphrase, the root's name 30
more rounds, and files AES-128-CBC with a fixed IV and no MAC.
README.md says how to convert with an older srd, by changing the
password:  there was deliberately no way to convert and keep the
password, which old copies of the format 1 files would make cheap to
guess.

srd doesn't derive format 1 names any more, so it can't recognise a
format 1 database by its password.  Instead, it looks at a directory
that has record files but no header.  Every format 2 database writes
the header before its first file, so those files are either format
1's or a format 2 database's whose header has been lost (by a partial
sync or restore, say).  Records in the two formats are named alike,
but a format 2 root's name is 64 hex digits, which no format 1 name
can be.  So with a root, srd reports a lost header; with records
only, it reports that they are format 1's or have lost their header.
Either way it refuses to create a database there:  the new header's
salt could replace a lost one in a sync, leaving the existing
databases unreadable.  It also refuses if it can't list the
directory, rather than assume it's empty.  `test.d/format1-db.tgz`,
a small format 1 database made by srd before format 2, tests this.
`test.d/regression-db.tgz` was made in format 1 and converted by a
password change.

### Against quantum computers

srd uses only symmetric cryptography:  Argon2id, BLAKE2b (in
`crypto_kdf` and the keyed hashes) and XChaCha20-Poly1305, with
libsodium's random numbers for salts and nonces; SHA-256 for record
file names; and Crypto++'s random numbers for those names and the
checksum key.  It has no public-key algorithm (RSA, X25519, Ed25519),
which is what Shor's algorithm breaks.  So a copy of a database taken
today doesn't become readable because of quantum computers ("harvest
now, decrypt later"), which matters because sync services and backups
keep copies for years.

Grover's algorithm speeds up brute-force search, at best
quadratically, so a 256-bit key keeps about 128 bits of security, and
the speed-up shrinks when the search is split across machines.  Every
key, and every keyed hash's output, is 256 bits.  The Poly1305 tag
and the Argon2id salt are 128 bits, which is enough:  a tag can't be
tested offline without its key, and a salt need only be unique.
Nonces are 192 bits and random, so they won't repeat by chance, and
an attacker can't search for a repeat, quantum computer or not.

The passphrase is the weak point.  Anyone with a copy of the
directory can test guesses offline, each at the cost of one Argon2id.
In principle Grover needs only the square root of the number of
guesses, but each step would run a memory-hard hash (256 MiB at srd's
default cost) inside a quantum computer, far beyond any foreseeable
machine.  Classical guessing of weak passphrases is the real threat,
now and later; passphrase strength and the Argon2id cost are the
margin.

When changing srd's cryptography:

* Keep every key and keyed hash 256 bits, and nonces 192.

* Don't add post-quantum algorithms for their own sake.  With no key
  exchange or signatures, they would protect nothing and add code to
  audit.  A purely symmetric addition, such as a key file mixed into
  the key derivation, needs none (though, under the design criteria,
  it would have to travel with the user, like the passphrase).  A
  hardware token is not purely symmetric:  FIDO2's hmac-secret, for
  instance, is delivered over an ECDH (P-256) channel, so a recorded
  exchange, over Bluetooth, NFC or a phone relay especially, is a
  target for a quantum computer.

* If srd ever does something whose security rests on a public-key
  algorithm, such as sharing records with another person, make it
  hybrid from the start:  a classical algorithm and a post-quantum one
  together, so that breaking one isn't enough.  For key exchange, use
  X25519 with ML-KEM-768 (FIPS 203), joined by a vetted combiner such
  as X-Wing's, not an ad hoc one; a classical key exchange alone
  would let ciphertext recorded today be read once a quantum computer
  can break it.  For signatures, use Ed25519 with ML-DSA-65 (FIPS
  204); there the risk is forgery once such a computer exists.
  Introduce such a feature as a new format, with its own file magic
  and header version, rather than changing format 2.

## Design criteria

Two properties shape the on-disk format.  Changes to the format
should preserve them.

* **One database, several machines.**  A user may use the same
  database from several machines, by sharing or synchronising its
  directory.  Nothing about a database may depend on state kept
  outside its directory, such as a per-machine counter or cache that
  the other machines don't share.

* **Friendly to backups and to sync between machines.**  A change
  rewrites as few files as possible:  editing a record's payload
  rewrites only that record's file, and adding, deleting, or renaming
  a record rewrites that record's file and the root.  So incremental
  backups stay small, and when two machines sync the same directory,
  most concurrent edits touch different files and don't conflict.
  Restoring a backup of the whole directory must give a usable
  database.

The second property is why each record lives in its own file, and why
data that would change on every edit (per-record version numbers or
MACs, for instance) doesn't belong in the root.  A known gap:  the
root isn't protected from two-sided changes.  If two machines each
add, delete, or rename a record before syncing, their roots conflict.
Only one root survives; the other machine's change is lost or left in
a conflict copy, depending on the sync tool.

## File overview

The principal entry point for the program is `main.cc`.  In other
words, it contains `main()`.  It handles option parsing, password
entry, and running the user's editor.  Everything else is (at least
conceptually) library.

The index object is `root.cc`.  It is tested by `root_test.cc`.

The root's main data structure is a leaf_proxy_map (implemented in
`leaf_proxy_map.cc`, tested by `leaf_proxy_test.cc`).  The
leaf_proxy_map is also the abstraction by which we return search
results, facilitating searching on existing results.  Said
differently, the root is a leaf_proxy_map with persistence.

A leaf proxy (`leaf_proxy.cc`) represents a leaf without loading the
data.  Once we load the file, the leaf proxy contains a pointer to the
leaf (`leaf.cc`, tested in `leaf_test.cc`).  This is the *virtual
proxy* pattern:  a stand-in that loads the real object on first use.

The files `compress.cc` (tested by `compress_test.cc`) and `crypt.cc`
(tested by `crypt_test.cc`) handle compression/decompression and
encryption/decryption respectively.  `header.cc` (tested by
`header_test.cc`) reads and writes the directory's header.  File
operations are abstracted
in the mixin class `file.cc` (tested by `file_test.cc`), with a few
free functions in `file_util.cc` (tested by `file_util_test.cc`).
`passphrase.cc` (tested by `passphrase_test.cc`) suggests passphrases
and judges their strength (see below).
`mode.cc` (tested in `mode_test.cc`) isolates a bit of global state:
verbose mode, test mode, and read-only mode.

`lock.cc` (tested by `lock_test.cc`) provides the database lock:  a
file named `lock` in the database directory, taken with `flock()` and
never removed.  Anything that reads the root, changes it, and writes
it back holds the lock throughout, so that concurrent srd processes
can't lose each other's changes.  Every file is replaced by an atomic
rename, so reading a record needs no lock.

Many of the tests require text to manipulate.  The file `test_text.cc`
provides that text.

## Passphrases

`--suggest-passphrase` draws words uniformly (libsodium's
`randombytes_uniform`, so without modulo bias) from the EFF's large
word list:  7,776 words, so about 12.9 bits each, and 77 for the
default six.  The list is checked in as `eff_large_wordlist.txt`, and
the Makefile compiles it into srd (`wordlist.cc`, generated) so that
it can't go missing at run time.  The Makefile checks the file's
SHA-256 against the EFF's and refuses anything but 7,776 lines of
dice roll and lower-case word:  a changed or shortened list would
quietly weaken every suggestion, and only plain words may reach the
generated C++.  The suggestion is built in one buffer, reserved large
enough that it never moves, and wiped once printed; the output
stream's buffer and the terminal's scrollback may still hold it.
Under `-v`, srd also says on stderr how many bits the suggestion is
worth, which depends only on N.

Under `-v`, srd also judges the password it was given (and a new one
under `--passwd`), and reports on stderr, naming kinds of weakness but
never quoting the password.  Strength estimates are easily fooled:
zxcvbn doesn't know the EFF list, so it rates a passphrase of its
words far above its worth, and every fix-up tried for that (pricing
misspellings, digits, keyboard runs) could itself be fooled, one way
or the other.  So srd says only what it can stand behind:

- If zxcvbn's estimate is under 50 bits, the password is weak:
  zxcvbn errs high, so its low estimates can be trusted.  The report
  gives the estimate and zxcvbn's reasons.
- Otherwise, if the password is nothing but list words (in any case,
  run together or separated by spaces, hyphens, dots, underscores or
  commas), srd splits it into the fewest it can and rates it at 12.9
  bits a word, what each is worth if chosen at random (less if
  chosen by hand, or repeated):  "weak" under 50 bits, "fair"
  under 70, and otherwise "strong, if its words were chosen at
  random".  It gives no figure or count, which would tell whoever sees
  the report the size of the search; the verdict still narrows it.
  (List words that zxcvbn finds weak get the first kind of report,
  figure included, since it errs on the safe side.)
- Anything else srd won't call strong:  it says it can't vouch for
  it, with any reasons zxcvbn gave.

Every non-strong report advises `--passwd` and `--suggest-passphrase`.
zxcvbn, and srd in finding the list's words, copy parts of the
password into memory that isn't wiped; core dumps are off, the
process is short-lived, and this happens only under `-v`.  The
thresholds are in `srd.h`:  every guess costs an attacker an
Argon2id, but the attacker may have many machines and years.

## Building

`make` builds with `-O2`, which also turns on the compiler's
`_FORTIFY_SOURCE` checks where it enables them by default (as
Ubuntu's does).  `make OPTIMIZE=-O0` builds without optimizing, for
debugging.

## Testing

`make test` builds and runs the unit tests (`*_test.cc`), then the
end-to-end tests:  shell scripts (`test*.sh`) that drive the srd
binary in test mode (`-T`, which takes the password on the command
line and uses a database directory under the current directory), and
`test-tty.py`, which types passwords at srd on a pseudo-terminal.  Any
failure stops the build.  Each test that passes leaves a `.passed`
stamp, so a second `make test` reruns only the tests whose inputs
have changed:  a unit test's binary, or an end-to-end test's script,
srd, `test_editor.sh` or `test.d/`.
The stamps don't notice other changes, such as an upgraded library
or different build flags (`OPTIMIZE`, `EXTRA_FLAGS`), so run `make
clean` first after one; it removes them.

Test mode names the database directory after `LOGNAME`, and `make
test` gives each unit test its own (`srd-test-0000-unit-root_test`,
...):  some leave records without a header behind, and srd won't
create a database beside those.  Run a unit test by hand with a
`LOGNAME` of its own too, or run `make clean-test` before the
end-to-end tests.

`make test-sanitize` runs the same tests with AddressSanitizer and
UndefinedBehaviorSanitizer.

GitHub Actions (`.github/workflows/test.yml`) runs both on Ubuntu
26.04 for every push and pull request.  (24.04's g++ is GCC 13, which
lacks parts of C++23 that srd uses.)  The workflow's package list
should match `README.packages`.
