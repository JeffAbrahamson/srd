#!/bin/bash

# Test --kdf-cost, which sets the Argon2id cost of a new directory, and
# -v's timing of each unlock.

export LOGNAME=kdf-cost
pass=$(date +%s.%N)

fail() {
    echo "$@"
    exit 1
}

make clean-test

# A new directory takes the cost chosen, and keeps it.
./srd -T "$pass" --create --kdf-cost=2,3 -m '' > /dev/null ||
    fail "Couldn't create with --kdf-cost."
./srd -v -T "$pass" -k '' 2>&1 > /dev/null |
    grep -q "^Argon2id (2 passes, 3 MiB):  [0-9.]* s\.$" ||
    fail "-v didn't time the unlock at the cost chosen."

# The header is shared, so its cost can't be changed by a later
# database, though the same cost may be asked for.
results=$(./srd -T "$pass-b" --create --kdf-cost=1,3 -m '' 2>&1) &&
    fail "Created a database at a different cost:  $results"
echo "$results" | grep -q "applies only to a new directory" ||
    fail "No explanation for refusing the cost:  $results"
./srd -T "$pass-b" -k '' > /dev/null 2>&1 &&
    fail "The refused database was created anyway."
./srd -T "$pass-c" --create --kdf-cost=2,3 -m '' > /dev/null ||
    fail "Couldn't create a database at the directory's own cost."

# Bad uses are refused, and out of bounds costs even in a new
# directory, where nothing else would stop them.
./srd -T "$pass" --kdf-cost=2,3 < /dev/null > /dev/null 2>&1 &&
    fail "--kdf-cost without --create succeeded."
make clean-test
for bad in fast 2 17,3 2,5000; do
    ./srd -T "$pass-d" --create --kdf-cost=$bad < /dev/null > /dev/null 2>&1 &&
        fail "--kdf-cost=$bad succeeded."
    [ -e srd-test-0000-$LOGNAME/srd.header ] &&
        fail "--kdf-cost=$bad left a header behind."
done

make clean-test
