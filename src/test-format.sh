#!/bin/bash

# Test the database format (srd.header, Argon2id, XChaCha20-Poly1305).

pass=$(date +%s.%N)
tmp_file=test_$pass
echo setting pass=$pass
export EDITOR=./test_editor.sh
export LOGNAME=format
db_dir=srd-test-0000-$LOGNAME

fail() {
    echo "$@"
    exit 1
}

flip_last_byte() {
    python3 -I -c '
import sys
data = bytearray(open(sys.argv[1], "rb").read())
data[-1] ^= 1
open(sys.argv[1], "wb").write(data)' "$1"
}

make clean-test

# Creating the first database creates the header.
printf '[k]\nv\n' | ./srd -T $pass --create -e > /dev/null ||
    fail "Creating a database failed."
[ -s $db_dir/srd.header ] || fail "Creating a database made no header."
printf '[k2]\nv2\n' | ./srd -T $pass -e > /dev/null || fail "Adding failed."
[ "$(./srd -T $pass -E k)" = "$(printf '[k]\n  v')" ] ||
    fail "Record didn't read back."

# The root's name is 64 hex digits.
root=$(ls $db_dir | grep -E '^[0-9a-f]{64}$')
[ 1 = $(echo "$root" | grep -c .) ] ||
    fail "Expected one root, found:  $root"

# Nothing else has changed since the header was made, so these are
# the database's records.
leaves=($(find $db_dir -type f -newer $db_dir/srd.header \
	       ! -name lock ! -name srd.header ! -name "$root"))
[ 2 = ${#leaves[@]} ] || fail "Expected two records, found:  ${leaves[*]}"

# The database may not be created again.
./srd -T $pass --create -m '' > /dev/null 2>&1 &&
    fail "Created a database over an existing one."

# Copying one record's file over another's is detected.
cp ${leaves[0]} $tmp_file
cp ${leaves[1]} ${leaves[0]}
./srd -T $pass --validate > /dev/null 2>&1 &&
    fail "A record copied over another went unnoticed."
cp $tmp_file ${leaves[0]}
./srd -T $pass --validate > /dev/null ||
    fail "The restored record didn't validate."

# A changed header changes the keys, so the root can't be found.
cp $db_dir/srd.header $tmp_file
flip_last_byte $db_dir/srd.header
results=$(./srd -T $pass -E k 2>&1) && fail "Opened with a changed salt."
[ "$results" = "srd:  Root doesn't exist.  (Incorrect password?)" ] ||
    fail "Changed salt:  unexpected output:  $results"

# A damaged header is reported.
head -c 10 $tmp_file > $db_dir/srd.header
results=$(./srd -T $pass -E k 2>&1) && fail "Opened with a damaged header."
echo "$results" | grep -q "header (srd.header) is damaged" ||
    fail "Damaged header:  unexpected output:  $results"
cp $tmp_file $db_dir/srd.header
./srd -T $pass --validate > /dev/null ||
    fail "The restored header didn't work."

# A missing header is reported as such, and no database may be
# created until it's back:  a new header would have a new salt.
lost="This directory holds an srd database, but its header (srd.header) is missing, and without it no password opens the database.  Restore srd.header from a backup or another machine."
mv $db_dir/srd.header $tmp_file
results=$(./srd -T $pass -E k 2>&1) && fail "Opened without a header."
[ "$results" = "srd:  $lost" ] ||
    fail "Missing header:  unexpected output:  $results"
results=$(./srd -T other-$pass --create -m '' 2>&1) &&
    fail "Created a database while the header was missing."
[ "$results" = "Failed to create new database:  $lost" ] ||
    fail "Create without header:  unexpected output:  $results"
[ ! -e $db_dir/srd.header ] || fail "Made a header while one was missing."

# Without the root as well, the records can't be told from format 1's,
# and still no database may be created.
mv $db_dir/$root $tmp_file.root
results=$(./srd -T $pass -E k 2>&1) && fail "Opened without header or root."
echo "$results" | grep -q "holds record files but no header" ||
    fail "Missing header and root:  unexpected output:  $results"
./srd -T other-$pass --create -m '' > /dev/null 2>&1 &&
    fail "Created a database beside headerless records."
[ ! -e $db_dir/srd.header ] || fail "Made a header beside headerless records."
mv $tmp_file.root $db_dir/$root
mv $tmp_file $db_dir/srd.header
./srd -T $pass --validate > /dev/null ||
    fail "The returned header didn't work."

# A directory that can't be listed can't be checked, so nothing may be
# created in it.
unlistable=srd-test-0000-$LOGNAME-unlistable
mkdir -m 300 $unlistable
results=$(LOGNAME=$LOGNAME-unlistable ./srd -T $pass --create -m '' 2>&1)
status=$?
# Before anything can fail:  clean-test can't remove it otherwise.
chmod 700 $unlistable
[ 0 != $status ] ||
    fail "Created a database in a directory that can't be listed."
echo "$results" | grep -q "Failed to list the database directory" ||
    fail "Unlistable directory:  unexpected output:  $results"
[ ! -e $unlistable/srd.header ] ||
    fail "Made a header in an unlistable directory."

rm $tmp_file
make clean-test
