# This is the release branch of srd.

srd is a secure rolodesk, which is a bit of a retro name for an
encrypted set of notes.  In modern parlance, it might be called a
password vault, but the idea is to be able to write and retrieve
arbitrary bits of text.

I developed srd on an ubuntu linux system.  There's no real reason to
suspect it wouldn't work elsewhere, but that hasn't been tested.

There's a library if you want to use the code in another context with
minimal hacking.

*srd changed file format in November 2026, to stronger encryption
 and password hashing.  Since December 2026 it no longer reads the
 old format; an older srd converts.  See below.*

*srd changed file format in May 2015.  See below if this affects you.
 You will know it affects you because you can't read your srd files
 anymore.*

## Want to use it?

The code is stable, and I believe it works.  There are reasonably
extensive regtests that convince me of this.  I use it and trust my
secrets (bank passwords, online account info, etc.) to it.  Send me
mail with feedback.  As always (see src/COPYING), you accept that it
may not work for you.  If it doesn't, I'd appreciate hearing of a
reproducible case of the failure.

## Why did I write this?

I wrote a short python script once upon a time to do something
similar.  I developed a bunch of features I wanted to add.  It became
a rewrite.  As an exercise, I decided to see how much longer it would
take to write it in C++ rather than python.  (Answer:  about five times
longer.)  And it amuses me.  And it pushes me to look at some new
libraries and language features that I don't get to use at work.

The other answer, since there's no shortage of password vaults out
there, is that (1) I wanted something that lives nicely on the
commandline, and (2) I wanted to understand the code so that I'm sure
it's doing what I want.  Those could probably both have been satisfied
more easily without writing code, but would have left me less happy.

# Here's the usage message:
````
srd <options> [key-match-pattern]

  Pattern matching options (-m, -D, -d) may be repeated.
    Multiple key patterns (-m) match as inclusive or.
    Multiple payload patterns (-d) match as and (but cf. -J).
    Multiple key-or-payload patterns (-D) match as inclusive or.
  Key-match-pattern, if present, is the same as specifying -m.
  To create a new record, use -e with no pattern.

Allowed options:

General options:
  -h [ --help ]                   Produce help message
  -R [ --read-only ]              Read-only, do not persist data
  --database-dir arg              Name of directory to use for database instead
                                  of default
  -v [ --verbose ]                Emit debugging information, and say how
                                  strong the password is

Actions (if none, then match):
  -e [ --edit ]                   Edit record
  -x [ --delete ]                 Delete the results of an (exact) key match.
                                  Conceptually -E -m arg, can be used with
                                  -mDd.
  -X [ --delete-all ]             Delete all matches.  Conceptually equivalent
                                  to -m arg, can be used with -mDd.  If more
                                  than one match, will request confirmation.
  -p [ --passwd ]                 Change password (no other options permitted)
  --agent                         Unlock the database and keep its key in an
                                  agent, so that the commands that follow ask
                                  for no password.  The agent forgets the key
                                  after 15 minutes unused, or 4 hours in all.
                                  Needs $XDG_RUNTIME_DIR.
  --forget                        Tell the agent to forget the key now
  --suggest-passphrase [=N(=6)]   Print a passphrase of N (default 6) words
                                  chosen at random from the EFF's word list,
                                  each adding about 12.9 bits, and quit.  Asks
                                  for no password.  Use --suggest-passphrase=N
                                  to choose N.
  --create                        Create database.  The database is identified
                                  by a hash of the password, so --create
                                  distinguishes between creating a new database
                                  and mistyping the password.
  --import arg                    Import a text file.  The format is the same
                                  as that output by -f:  a line "[KEY]" starts
                                  a record with key KEY, and each following
                                  line, less its two spaces of indent, is a
                                  line of that record's data (payload).  An
                                  empty line is an empty line of data.  Keys
                                  that already exist are pointed out before
                                  confirming; import never replaces a record.
  -V [ --validate ]               Confirm that all records are loadable and
                                  consistent
  --checksum                      Compute and display whole database checksum
                                  (all keys and payloads together)
  --checksum-by-key               Compute and display database checksum by key,
                                  restrictable by matching options

