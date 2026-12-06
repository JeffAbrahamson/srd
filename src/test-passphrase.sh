#!/bin/bash

# Test --suggest-passphrase.

export LOGNAME=passphrase
pass=$(date +%s.%N)

fail() {
    echo "$@"
    exit 1
}

make clean-test

# A suggestion asks for no password, prints only the words on stdout,
# and draws them from the word list.
words=$(./srd -T "$pass" --suggest-passphrase < /dev/null) ||
    fail "--suggest-passphrase failed."
[ 6 = $(echo "$words" | wc -w) ] || fail "Expected six words:  $words"
for w in $words; do
    grep -q "	$w\$" eff_large_wordlist.txt ||
	fail "Suggested a word not in the list:  $w"
done
[ 3 = $(./srd -T "$pass" --suggest-passphrase=3 | wc -w) ] ||
    fail "--suggest-passphrase=3 didn't give three words."
./srd -T "$pass" --suggest-passphrase=0 > /dev/null 2>&1 &&
    fail "--suggest-passphrase=0 succeeded."
[ "$(./srd -v -T "$pass" --suggest-passphrase=2 2>&1 > /dev/null)" = \
      "About 25 bits." ] ||
    fail "-v didn't give the suggestion's strength."

make clean-test
