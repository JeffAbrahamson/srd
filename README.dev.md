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
  created can't make guessing cheap.  The costs are libsodium's
  "moderate" level (3 passes, 256 MiB, about half a second on a recent
  machine), and aren't configurable:  a higher cost is paid at every
  unlock and buys only a few bits (2 to 4 for "sensitive", at about
  five times the work), where one more random word buys 12.9.  Under
  `-v`, srd times each Argon2id run.  If the header goes missing (by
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
`agent.cc` (tested by `agent_test.cc` and `test-agent.sh`) is the key
agent, both its server and the `Key` that asks it (see "Key agent"
below).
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

## Key agent

Typing a long passphrase, and waiting for Argon2id, at every command
is what pushes people towards short passwords.  The agent lets one
unlock serve the commands that follow, for a while.  Nothing holds a
key unless the user asks (`srd --agent`), though every command looks
for an agent; it changes no file format.

**It never hands out the key.**  Like ssh-agent, which signs on
request rather than giving out the private key, srd's agent keeps the
database's encryption key and does the three things srd needs a key
for (`Key::encrypt`, `Key::decrypt` and `Key::keyed_hash`) on request,
and only as srd uses them:  it encrypts and decrypts only under the
contexts `root:` with its own root's name and `leaf:` with a valid
record file name, makes every nonce itself, and hashes only
`"checksum"`.  `Key` becomes an interface, with a local implementation
(today's class) and one that asks the agent; nothing else changes.
The agent holds the encryption subkey and the root's name, never the
passphrase or the master key, so it skips the Argon2id, and nothing
it holds opens anything else.

Someone who reaches the agent while it runs takes no key away, but
it doesn't undo everything when it forgets.  While it runs, they can
read and change the database, learn the checksum key (which is in
the index), and have the agent encrypt files of their choosing, which
they can plant in the database later.  Once it forgets, they can't
read records written afterwards.  A `--passwd` stops them planting
files afterwards, but carries over whatever is in the database when
it runs, forgeries and changes included, and keeps the checksum key,
as it always does (see README.md's known issues).  So after suspected
misuse, change the password and check the records against a backup
from before it.

**Which database.**  The agent serves the database it was started
for, and answers only requests carrying its directory header's digest
(BLAKE2b of the header's bytes).  That digest is the same in every
copy of the directory (synced, backed up), so it answers for those
too.  Databases with different passwords in one directory share a
header, and the agent can't tell which is meant:  it opens the one it
holds.  So whenever srd uses the agent, it says so on stderr
(`srd:  using the agent's key (srd --forget to type a password)`),
and README.md says how to reach another database.

Each agent has a random session ID, which it gives with the root's
name, and every later request in the command carries it.  An agent
that doesn't know the ID (because another has replaced it, perhaps
for another database in the same directory) refuses, and srd falls
back as if the agent had gone.  So one command never mixes two
agents' keys.

**Life cycle.**

- `srd --agent` asks for the password as any command does, and opens
  the database to prove it right.  Under a lock (`flock` on
  `agent.lock`, below), it tells any running agent to forget,
  removes a stale socket, and starts the new agent:  it forks and
  execs srd afresh (`/proc/self/exe`, with an argument no user would
  type), so that the agent inherits none of the parent's memory:  not
  the passphrase, not the decrypted index.  The key, root name and
  digest go to it over a pipe, never in arguments or the environment;
  the agent puts them in fresh `sodium_malloc()` memory and the
  parent wipes its copies.  The agent closes every other descriptor,
  calls `setsid()`, points stdio at `/dev/null` and changes to `/`;
  it disables core dumps itself, since exec makes the process
  dumpable again.  The lock's descriptor and the pipes are
  close-on-exec; the agent gets only the read end of one, as stdin,
  for the hand-off, and the write end of the other, as stdout, to say
  it is listening, and then points both at `/dev/null`.  The parent
  returns once the agent says it is listening.
- The agent forgets (wipes the key and exits) after 15 minutes
  without a request for its digest, and in any case 4 hours after it
  started, so that a loop or prompt hook running srd can't keep it
  alive for ever.  It measures both on `CLOCK_BOOTTIME`, which, unlike
  the monotonic clock, counts time suspended, and checks both before
  answering any request, since its own timeouts stop during
  suspend.
- `srd --forget` tells it to forget at once; so does a successful
  `--passwd`.  An agent that doesn't answer (busy, or stopped) may
  still hold the key, and `--forget` says so.
- Every few seconds, and before answering, the agent checks that its
  socket's path still names its own socket (the device and inode
  `stat()` gave just after `bind()`; `fstat()` of the socket gives
  another), and forgets if not.  So when logging out removes
  `$XDG_RUNTIME_DIR` (systemd does, even where user processes outlive
  the session), or another agent replaces it, no agent lingers
  unreachable.  An agent told to forget removes its socket before it
  replies, while the new agent's starter holds the lock, so that it
  can't remove the new agent's socket afterwards.

**Use.**  A command that would ask for the password first asks the
agent for the root's name, sending the header digest.  If the agent
answers and that root exists, the command uses the agent for every
key operation.  Otherwise it asks for the password, as without an
agent, so an absent, stale or mismatched agent costs nothing.  If
the agent goes away or refuses during a command (it expired while an
editor was open, say), srd says so, asks for the password, and
starts the command again with a key it derives itself, discarding
everything the agent told it.  Only an edit's new text is kept:  srd
finds the record afresh, and if its stored text is still what the
editor was given, saves the new text.  If not (another srd changed
it meanwhile, or something posing as the agent lied), or the record
can't be found, srd asks before saving.  srd gives three tries at
the password.  Whenever the edit isn't saved, srd
leaves it in a new private temporary directory (in memory where
possible), in the format `--import` reads, and says where, so that
nothing typed is lost.  A listing cut short by the agent going away
starts again too, so it may print some records twice.  If the agent
goes away in the moment between saving a record and saving the
index, and the edit changed what the command matched on, srd may not
find the record, and adding the edit as new leaves two.  `--create`
and `--passwd` never use the agent:  creating a database and changing
its password should prove the password is known.  With the agent,
there is no password to judge, so `-v` gives no strength report.

**Where it listens.**  A Unix socket, `$XDG_RUNTIME_DIR/srd/agent`,
beside its lock file `agent.lock`.  srd requires `$XDG_RUNTIME_DIR` to
be absolute, not a symbolic link, owned by the user and mode 0700;
otherwise `--agent` refuses and other commands don't look for an
agent.  srd creates `srd/` mode 0700 and refuses it, or the socket,
if it is a symbolic link, isn't owned by the user, or is open to
anyone else.  Each side checks with `SO_PEERCRED` that the other runs
as the same user, and the agent drops any connection that doesn't.
The client also requires the agent to be running the same srd
executable as itself:  the agent reports the device and inode of its
`/proc/self/exe`, and the client compares them with its own.  (The
client can't look at the agent's `/proc/<pid>/exe` itself, since srd
is non-dumpable.)  This mainly keeps a command from talking to an
agent from another build:  after srd is rebuilt or upgraded, a
running agent no longer passes, and srd asks for the password.  It
doesn't stop a process running as the user from starting srd as an
agent with a key of its own.
Each connection carries one request:  an operation byte, then (but
for forgetting) the digest, then for encryption, decryption and
hashing the session ID, a length-prefixed context, and a
length-prefixed text of at most 64 MiB (a larger record falls back to
the password).  Both sides set send and receive timeouts, and the
agent allows a whole request and its reply 10 seconds, so that
neither a stalled or trickling client nor a stopped agent can hang
the other; a client
that times out falls back to the password.  The agent checks its
deadlines and its socket again once a request has arrived, before
acting on it.

**Memory.**  The agent keeps the key in `sodium_malloc()` memory,
locked against swap (where the memory-lock limit allows), guarded,
and `sodium_mprotect_noaccess()` except during an operation, as
every `LocalKey` now is.  It runs non-dumpable with core dumps off, as
every srd does.  The plaintext of records it decrypts or encrypts
passes through its ordinary memory, which it wipes after each
request, answered or not.
Hibernation writes locked memory to disk too:  a hibernation while
the agent holds the key puts it in the image.

**What it changes.**  Without the agent, the key exists only while a
srd command runs.  With it, until the agent forgets, any process
running as the user can read and change the database without the
password, including one in a container or sandbox that runs as the
user and can see `$XDG_RUNTIME_DIR`.  And every srd command trusts
whatever answers on the socket as far as the checks above go:  a
process running as the user that gets past them could show srd
invented records and see what is typed into it.  This holds even if
the user never runs `--agent`, since every command asks first.  A
process running as the user could already watch for the password
being typed, so this widens a
window rather than opening a new door, but it is a wider window, and
README.md's known issues say so.  Another user, even with the same
group, can't use the agent; root can, as it always could.  The agent
keeps nothing on disk, so the design criteria are untouched:  it is a
convenience on one machine, not state the database depends on.

**Test mode.**  In test mode the agent's socket is `agent-test`, so
a test command never reaches a real agent.  `test-agent.sh`, the only
test that starts one, also points `$XDG_RUNTIME_DIR` at a private
directory of its own, so that no other test reaches its agent.
A test command asks the agent before using its `-T` password, so a
test can show the agent was used by giving a wrong one.
`SRD_TEST_AGENT_IDLE` and `SRD_TEST_AGENT_LIFE` (seconds), honoured
only in test mode, shorten the timeouts so that they can be tested;
they can't lengthen them.  The parent reads them and passes them, and
whether it is in test mode, down the pipe, so the agent never reads
its own environment.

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
