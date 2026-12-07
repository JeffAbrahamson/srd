#!/bin/bash

# Test that -v times each Argon2id run, so that the cost of an unlock
# can be seen.

export LOGNAME=kdf-timing
pass=$(date +%s.%N)

fail() {
    echo "$@"
    exit 1
}

make clean-test

# Test mode uses libsodium's minimum cost:  one pass, 8 KiB.
./srd -T "$pass" --create -m '' > /dev/null ||
    fail "Couldn't create a database."
./srd -v -T "$pass" -k '' 2>&1 > /dev/null |
    grep -q "^Argon2id (1 pass, 8 KiB):  [0-9]*\.[0-9][0-9] s\.$" ||
    fail "-v didn't time the unlock."
./srd -T "$pass" -k '' 2>&1 > /dev/null | grep -q Argon2id &&
    fail "The unlock was timed without -v."

make clean-test
