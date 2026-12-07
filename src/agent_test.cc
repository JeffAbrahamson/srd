/*
  Copyright 2026  Jeff Abrahamson

  This file is part of srd.

  srd is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  srd is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with srd.  If not, see <http://www.gnu.org/licenses/>.
*/

#include <filesystem>
#include <iostream>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "srd.h"

using namespace srd;
using namespace std;

namespace {

int check(bool ok, const string &what) {
  if (ok)
    return 0;
  cout << "Failed:  " << what << endl;
  return 1;
}

/*
  The agent encrypts and decrypts only under the contexts srd uses, so
  that it isn't a general encryption service.
*/
int test_contexts() {
  int errors = 0;
  const string root(64, 'a');
  errors += check(agent_context_ok("root:" + root, root), "its own root");
  errors += check(!agent_context_ok("root:" + string(64, 'b'), root),
                  "another root");
  errors += check(!agent_context_ok("root:", root), "an empty root name");
  errors += check(agent_context_ok("leaf:07Cu7WJqNp+65jclJM2Et1Gl_j0N8_nph4"
                                   "11M3y0M6w=",
                                   root),
                  "a record");
  errors += check(!agent_context_ok("leaf:", root), "an empty record name");
  errors += check(!agent_context_ok("leaf:../x", root), "a path");
  errors += check(!agent_context_ok("leaf:" + string(65, 'a'), root),
                  "a long record name");
  errors += check(!agent_context_ok("other:x", root), "another role");
  errors += check(!agent_context_ok("", root), "no context");
  return errors;
}

// Test hooks may shorten the agent's timeouts, never lengthen them.
int test_clamp() {
  int errors = 0;
  errors += check(5 == clamp_agent_seconds(5, agent_idle_seconds), "short");
  errors += check(agent_idle_seconds ==
                      clamp_agent_seconds(1000000, agent_idle_seconds),
                  "long");
  errors += check(1 == clamp_agent_seconds(0, agent_idle_seconds), "zero");
  return errors;
}

/*
  The socket's directory must be private to the user, and
  $XDG_RUNTIME_DIR absolute and no symbolic link.
*/
int test_dir() {
  int errors = 0;
  const filesystem::path base =
      filesystem::temp_directory_path() /
      ("srd-agent-test-" + to_string(getpid()));
  filesystem::remove_all(base);
  filesystem::create_directory(base);
  chmod(base.c_str(), 0700);
  const filesystem::path runtime = base / "runtime";
  filesystem::create_directory(runtime);

  unsetenv("XDG_RUNTIME_DIR");
  errors += check(agent_dir(true).empty(), "no $XDG_RUNTIME_DIR");
  setenv("XDG_RUNTIME_DIR", "relative", 1);
  errors += check(agent_dir(true).empty(), "a relative $XDG_RUNTIME_DIR");

  setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
  chmod(runtime.c_str(), 0755);
  errors += check(agent_dir(true).empty(), "an open $XDG_RUNTIME_DIR");
  chmod(runtime.c_str(), 0700);
  errors += check(agent_dir(false).empty(), "no srd directory yet");
  const string dir = agent_dir(true);
  errors += check(dir == (runtime / "srd").string(), "a private one");
  errors += check(agent_dir(false) == dir, "found again");
  chmod(dir.c_str(), 0750);
  errors += check(agent_dir(false).empty(), "an open srd directory");
  chmod(dir.c_str(), 0700);

  const filesystem::path link = base / "link";
  filesystem::create_directory_symlink(runtime, link);
  setenv("XDG_RUNTIME_DIR", link.c_str(), 1);
  errors += check(agent_dir(false).empty(), "a symbolic link");

  // No agent, so nothing to use or forget.
  setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
  errors += check(ForgetResult::NoAgent == forget_agent(),
                  "forgetting without an agent");
  errors += check(!agent_failed(), "no failure recorded");

  filesystem::remove_all(base);
  return errors;
}
}

int main() {
  cout << "Testing agent.cc" << endl;
  mode(Testing, true);
  mode(Verbose, false);
  int errors = test_contexts() + test_clamp() + test_dir();
  return errors ? 1 : 0;
}
