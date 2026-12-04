#!/bin/bash

# Test that srd refuses a format 1 database, which it no longer reads,
# with a message that says why, and leaves it untouched.
# test.d/format1-db.tgz was made by srd before format 2 existed.

pass=format1-test-db
export LOGNAME=format1		# Names the fixture's directory.
db_dir=srd-test-0000-$LOGNAME
message="This directory holds record files but no header (srd.header).  Either they are in srd's old format (format 1), which this srd no longer reads (see \"File format conversion\" in README.md), or they belong to a database whose header is missing:  restore srd.header from a backup or another machine."
no_root="srd:  Root doesn't exist.  (Incorrect password?)"

fail() {
    echo "$@"
    exit 1
}

make clean-test
tar xzf test.d/format1-db.tgz
before=$(cd $db_dir && ls -l --time-style=+%s.%N | md5sum)

# The right password and a wrong one get the same answer:  srd no
# longer derives format 1 names, so it can't tell them apart.
for p in $pass wrong-password; do
    results=$(./srd -T $p -f '' 2>&1) && fail "Opened a format 1 database."
    [ "$results" = "srd:  $message" ] ||
	fail "Expected the format 1 message, got:  $results"
done
./srd -T $pass --passwd > /dev/null 2>&1 &&
    fail "Changed the password of a format 1 database."
# They might be a format 2 database's records whose header and root
# are missing, so no database may be created beside them.
results=$(./srd -T new-$pass --create -m '' 2>&1) &&
    fail "Created a database beside headerless records."
[ "$results" = "Failed to create new database:  $message" ] ||
    fail "Create beside format 1:  unexpected output:  $results"
[ "$(cd $db_dir && ls -l --time-style=+%s.%N | md5sum)" = "$before" ] ||
    fail "The format 1 database changed."

# Beside a header (as when a database was created there before
# format 1 was retired), format 1 files look like any other
# password's.
LOGNAME=format1-other ./srd -T new-$pass --create -m '' > /dev/null ||
    fail "Creating a database elsewhere failed."
cp srd-test-0000-format1-other/srd.header $db_dir/
results=$(./srd -T $pass -f '' 2>&1) && fail "Opened a format 1 database."
[ "$results" = "$no_root" ] ||
    fail "Format 1 beside a header:  unexpected output:  $results"

# A directory with nothing but a lock is just empty.
make clean-test
mkdir -m 700 $db_dir
touch $db_dir/lock
results=$(./srd -T $pass -f '' 2>&1) && fail "Opened an empty directory."
[ "$results" = "$no_root" ] ||
    fail "Empty directory:  unexpected output:  $results"

make clean-test
