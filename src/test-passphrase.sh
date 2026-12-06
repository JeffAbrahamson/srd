#!/bin/bash

# Test --suggest-passphrase, and -v's report on the password's
# strength.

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


# Under -v, a weak password is called weak, with reasons and advice,
# on stderr only, and without being quoted.
make clean-test
weak=Password123!
results=$(./srd -v -T $weak --create -m '' 2>&1 > /dev/null)
echo "$results" | grep -q "^Password strength:  weak" ||
    fail "A weak password wasn't called weak:  $results"
echo "$results" | grep -q "Weakness:  " || fail "No reasons given:  $results"
echo "$results" | grep -q "srd --suggest-passphrase" ||
    fail "No advice given:  $results"
echo "$results" | grep -q -F "$weak" && fail "The report quoted the password."
./srd -v -T $weak -k '' 2> /dev/null | grep -q "strength" &&
    fail "The strength report went to stdout."

# A suggested password is called strong, without advice.
make clean-test
strong=$(./srd -T "$pass" --suggest-passphrase)
results=$(./srd -v -T "$strong" --create -m '' 2>&1 > /dev/null)
echo "$results" | head -1 | grep -q "^Password strength:  strong" ||
    fail "A suggested password wasn't called strong:  $results"
echo "$results" | grep -q "srd --passwd" &&
    fail "Advised changing a strong password."

# Changing the password reports on the new one, labelled as such.
results=$(./srd -v -T "$strong" --passwd 2>&1 > /dev/null)
echo "$results" | grep -q "^New password strength:  " ||
    fail "The new password wasn't reported on:  $results"

# Without -v, nothing is said.
./srd -T "$strong" -k '' 2>&1 | grep -q "strength" &&
    fail "Reported strength without -v."

make clean-test
