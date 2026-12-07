#!/bin/bash

# Test the key agent:  --agent, its use by later commands, --forget,
# its timeouts, and starting again with the password when it goes
# away during an edit.

export LOGNAME=agent
pass=$(date +%s.%N)
# A private runtime directory, so that no other agent is reached.
XDG_RUNTIME_DIR=$(mktemp -d) || exit 1
export XDG_RUNTIME_DIR
export EDITOR=./test_editor.sh
socket=$XDG_RUNTIME_DIR/srd/agent-test

cleanup() {
    ./srd -T x --forget > /dev/null 2>&1
    rm -rf "$XDG_RUNTIME_DIR"
    rm -f test_$pass-forgetful test_$pass-meddler test_$pass-deleter
}
trap cleanup EXIT

fail() {
    echo "$@"
    exit 1
}

# Print record $1's payload, opening the database with password $2.
payload() {
    ./srd -T "$2" -f -E "$1" 2> /dev/null | tail -n +2 | sed 's/^  //'
}

make clean-test
./srd -T "$pass" --create -m '' > /dev/null || fail "Couldn't create."
printf '[alpha]\none\n' | ./srd -T "$pass" -e > /dev/null ||
    fail "Couldn't add a record."
./srd -T wrong -k '' > /dev/null 2>&1 &&
    fail "A wrong password worked without an agent."

# A wrong password starts no agent.
./srd -T wrong --agent > /dev/null 2>&1 && fail "--agent took a wrong password."
[ -e "$socket" ] && fail "A wrong password left a socket."

# With the agent, commands need no password (so a wrong one is
# ignored), and say that they used the agent.
./srd -T "$pass" --agent 2> /dev/null || fail "--agent failed."
[ -S "$socket" ] || fail "No socket."
[ "$(stat -c %a "$XDG_RUNTIME_DIR/srd")" = 700 ] ||
    fail "The agent's directory isn't private."
err=$(./srd -T wrong -k '' 2>&1 > /dev/null) ||
    fail "The agent's key didn't open the database."
echo "$err" | grep -q "using the agent's key" ||
    fail "Didn't say the agent was used:  $err"
[ "$(payload alpha wrong)" = one ] || fail "Couldn't read through the agent."
printf '[alpha]\ntwo\n' | ./srd -T wrong -e alpha > /dev/null 2>&1 ||
    fail "Couldn't edit through the agent."
printf '[beta]\nthree\n' | ./srd -T wrong -e > /dev/null 2>&1 ||
    fail "Couldn't add through the agent."
./srd -T wrong -V > /dev/null 2>&1 || fail "Couldn't validate through the agent."

# Changing the password needs the password.
./srd -T wrong --passwd > /dev/null 2>&1 &&
    fail "--passwd used the agent."

# --forget, and then the password is needed again.
./srd -T x --forget 2>&1 | grep -q "forgotten" || fail "--forget failed."
sleep 1
[ -e "$socket" ] && fail "The socket outlived --forget."
./srd -T wrong -k '' > /dev/null 2>&1 &&
    fail "A wrong password worked after --forget."
[ "$(payload alpha "$pass")" = two ] || fail "The edit wasn't saved."
[ "$(payload beta "$pass")" = three ] || fail "The new record wasn't saved."

# The agent forgets after going unused, and after its life, even if
# used.
SRD_TEST_AGENT_IDLE=2 ./srd -T "$pass" --agent 2> /dev/null ||
    fail "--agent failed."
sleep 4
./srd -T wrong -k '' > /dev/null 2>&1 && fail "The agent outlived its idle time."
SRD_TEST_AGENT_LIFE=3 ./srd -T "$pass" --agent 2> /dev/null ||
    fail "--agent failed."
for i in 1 2 3 4 5; do
    sleep 1
    ./srd -T wrong -k '' > /dev/null 2>&1 || break
done
./srd -T wrong -k '' > /dev/null 2>&1 && fail "The agent outlived its life."

# A test hook can't lengthen the timeouts:  agent_test.cc checks the
# clamp.

# If the agent goes away while the editor is open, srd starts again
# with the password and saves the edit.
cat > test_$pass-forgetful <<'EOS'
#!/bin/bash
./srd -T x --forget > /dev/null 2>&1
cat > "$1"
EOS
chmod +x test_$pass-forgetful
./srd -T "$pass" --agent 2> /dev/null || fail "--agent failed."
err=$(printf '[alpha]\nfour\n' |
          EDITOR=./test_$pass-forgetful ./srd -T "$pass" -e alpha 2>&1 \
                > /dev/null) || fail "The edit failed:  $err"
echo "$err" | grep -q "agent went away" || fail "No fallback:  $err"
[ "$(payload alpha "$pass")" = four ] || fail "The fallback lost the edit."

# If the record changed meanwhile, srd asks before saving over it; a
# refusal keeps the edit in a private file.
cat > test_$pass-meddler <<EOS
#!/bin/bash
./srd -T x --forget > /dev/null 2>&1
printf '[alpha]\nfive\n' | EDITOR=./test_editor.sh ./srd -T "$pass" -e alpha \
    > /dev/null 2>&1
printf '[alpha]\nsix\n' > "\$1"
EOS
chmod +x test_$pass-meddler
./srd -T "$pass" --agent 2> /dev/null || fail "--agent failed."
err=$(echo no | EDITOR=./test_$pass-meddler ./srd -T "$pass" -e alpha 2>&1)
echo "$err" | grep -q "Save your version over it" ||
    fail "Didn't ask before saving over a change:  $err"
[ "$(payload alpha "$pass")" = five ] || fail "Saved over a change."
kept=$(echo "$err" | sed -n 's/.*Your edit is in \(.*\), which.*/\1/p')
[ -n "$kept" ] && [ "$(cat "$kept")" = "$(printf "[alpha]\n  six")" ] ||
    fail "The edit wasn't kept:  $err"

# If the record is gone, srd asks before adding the edit as a new one;
# yes adds it.
cat > test_$pass-deleter <<EOS
#!/bin/bash
./srd -T x --forget > /dev/null 2>&1
./srd -T "$pass" -x alpha > /dev/null 2>&1
printf '[alpha]\nseven\n' > "\$1"
EOS
chmod +x test_$pass-deleter
./srd -T "$pass" --agent 2> /dev/null || fail "--agent failed."
err=$(echo yes | EDITOR=./test_$pass-deleter ./srd -T "$pass" -e alpha 2>&1)
echo "$err" | grep -q "can no longer be found" ||
    fail "Didn't ask about a record that went:  $err"
[ "$(payload alpha "$pass")" = seven ] || fail "The edit wasn't added:  $err"

# The agent starts even with stdin closed.
./srd -T "$pass" --agent <&- 2> /dev/null || fail "--agent failed with stdin closed."
./srd -T wrong -k '' > /dev/null 2>&1 || fail "That agent doesn't work."
./srd -T x --forget > /dev/null 2>&1

make clean-test