Matching options:
  -m [ --match-key ] arg          Restrict to records whose keys match
  -D [ --match-data-or-key ] arg  Restrict to records whose key or data match
  -d [ --match-data ] arg         Restrict to records whose data match all
                                  patterns (cf. -J)
  -E [ --exact-match ]            Exact key match
  -i [ --ignore-case ]            Match without case.  (Does not affect
                                  -g,--grep.)
  -J [ --disjunction ]            When matching multiple patterns against
                                  payloads with -d, --match-data, use inclusive
                                  or (any hit is sufficient)

Display options:
  -k [ --keys-only ]              Display keys only (default true if multiple
                                  matches, false for single match)
  -f [ --full-display ]           Display full data (default true for single
                                  match, false for multiple matches)
  -g [ --grep ] arg               Output filter for data

Test options (don't use outside regression tests):
  -T [ --TEST ] arg               Test mode, use local data directory, specify
                                  password on commandline

````

## Choosing a password

Anyone who gets a copy of your database directory (from a backup, a
sync service, a lost laptop) can try guesses at your password on their
own machines, as many and for as long as they like.  srd makes each
guess slow and memory-hungry (Argon2id), but a guessable password is
still the easiest way in.  (`srd -v` shows how long that takes at
each unlock.  Each guess costs an attacker the same work, though they
can run many at once.)

`srd --suggest-passphrase` prints six words chosen at random, which
is about 77 bits:  far beyond guessing, and easier to type than a
string of random characters.  `--suggest-passphrase=N` gives N words,
about 12.9 bits each (with `-v`, srd also prints the total on
stderr).  The words come from the EFF's large word list, compiled into
srd, so the suggestion never leaves your machine.

With `-v`, srd says how strong the password you typed is, and if it
isn't strong, why, and that you might change it with `srd --passwd`.
The report goes to stderr and never quotes the password.  Judging a
password's strength is easily fooled, so srd says only what it can
stand behind.  It calls a password weak when zxcvbn, which tends to
overrate passwords, still finds it weak (it contains common words, a
keyboard pattern, a date, ...).  It judges a passphrase made only of
the list's words, in any case, run together or separated by spaces,
hyphens, dots, underscores or commas, by how many words it has (unless
zxcvbn already finds it weak):  three or fewer is weak, four or five
fair, and six or more strong, if you chose them at random, as
`--suggest-passphrase` does.  Anything else, such as list words with a
digit or a misspelling, or a random password from a password manager,
it says it can't vouch for.

The word list is the EFF's large word list for random passphrases
(https://www.eff.org/dice), by the Electronic Frontier Foundation,
used under the Creative Commons Attribution 3.0 United States licence
(https://creativecommons.org/licenses/by/3.0/us/).  It is unchanged,
in `src/eff_large_wordlist.txt`.

## Typing the password less often

`srd --agent` asks for your password, checks it, and starts a small
background process, the agent, that keeps the database's key.  The
commands that follow ask for no password:  they ask the agent to
decrypt and encrypt for them.  The agent never hands the key out.  It
forgets the key once it has gone unused for 15 minutes, or 4 hours
after it started, whichever comes first, and at once on
`srd --forget` or a password change.  `--create` and `--passwd` always
ask for the password.

The agent needs `$XDG_RUNTIME_DIR`, which most Linux desktops set:  a
directory in memory that only you can use.  Every command that uses
the agent says so on stderr.  If you keep several databases in one
directory, the agent serves only the one it was started for:  run
`srd --forget` to reach another.  If the agent goes away during a
command (it timed out while your editor was open, say), srd asks for
the password and starts the command again, keeping your edit.

## Known issues / bugs

With `-v`, srd reports how strong your password is, on every run, and
why it's weak if it is.  That report describes your password, so
don't let stderr from `srd -v` go anywhere others can read, such as a
log.  To judge the strength, zxcvbn and srd copy parts of the password
into memory that srd can't wipe; that happens only under `-v`.  A
passphrase from `--suggest-passphrase` stays in your terminal's
scrollback until you clear it.

While the agent holds a key, any program running as you can read
and change the database through it, without the password.  And
whether or not you use `--agent`, every srd command looks for an
agent first, so a program running as you could pose as one:  it
could show srd invented records, and see records you save.  Use
`--agent` only where you trust what runs as you, and `srd --forget`
when you step away.  If you suspect misuse, change the password
(`--passwd`) and check the records against a backup from before it:
a password change carries over whatever is in the database, and
keeps the checksum key.  A hibernation while the agent holds the key
writes it to disk with the rest of memory.

Several srd processes may use one database at once:  a lock in the
database directory serializes changes to the index, so they can't
lose each other's records (test-concurrency.sh checks this).  What
isn't detected is two people editing the *same* record at the same
time:  the later save wins.  Cf. issues #26, #27 (both closed).

The lock only works within one directory on one machine.  If you sync
the database directory between machines, edits to different records
sync cleanly, because each record is its own file.  But if two
machines each add, delete, or rename a record before syncing, both
rewrite the root.  Only one root survives; the other machine's change
is lost or left in a conflict copy, depending on the sync tool.
README.dev.md describes the design criteria behind this.

Editing a record (`-e`) puts it in the clear in a private temporary
directory, in memory if possible (`$XDG_RUNTIME_DIR`, then `$TMPDIR`,
`/dev/shm`, `/tmp`), and removes it when the editor exits.  What
srd can't control is copies your editor keeps elsewhere:  vim's
viminfo saves registers (text you yank or delete) and its undo files
save history, and Emacs may keep backups or auto-saves in a central
directory, or save the kill ring between sessions.  Check your
editor's settings, or use one that keeps nothing.

Changing the password (`--passwd`) re-encrypts and rewrites every
record, because the encryption key is derived from the password
itself.  On a large database that takes a while and makes the next
backup or sync large.  A random master key, stored encrypted under
the password, would make a password change rewrite only one file.
srd doesn't do this on purpose:  with a master key, anyone who has
an old copy of the database and its old password could still decrypt
records written after the change.  Re-encrypting everything means
an old password decrypts only old copies.  (The checksum key does
carry over, so that checksums stay comparable across a password
change.  An old copy and its password therefore reveal that key, and
with it someone could test guesses at a newer record's contents
against its `--checksum-by-key` output, if they also saw that
output.)

A listing reads records' files as it goes, without holding the
database lock.  If another srd deletes a record while the listing
runs, the listing can stop with "The file for a record is missing".
Run it again.  This is rare, and holding the lock for every read
would make readers wait on writers.

## File format conversion

### Format 2 (November 2026)

Databases created since November 2026 use format 2:  the password is
hashed with Argon2id and a random salt (kept in the database
directory's `srd.header`), and every file is encrypted and
authenticated with XChaCha20-Poly1305.  Format 1 hashed the password
without a salt, named the index file after that hash (so a directory
listing was enough to test password guesses), and didn't detect
changes to files.

Since December 2026, srd no longer reads format 1.  Given a
directory of format 1 files and no `srd.header` (that is, where no
format 2 database has been made), it says so, and won't create a
database there.  Once a directory has a header, srd can't tell a
format 1 database from a wrong password, and says only "Root doesn't
exist.  (Incorrect password?)"  Don't create a database there with a
format 1 database's password before converting it:  the older srd
would then find the new, empty database instead of the format 1 one.

To convert a format 1 database, build srd as of commit `d739b6f`
("Protect a directory whose header is lost"), the last that reads
format 1, and with it change the password:

```
srd --passwd
```

Then go back to the current srd.

srd converts only by changing the password, never keeping it:  copies
of the format 1 files may outlive the conversion, in backups, in a
sync service's history, or on another machine.  Their names alone
make the password cheap to guess, and that password would open the
converted database too.

The conversion writes the new database before removing the old one.
If you use the database on several machines, convert on one and let
the change sync; an older srd can't read format 2.

Once converted, delete old copies of the format 1 files where you
can:  in backups, sync history and other machines.  Each one stays
open to cheap password guessing, and so do the records it holds.
