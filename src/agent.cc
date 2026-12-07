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

/*
  The key agent:  see "Key agent" in README.dev.md.  The agent keeps a
  database's encryption key and does srd's key operations on request,
  so that one unlock serves the commands that follow, without the key
  ever leaving it.
*/

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sodium.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "srd.h"

using namespace srd;
using namespace std;

namespace {

// Operations, and replies.
const char op_hello = 'n', op_encrypt = 'e', op_decrypt = 'd', op_hash = 'h',
           op_forget = 'f';
const char reply_ok = 'o', reply_refused = 'x';

const size_t digest_size = 32, session_size = 32, key_size = 32,
             root_name_size = 64;
// Records larger than this fall back to the password.
const uint32_t max_text = 64 << 20;
// The longest context srd uses:  "root:" and a root's name.
const uint32_t max_context = 128;
const int io_timeout_seconds = 2;
// The most a request may take to arrive, whole.
const int request_seconds = 10;
// How often the agent checks its socket and deadlines while idle.
const int check_interval_ms = 5000;
// What the parent sends the agent down the pipe.
const string handoff_magic = "SRDAGENT1";

bool failed = false;

/* ---------------------------------------------------------------- */
/* Byte strings */

void put_u32(string &out, uint32_t v) {
  for (int i = 0; i < 4; i++)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

void put_u64(string &out, uint64_t v) {
  for (int i = 0; i < 8; i++)
    out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}

uint64_t get_le(const string &in, size_t pos, int n) {
  uint64_t v = 0;
  for (int i = 0; i < n; i++)
    v |= static_cast<uint64_t>(static_cast<unsigned char>(in[pos + i]))
         << (8 * i);
  return v;
}

void wipe(string &s) { sodium_memzero(s.data(), s.size()); }

// Wipe a string however its scope is left.
class Wiped {
public:
  explicit Wiped(string &s) : m_s(s) {}
  ~Wiped() { wipe(m_s); }
  Wiped(const Wiped &) = delete;
  Wiped &operator=(const Wiped &) = delete;

private:
  string &m_s;
};

/* ---------------------------------------------------------------- */
/* Descriptors */

class Fd {
public:
  explicit Fd(int fd = -1) : m_fd(fd) {}
  ~Fd() { reset(); }
  Fd(const Fd &) = delete;
  Fd &operator=(const Fd &) = delete;
  int get() const { return m_fd; }
  int release() {
    const int fd = m_fd;
    m_fd = -1;
    return fd;
  }
  void reset(int fd = -1) {
    if (m_fd >= 0)
      close(m_fd);
    m_fd = fd;
  }

private:
  int m_fd;
};

uint64_t monotonic_ms() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec * 1000ULL + ts.tv_nsec / 1000000;
}

// When the agent gives up on the request it is reading (monotonic
// milliseconds), or 0:  so that a client trickling bytes, each within
// the socket's timeout, can't hold the agent.
uint64_t request_deadline = 0;

// Read exactly n bytes, or fail (end of file, error, timeout).
bool read_full(int fd, string &out, size_t n) {
  out.resize(n);
  size_t got = 0;
  while (got < n) {
    if (request_deadline) {
      const uint64_t now = monotonic_ms();
      struct pollfd pfd = {fd, POLLIN, 0};
      if (now >= request_deadline ||
          poll(&pfd, 1, static_cast<int>(request_deadline - now)) <= 0)
        return false;
    }
    ssize_t r = read(fd, out.data() + got, n - got);
    if (r < 0 && EINTR == errno)
      continue;
    if (r <= 0)
      return false;
    got += r;
  }
  return true;
}

bool write_full(int fd, const string &data) {
  size_t done = 0;
  while (done < data.size()) {
    // The reply too, so that a client reading it slowly can't hold the
    // agent.
    if (request_deadline) {
      const uint64_t now = monotonic_ms();
      struct pollfd pfd = {fd, POLLOUT, 0};
      if (now >= request_deadline ||
          poll(&pfd, 1, static_cast<int>(request_deadline - now)) <= 0)
        return false;
    }
    ssize_t w = send(fd, data.data() + done, data.size() - done, MSG_NOSIGNAL);
    if (w < 0 && EINTR == errno)
      continue;
    if (w <= 0)
      return false;
    done += w;
  }
  return true;
}

// The same, for a pipe, which send() doesn't take.
bool write_pipe(int fd, const string &data) {
  size_t done = 0;
  while (done < data.size()) {
    ssize_t w = write(fd, data.data() + done, data.size() - done);
    if (w < 0 && EINTR == errno)
      continue;
    if (w <= 0)
      return false;
    done += w;
  }
  return true;
}

void set_timeouts(int fd) {
  struct timeval tv = {io_timeout_seconds, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

// Whether the process at the other end runs as this user.
bool peer_is_us(int fd, pid_t *pid = nullptr) {
  struct ucred cred;
  socklen_t len = sizeof(cred);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) ||
      len != sizeof(cred))
    return false;
  if (pid)
    *pid = cred.pid;
  return cred.uid == getuid();
}

// Whether path is a directory, not a symbolic link, owned by this
// user and closed to everyone else.
bool private_dir(const string &path) {
  struct stat st;
  return 0 == lstat(path.c_str(), &st) && S_ISDIR(st.st_mode) &&
         st.st_uid == getuid() && 0 == (st.st_mode & 077);
}

string socket_name() { return mode(Testing) ? "agent-test" : "agent"; }

string socket_path(const string &dir) { return dir + "/" + socket_name(); }

// This executable's identity, so that a command uses only an agent
// from the same build.
pair<uint64_t, uint64_t> exe_id() {
  struct stat st;
  if (stat("/proc/self/exe", &st))
    return {0, 0};
  return {st.st_dev, st.st_ino};
}

// Connect to the agent, or return -1.
int connect_agent(const string &dir) {
  const string path = socket_path(dir);
  struct stat st;
  if (lstat(path.c_str(), &st) || !S_ISSOCK(st.st_mode) ||
      st.st_uid != getuid())
    return -1;
  struct sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  if (path.size() >= sizeof(addr.sun_path))
    return -1;
  memcpy(addr.sun_path, path.c_str(), path.size() + 1);
  Fd fd(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (fd.get() < 0)
    return -1;
  // On a Unix socket, the send timeout bounds connect() as well.
  set_timeouts(fd.get());
  if (connect(fd.get(), reinterpret_cast<struct sockaddr *>(&addr),
              sizeof(addr)) ||
      !peer_is_us(fd.get()))
    return -1;
  return fd.release();
}

/* ---------------------------------------------------------------- */
/* The client's key */

class AgentKey : public Key {
public:
  AgentKey(const string &dir, const string &digest, const string &session)
      : m_dir(dir), m_digest(digest), m_session(session) {}

  string encrypt(const string &plain_text,
                 const string &context) const override {
    return call(op_encrypt, context, plain_text);
  }
  string decrypt(const string &cipher_text,
                 const string &context) const override {
    return call(op_decrypt, context, cipher_text);
  }
  string keyed_hash(const string &message) const override {
    return call(op_hash, "", message);
  }

private:
  [[noreturn]] void gone() const {
    failed = true;
    throw(AgentGone("The agent went away."));
  }

  string call(char op, const string &context, const string &text) const {
    if (failed || text.size() > max_text || context.size() > max_context)
      gone();
    Fd fd(connect_agent(m_dir));
    if (fd.get() < 0)
      gone();
    string request(1, op);
    request += m_digest + m_session;
    put_u32(request, context.size());
    request += context;
    put_u32(request, text.size());
    request += text;
    const bool sent = write_full(fd.get(), request);
    wipe(request);
    string status, len, reply;
    if (!sent || !read_full(fd.get(), status, 1) || reply_ok != status[0] ||
        !read_full(fd.get(), len, 4))
      gone();
    const uint64_t n = get_le(len, 0, 4);
    // Encryption adds a nonce and a tag; nothing else grows.
    if (n > max_text + 1024 || !read_full(fd.get(), reply, n))
      gone();
    return reply;
  }

  const string m_dir, m_digest, m_session;
};

/* ---------------------------------------------------------------- */
/* The agent */

uint64_t boottime_seconds() {
  struct timespec ts;
  clock_gettime(CLOCK_BOOTTIME, &ts);
  return ts.tv_sec;
}

struct AgentState {
  unique_ptr<LocalKey> key;
  string root_name, digest, session;
  pair<uint64_t, uint64_t> exe;
  uint64_t idle, idle_deadline, life_deadline;
  pair<dev_t, ino_t> socket_id;
  string path;
  bool forget = false;
};

bool expired(const AgentState &state) {
  const uint64_t now = boottime_seconds();
  return now >= state.idle_deadline || now >= state.life_deadline;
}

bool socket_still_ours(const AgentState &state) {
  struct stat st;
  return 0 == lstat(state.path.c_str(), &st) && S_ISSOCK(st.st_mode) &&
         st.st_dev == state.socket_id.first &&
         st.st_ino == state.socket_id.second;
}

// Read a length-prefixed string of at most max bytes.
bool read_counted(int fd, string &out, uint32_t max) {
  string len;
  if (!read_full(fd, len, 4))
    return false;
  const uint64_t n = get_le(len, 0, 4);
  return n <= max && read_full(fd, out, n);
}

// Forget:  remove the socket, if it is still ours, before the agent
// says it has forgotten, while whoever asked may hold the lock, so
// that it can't remove a new agent's socket afterwards.
void forget(AgentState &state) {
  state.forget = true;
  if (socket_still_ours(state))
    unlink(state.path.c_str());
}

// Answer one connection.
void answer(int fd, AgentState &state) {
  if (!peer_is_us(fd))
    return;
  set_timeouts(fd);
  string op;
  if (!read_full(fd, op, 1))
    return;
  if (op_forget == op[0]) {
    forget(state);
    write_full(fd, string(1, reply_ok));
    return;
  }
  string digest;
  if (!read_full(fd, digest, digest_size))
    return;
  // Check again after the wait for the request:  suspend stops the
  // timeouts but not CLOCK_BOOTTIME.
  if (expired(state) || !socket_still_ours(state)) {
    forget(state);
    return;
  }
  const bool ours = sodium_memcmp(digest.data(), state.digest.data(),
                                  digest_size) == 0;
  if (op_hello == op[0]) {
    if (!ours) {
      write_full(fd, string(1, reply_refused));
      return;
    }
    string reply(1, reply_ok);
    reply += state.session + state.root_name;
    put_u64(reply, state.exe.first);
    put_u64(reply, state.exe.second);
    if (write_full(fd, reply))
      state.idle_deadline = boottime_seconds() + state.idle;
    return;
  }
  string session, context, text, result;
  Wiped wipe_text(text), wipe_result(result);
  if (!read_full(fd, session, session_size) ||
      !read_counted(fd, context, max_context) ||
      !read_counted(fd, text, max_text))
    return;
  // And again, since reading the request took time.
  if (expired(state) || !socket_still_ours(state)) {
    forget(state);
    return;
  }
  bool ok = ours &&
            sodium_memcmp(session.data(), state.session.data(),
                          session_size) == 0;
  try {
    if (!ok) {
    } else if (op_hash == op[0]) {
      // Only what srd hashes:  the checksum key of an old root.
      ok = context.empty() && "checksum" == text;
      if (ok)
        result = state.key->keyed_hash(text);
    } else if (op_encrypt == op[0] || op_decrypt == op[0]) {
      ok = agent_context_ok(context, state.root_name);
      if (ok)
        result = op_encrypt == op[0] ? state.key->encrypt(text, context)
                                     : state.key->decrypt(text, context);
    } else {
      ok = false;
    }
  } catch (const exception &) {
    ok = false;
  }
  if (!ok) {
    write_full(fd, string(1, reply_refused));
    return;
  }
  string reply(1, reply_ok);
  Wiped wipe_reply(reply);
  put_u32(reply, result.size());
  reply += result;
  if (write_full(fd, reply))
    state.idle_deadline = boottime_seconds() + state.idle;
}

// The parent's lock on the agent's directory, while it replaces the
// agent.
class AgentLock {
public:
  explicit AgentLock(const string &dir) {
    const string path = dir + "/" + socket_name() + ".lock";
    m_fd.reset(open(path.c_str(),
                    O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (m_fd.get() < 0)
      throw(runtime_error("Can't open the agent's lock file " + path + ":  " +
                          strerror(errno)));
    while (flock(m_fd.get(), LOCK_EX))
      if (EINTR != errno)
        throw(runtime_error("Can't lock the agent's lock file:  " +
                            string(strerror(errno))));
  }

private:
  Fd m_fd;
};

// Tell the agent in dir to forget.
ForgetResult forget_in(const string &dir) {
  Fd fd(connect_agent(dir));
  if (fd.get() < 0)
    return ForgetResult::NoAgent;
  string reply;
  return write_full(fd.get(), string(1, op_forget)) &&
                 read_full(fd.get(), reply, 1) && reply_ok == reply[0]
             ? ForgetResult::Forgotten
             : ForgetResult::NoAnswer;
}

// Remove a stale socket of ours, so that a new one can be bound.
void remove_stale_socket(const string &dir) {
  const string path = socket_path(dir);
  struct stat st;
  if (lstat(path.c_str(), &st))
    return;
  if (!S_ISSOCK(st.st_mode) || st.st_uid != getuid())
    throw(runtime_error(path + " isn't the agent's socket; not touching it."));
  if (unlink(path.c_str()) && ENOENT != errno)
    throw(runtime_error("Can't remove " + path + ":  " + strerror(errno)));
}

uint64_t test_seconds(const char *var, uint64_t limit) {
  const char *value = getenv(var);
  if (!mode(Testing) || !value || !*value)
    return limit;
  char *end = nullptr;
  errno = 0;
  const unsigned long long n = strtoull(value, &end, 10);
  if (errno || *end)
    return limit;
  return clamp_agent_seconds(n, limit);
}
}

bool srd::agent_failed() { return failed; }

void srd::clear_agent_failure() { failed = false; }

bool srd::agent_context_ok(const string &context, const string &root_name) {
  if (context.starts_with("root:"))
    return context.substr(5) == root_name;
  if (context.starts_with("leaf:")) {
    const string name = context.substr(5);
    return name.size() <= 64 && is_safe_file_name(name);
  }
  return false;
}

uint64_t srd::clamp_agent_seconds(uint64_t requested, uint64_t limit) {
  return max<uint64_t>(1, min(requested, limit));
}

string srd::agent_dir(bool create) {
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (!runtime || '/' != *runtime || !private_dir(runtime))
    return "";
  const string dir = string(runtime) + "/srd";
  if (create && mkdir(dir.c_str(), 0700) && EEXIST != errno)
    return "";
  return private_dir(dir) ? dir : "";
}

optional<AgentSession> srd::agent_session(const string &dir_name) {
  const string dir = agent_dir(false);
  if (dir.empty())
    return nullopt;
  Header header(dir_name);
  if (!header.exists())
    return nullopt;
  string digest(digest_size, '\0');
  const string header_bytes = header.file_contents();
  crypto_generichash(reinterpret_cast<unsigned char *>(digest.data()),
                     digest_size,
                     reinterpret_cast<const unsigned char *>(header_bytes.data()),
                     header_bytes.size(), nullptr, 0);
  Fd fd(connect_agent(dir));
  if (fd.get() < 0)
    return nullopt;
  string status, session, root_name, exe;
  if (!write_full(fd.get(), string(1, op_hello) + digest) ||
      !read_full(fd.get(), status, 1) || reply_ok != status[0] ||
      !read_full(fd.get(), session, session_size) ||
      !read_full(fd.get(), root_name, root_name_size) ||
      !read_full(fd.get(), exe, 16))
    return nullopt;
  const auto [dev, ino] = exe_id();
  if (get_le(exe, 0, 8) != dev || get_le(exe, 8, 8) != ino || 0 == ino ||
      !is_safe_file_name(root_name) ||
      !file_exists(header.dirname() + "/" + root_name))
    return nullopt;
  return AgentSession{make_shared<const AgentKey>(dir, digest, session),
                      root_name};
}

ForgetResult srd::forget_agent() {
  const string dir = agent_dir(false);
  return dir.empty() ? ForgetResult::NoAgent : forget_in(dir);
}

void srd::start_agent(const string &dir_name, const string &passphrase) {
  const string dir = agent_dir(true);
  if (dir.empty())
    throw(runtime_error("The agent needs $XDG_RUNTIME_DIR:  an absolute "
                        "path to a directory of yours that no one else may "
                        "use."));
  Header header(dir_name);
  if (!header.exists())
    throw(runtime_error("Root doesn't exist.  (Incorrect password?)"));
  string header_bytes = header.file_contents();
  string digest(digest_size, '\0');
  crypto_generichash(reinterpret_cast<unsigned char *>(digest.data()),
                     digest_size,
                     reinterpret_cast<const unsigned char *>(header_bytes.data()),
                     header_bytes.size(), nullptr, 0);
  RootKeys keys;
  derive_root_keys(passphrase, header.params(), keys);
  // Prove the password right before keeping its key.
  Root(make_shared<const LocalKey>(keys.encryption_key), keys.root_name,
       dir_name);

  string handoff = handoff_magic;
  Wiped wipe_handoff(handoff);
  handoff.push_back(mode(Testing) ? 1 : 0);
  put_u64(handoff, test_seconds("SRD_TEST_AGENT_IDLE", agent_idle_seconds));
  put_u64(handoff, test_seconds("SRD_TEST_AGENT_LIFE", agent_life_seconds));
  put_u32(handoff, dir.size());
  // Piece by piece, so that no temporary holds the key.
  handoff += dir;
  handoff += digest;
  handoff += keys.root_name;
  handoff += keys.encryption_key;

  AgentLock lock(dir);
  forget_in(dir);
  remove_stale_socket(dir);

  int to_agent[2], from_agent[2];
  if (pipe2(to_agent, O_CLOEXEC))
    throw(runtime_error("Can't start the agent:  " + string(strerror(errno))));
  Fd to_r(to_agent[0]), to_w(to_agent[1]);
  if (pipe2(from_agent, O_CLOEXEC))
    throw(runtime_error("Can't start the agent:  " + string(strerror(errno))));
  Fd from_r(from_agent[0]), from_w(from_agent[1]);
  char arg0[] = "srd";
  string serve = agent_serve_argument;
  char *argv[] = {arg0, serve.data(), nullptr};
  char *envp[] = {nullptr};
  const pid_t pid = fork();
  if (pid < 0) {
    wipe(handoff);
    throw(runtime_error("Can't start the agent:  " + string(strerror(errno))));
  }
  if (0 == pid) {
    // dup2() leaves its copy open across exec, but does nothing if the
    // descriptor is already in place (stdin was closed), so clear
    // close-on-exec by hand then.
    for (const auto &[from, to] :
         {pair{to_r.get(), 0}, pair{from_w.get(), 1}})
      if (from == to ? fcntl(to, F_SETFD, 0) < 0 : dup2(from, to) < 0)
        _exit(127);
    execve("/proc/self/exe", argv, envp);
    _exit(127);
  }
  to_r.reset();
  from_w.reset();
  // If the agent died before reading, fail with a message rather than
  // a SIGPIPE.
  struct sigaction ignore = {}, old_pipe;
  ignore.sa_handler = SIG_IGN;
  sigaction(SIGPIPE, &ignore, &old_pipe);
  const bool sent = write_pipe(to_w.get(), handoff);
  sigaction(SIGPIPE, &old_pipe, nullptr);
  wipe(handoff);
  to_w.reset();
  string ready;
  struct pollfd pfd = {from_r.get(), POLLIN, 0};
  const bool started = sent && poll(&pfd, 1, 10000) > 0 &&
                       read_full(from_r.get(), ready, 1) && 'r' == ready[0];
  if (!started) {
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    throw(runtime_error("The agent failed to start."));
  }
}

int srd::serve_agent() {
  close_range(3, UINT_MAX, 0);
  signal(SIGPIPE, SIG_IGN);
  signal(SIGHUP, SIG_IGN);
  signal(SIGINT, SIG_IGN);
  if (sodium_init() < 0)
    return 1;
  AgentState state;
  {
    string handoff, head;
    if (!read_full(0, head, handoff_magic.size() + 1 + 8 + 8 + 4) ||
        !head.starts_with(handoff_magic))
      return 1;
    size_t pos = handoff_magic.size();
    mode(Testing, head[pos] != 0);
    pos++;
    state.idle = clamp_agent_seconds(get_le(head, pos, 8), agent_idle_seconds);
    pos += 8;
    const uint64_t life =
        clamp_agent_seconds(get_le(head, pos, 8), agent_life_seconds);
    pos += 8;
    const uint64_t dir_size = get_le(head, pos, 4);
    string dir;
    if (dir_size > PATH_MAX || !read_full(0, dir, dir_size) ||
        !read_full(0, state.digest, digest_size) ||
        !read_full(0, state.root_name, root_name_size) ||
        !read_full(0, handoff, key_size))
      return 1;
    state.key = make_unique<LocalKey>(handoff);
    wipe(handoff);
    state.path = socket_path(dir);
    const uint64_t now = boottime_seconds();
    state.idle_deadline = now + state.idle;
    state.life_deadline = now + life;
  }
  state.session.resize(session_size);
  randombytes_buf(state.session.data(), session_size);
  state.exe = exe_id();

  struct sockaddr_un addr = {};
  addr.sun_family = AF_UNIX;
  if (state.path.size() >= sizeof(addr.sun_path))
    return 1;
  memcpy(addr.sun_path, state.path.c_str(), state.path.size() + 1);
  umask(077);
  Fd listener(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  struct stat st;
  if (listener.get() < 0 ||
      bind(listener.get(), reinterpret_cast<struct sockaddr *>(&addr),
           sizeof(addr)) ||
      lstat(state.path.c_str(), &st) || listen(listener.get(), 16))
    return 1;
  // stat() of the path, not fstat() of the socket, which names another
  // inode.
  state.socket_id = {st.st_dev, st.st_ino};

  setsid();
  if (chdir("/"))
    return 1;
  const int null = open("/dev/null", O_RDWR);
  if (null < 0 || write(1, "r", 1) != 1)
    return 1;
  dup2(null, 0);
  dup2(null, 1);
  dup2(null, 2);
  close(null);

  while (!state.forget && !expired(state) && socket_still_ours(state)) {
    const uint64_t now = boottime_seconds();
    const uint64_t left =
        min(state.idle_deadline, state.life_deadline) - now;
    const int wait_ms = static_cast<int>(
        min<uint64_t>(check_interval_ms, left * 1000));
    struct pollfd pfd = {listener.get(), POLLIN, 0};
    if (poll(&pfd, 1, wait_ms) <= 0)
      continue;
    Fd conn(accept4(listener.get(), nullptr, nullptr, SOCK_CLOEXEC));
    if (conn.get() >= 0) {
      request_deadline = monotonic_ms() + request_seconds * 1000;
      answer(conn.get(), state);
      request_deadline = 0;
    }
  }
  if (socket_still_ours(state))
    unlink(state.path.c_str());
  return 0;
}
