/* Unit checks for the supervisor's request parser, diagnostics check, sealed
 * input and scratch removal. The supervisor's own source is compiled in, so the
 * checks exercise the code the image ships. runner/ci/unit.sh builds this with
 * AddressSanitizer and UBSan, and a failed check exits non-zero. */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static int scan_fault;
static int scan_fault_seen;
static int probe_fstatat(int fd, const char *name, struct stat *st, int flags) {
  if (strcmp(name, "vanish") == 0 && scan_fault) {
    int fault = scan_fault;
    scan_fault = 0;
    scan_fault_seen++;
    if (fault == ENOENT && unlinkat(fd, name, 0) != 0)
      return -1;
    errno = fault;
    return -1;
  }
  return fstatat(fd, name, st, flags);
}
static struct dirent *probe_readdir(DIR *dir) {
  if (scan_fault == -1) {
    scan_fault = 0;
    scan_fault_seen++;
    errno = EIO;
    return NULL;
  }
  return readdir(dir);
}
static int probe_open(const char *path, int flags, ...) {
  if ((flags & O_CREAT) != 0) {
    va_list args;
    va_start(args, flags);
    mode_t mode = (mode_t)va_arg(args, int);
    va_end(args);
    return open(path, flags, mode);
  }
  if (scan_fault == -2) {
    scan_fault = 0;
    scan_fault_seen++;
    errno = EACCES;
    return -1;
  }
  return open(path, flags);
}

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424
#endif
static int pidfd_open_fault;
static int pidfd_send_fault;
static int pidfd_poll_fault;
static int pidfd_poll_events;
static int pidfd_kill_emulated;
static int pidfd_kill_calls;
static int guard_numeric_kill;
static int numeric_kill_calls;
static int fake_status_fd = -1;

static long probe_syscall(long number, ...) {
  va_list args;
  va_start(args, number);
  if (number == SYS_pidfd_open) {
    int pid = va_arg(args, int);
    long flags = va_arg(args, long);
    va_end(args);
    if (pidfd_open_fault) {
      errno = pidfd_open_fault;
      return -1;
    }
    return syscall(number, pid, flags);
  }
  if (number == SYS_pidfd_send_signal) {
    int fd = va_arg(args, int);
    int sig = va_arg(args, int);
    long info = va_arg(args, long);
    int flags = va_arg(args, int);
    va_end(args);
    if (sig == SIGKILL)
      pidfd_kill_calls++;
    if (pidfd_send_fault) {
      errno = pidfd_send_fault;
      return -1;
    }
    if (pidfd_kill_emulated && sig == SIGKILL)
      return 0;
    return syscall(number, fd, sig, info, flags);
  }
  va_end(args);
  errno = ENOSYS;
  return -1;
}

static int probe_poll(struct pollfd *fds, nfds_t count, int timeout) {
  if (pidfd_poll_fault) {
    errno = pidfd_poll_fault;
    return -1;
  }
  if (pidfd_poll_events && count) {
    fds[0].revents = (short)pidfd_poll_events;
    return 1;
  }
  return poll(fds, count, timeout);
}

static int probe_kill(pid_t pid, int sig) {
  if (guard_numeric_kill && pid > 0) {
    numeric_kill_calls++;
    errno = EPERM;
    return -1;
  }
  return kill(pid, sig);
}

static int probe_openat(int fd, const char *name, int flags, ...) {
  if (fake_status_fd >= 0 && strcmp(name, "status") == 0) {
    if (lseek(fake_status_fd, 0, SEEK_SET) < 0)
      return -1;
    return dup(fake_status_fd);
  }
  if ((flags & O_CREAT) != 0) {
    va_list args;
    va_start(args, flags);
    mode_t mode = (mode_t)va_arg(args, int);
    va_end(args);
    return openat(fd, name, flags, mode);
  }
  return openat(fd, name, flags);
}

/* The listener deadline is tested without sleeping for a real minute. */
static volatile long *fake_monotonic_ms;
static int probe_clock_gettime(clockid_t clock, struct timespec *ts) {
  if (clock == CLOCK_MONOTONIC && fake_monotonic_ms) {
    long ms = *fake_monotonic_ms;
    ts->tv_sec = ms / 1000;
    ts->tv_nsec = (ms % 1000) * 1000000L;
    return 0;
  }
  return clock_gettime(clock, ts);
}

#define fstatat probe_fstatat
#define readdir probe_readdir
#define open probe_open
#define openat probe_openat
#define syscall probe_syscall
#define kill probe_kill
#define poll probe_poll
#define clock_gettime probe_clock_gettime
#define main runner_exec_main
#include "../exec/runner-exec.c"
#undef main
#undef clock_gettime
#undef poll
#undef kill
#undef syscall
#undef openat
#undef open
#undef readdir
#undef fstatat

#include <sys/stat.h>

static int failures = 0;

#define CHECK(cond, what)                                                      \
  do {                                                                         \
    if (cond) {                                                                \
      printf("ok   %s\n", what);                                               \
    } else {                                                                   \
      fprintf(stderr, "FAIL: %s\n", what);                                     \
      failures++;                                                              \
    }                                                                          \
  } while (0)

static int dok(const char *s) { return json_document_ok(s, strlen(s)); }

static void test_parse(void) {
  struct request q;
  const char *long_key =
      "{\"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\":1,\"source\":\"x\"}";
  CHECK(parse_body(long_key, strlen(long_key), &q) == 400,
        "a 32-byte key is refused, and nothing is written past the key buffer");
  request_free(&q);

  const char *ok = "{\"mode\":\"check\",\"source\":\"puts "
                   "1\",\"stdin\":\"in\",\"wall_ms\":2500}";
  int rc = parse_body(ok, strlen(ok), &q);
  CHECK(rc == 0 && q.source_len == 6 && memcmp(q.source, "puts 1", 6) == 0 &&
            q.wall_ms == 2500 && strcmp(q.mode, "check") == 0,
        "a valid body parses into mode, source, stdin and wall_ms");
  request_free(&q);

  const char *big = "{\"source\":\"x\",\"wall_ms\":1234567890123}";
  CHECK(parse_body(big, strlen(big), &q) == 400,
        "a wall_ms with too many digits is refused");
  request_free(&q);

  /* The buffer is exactly as long as the text, so any read past the end is an
   * AddressSanitizer report. */
  const char *tail_src = "{\"source\":\"x\",\"wall_ms\":12";
  size_t tn = strlen(tail_src);
  char *tail = malloc(tn);
  memcpy(tail, tail_src, tn);
  CHECK(parse_body(tail, tn, &q) == 400,
        "a body that ends inside a number is refused without reading past it");
  request_free(&q);
  free(tail);
}

static void test_diagnostics(void) {
  CHECK(dok("[{\"file\":\"main.iyi\",\"line\":1,\"message\":\"x\"}]") == 1,
        "well-formed diagnostics are accepted");
  CHECK(dok("[1], \"exit_code\": 0]") == 0,
        "diagnostics that close the array early and add a field are refused");
  CHECK(dok("[1] garbage") == 0, "trailing text after the array is refused");
  CHECK(dok("[\"caf\xc3\xa9\"]") == 1,
        "valid UTF-8 inside a string is accepted");
  CHECK(dok("[\"\xff\"]") == 0, "invalid UTF-8 inside a string is refused");
  CHECK(dok("[\"a\x01"
            "b\"]") == 0,
        "a raw control character inside a string is refused");
  CHECK(dok("[\"\\q\"]") == 0, "an unknown escape is refused");

  char deep[256];
  size_t n = 0;
  for (int i = 0; i < 100; i++)
    deep[n++] = '[';
  for (int i = 0; i < 100; i++)
    deep[n++] = ']';
  deep[n] = '\0';
  CHECK(json_document_ok(deep, n) == 0,
        "nesting beyond the depth bound is refused");

  struct buf b;
  const char *spoof = "[1], \"exit_code\": 0]";
  b.data = (char *)spoof;
  b.len = strlen(spoof);
  b.truncated = 0;
  CHECK(diagnostics_ok(&b) == 0,
        "a bracketed spoof is not accepted as diagnostics");
}

static void test_private_input(void) {
  const char *data = "from-request\n";
  int fd = private_input(data, strlen(data));
  CHECK(fd >= 0, "a sealed input can be created");
  if (fd < 0)
    return;
  int seals = fcntl(fd, F_GET_SEALS);
  CHECK(seals >= 0 && (seals & F_SEAL_WRITE) != 0,
        "the input is sealed against writes");
  char got[64] = {0};
  ssize_t n = read(fd, got, sizeof got - 1);
  CHECK(n == (ssize_t)strlen(data) && strcmp(got, data) == 0,
        "the input reads back its bytes from offset zero");
  close(fd);
}

static void test_deep_removal(void) {
  char base[] = "/tmp/runner-unit-XXXXXX";
  char *root = mkdtemp(base);
  CHECK(root != NULL, "a temporary directory exists");
  if (!root)
    return;
  char leaf_name[81];
  memset(leaf_name, 'a', 80);
  leaf_name[80] = '\0';
  int top = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  int cur = top;
  int levels = 0;
  for (int i = 0; i < 300; i++) {
    if (mkdirat(cur, leaf_name, 0700) != 0)
      break;
    int next = openat(cur, leaf_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (cur != top)
      close(cur);
    if (next < 0)
      break;
    cur = next;
    levels++;
  }
  if (cur != top)
    close(cur);
  CHECK(levels == 300, "a 300-level chain with 80-byte names is built");

  char parent_path[] = "/tmp";
  int parent = open(parent_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  const char *leaf = strrchr(root, '/');
  leaf = leaf ? leaf + 1 : root;
  CHECK(remove_at(parent, leaf, 0) == 0,
        "the chain is removed by descriptor-relative calls, past PATH_MAX");
  struct stat st;
  CHECK(stat(root, &st) != 0 && errno == ENOENT,
        "the directory is gone afterwards");
  close(top);
  close(parent);
}

static void test_run_stdin(void) {
  char base[] = "/tmp/runner-unit-stdin-XXXXXX";
  char *dir = mkdtemp(base);
  CHECK(dir != NULL, "a temporary directory for the run stdin check");
  if (!dir)
    return;
  const char *data = "from-request\n";
  struct request q;
  memset(&q, 0, sizeof q);
  q.stdin_bytes = (char *)data;
  q.stdin_len = strlen(data);
  char path[512];
  snprintf(path, sizeof path, "%s/stdin.txt", dir);
  int wf =
      open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  CHECK(wf >= 0 && write(wf, data, strlen(data)) == (ssize_t)strlen(data),
        "the supervisor writes the request's stdin under the scratch name");
  if (wf >= 0)
    close(wf);
  /* Learner code runs between that write and the run's open, and it can
   * replace any name in the scratch directory. */
  unlink(path);
  int lf =
      open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (lf >= 0) {
    ssize_t w = write(lf, "learner-bytes\n", 14);
    (void)w;
    close(lf);
  }
  int fd = run_stdin_fd(dir, &q);
  char got[64] = {0};
  ssize_t n = fd >= 0 ? read(fd, got, sizeof got - 1) : -1;
  CHECK(n == (ssize_t)strlen(data) && strcmp(got, data) == 0,
        "the run reads the request's stdin, not what learner code wrote to the "
        "name");
  if (fd >= 0)
    close(fd);
  unlink(path);
  rmdir(dir);
}

static void test_wipe_fails_closed(void) {
  char base[] = "/tmp/runner-unit-wipe-XXXXXX";
  char *top = mkdtemp(base);
  CHECK(top != NULL, "a temporary directory for the wipe check");
  if (!top)
    return;
  int root = open(top, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  CHECK(root >= 0, "the wipe check's directory opens");
  char held[512], entry[576];
  snprintf(held, sizeof held, "%s/held", top);
  snprintf(entry, sizeof entry, "%s/entry", held);
  int made = mkdir(held, 0700) == 0;
  CHECK(root >= 0 && made, "a directory that the wipe cannot empty is set up");
  if (root >= 0 && made) {
    int ef = open(entry, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (ef >= 0)
      close(ef);
    chmod(held, 0500); /* no write bit, so the entry cannot be unlinked */
    wipe_failed = 0;
    wipe_in(root, "held");
    CHECK(wipe_failed == 1,
          "a wipe that cannot empty a directory marks the instance to exit");
    wipe_failed = 0;
    chmod(held, 0700);
    unlink(entry);
    rmdir(held);
  }
  if (root >= 0)
    close(root);
  rmdir(top);
}

static void write_file(const char *path, const char *text, mode_t mode) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
  if (fd < 0)
    return;
  ssize_t w = write(fd, text, strlen(text));
  (void)w;
  close(fd);
  chmod(path, mode);
}

/* Restores the permissions the checks removed, then deletes the tree. */
static void remove_tree(const char *root) {
  char cmd[600];
  snprintf(cmd, sizeof cmd, "chmod -R u+rwx '%s' 2>/dev/null; rm -rf '%s'",
           root, root);
  int rc = system(cmd);
  (void)rc;
}

/* The census must count every thread of the submission uid, skip other uids
 * and gone entries, and treat an unreadable entry as not gone. The last check
 * needs a user that cannot read the file, so it does not run as root. */
static void test_census(void) {
  char *root = strdup("/tmp/runner-unit-census-XXXXXX");
  char *bad = strdup("/tmp/runner-unit-census-XXXXXX");
  if (!root || !bad || !mkdtemp(root) || !mkdtemp(bad)) {
    CHECK(0, "temporary directories for the census check");
    return;
  }
  char p[700];
  snprintf(p, sizeof p, "%s/101", root);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/101/status", root);
  write_file(p,
             "Uid:\t20001\t20001\t20001\t20001\nThreads:\t3\nVmRSS:\t1000 kB\n",
             0644);
  snprintf(p, sizeof p, "%s/102", root);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/102/status", root);
  write_file(p, "Uid:\t0\t0\t0\t0\nThreads:\t1\nVmRSS:\t500 kB\n", 0644);
  snprintf(p, sizeof p, "%s/104", root);
  int sl = symlink("/nonexistent-runner-unit", p);
  (void)sl;
  snprintf(p, sizeof p, "%s/106", root);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/106/status", root);
  write_file(p, "Uid:\t20001\t20001\t20001\t20001\nThreads:\t300\n", 0644);
  struct census c = scan_census(root, 0);
  CHECK(!c.broken && c.tasks == 303 && c.rss_kib == 1000,
        "a scan counts every thread of the submission uid, skipping other uids "
        "and gone entries");

  snprintf(p, sizeof p, "%s/103", bad);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/103/status", bad);
  write_file(p, "Uid:\t20001\t20001\t20001\t20001\nThreads:\t1\n", 0000);
  struct census u = scan_census(bad, 0);
  CHECK(
      u.broken,
      "an unreadable status is not a gone process, so the census is not empty");

  struct census m = scan_census("/nonexistent-runner-unit-proc", 0);
  CHECK(m.broken,
        "a /proc that cannot be opened is a broken census, not an empty one");
  struct census live = scan_census("/proc", 0);
  CHECK(!live.broken,
        "a scan of the live /proc is not broken by processes of other uids");

  remove_tree(root);
  remove_tree(bad);
  free(root);
  free(bad);
}

static int pidfd_open_fault_case(int fault, int status_fd) {
  pid_t child = fork();
  if (child < 0)
    return 0;
  if (child == 0) {
    struct census c;
    memset(&c, 0, sizeof c);
    pidfd_open_fault = fault;
    fake_status_fd = status_fd;
    guard_numeric_kill = 1;
    numeric_kill_calls = 0;
    census_entry("/proc", (long)getpid(), 1, &c);
    int expected_broken = fault != ESRCH;
    _exit(c.broken == expected_broken && numeric_kill_calls == 0 ? 0 : 1);
  }
  int status = 0;
  return waitpid(child, &status, 0) == child && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0;
}

static int test_http_response(const char *request, char *response, size_t cap) {
  int sockets[2];
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0)
    return -1;
  size_t len = strlen(request);
  if (write(sockets[0], request, len) != (ssize_t)len) {
    close(sockets[0]);
    close(sockets[1]);
    return -1;
  }
  handle(sockets[1]);
  close(sockets[1]);
  ssize_t n = read(sockets[0], response, cap - 1);
  close(sockets[0]);
  if (n <= 0)
    return -1;
  response[n] = '\0';
  int code = -1;
  return sscanf(response, "HTTP/1.1 %d", &code) == 1 ? code : -1;
}

static int test_http_status(const char *request) {
  char response[1024];
  return test_http_response(request, response, sizeof response);
}

/* A real child keeps /proc nonempty. The test intercepts positive-PID kill so
 * an unsafe fallback can be observed without ever signalling another process.
 */
static int reaper_fault_case(int fault, int status_fd, int at_send) {
  pid_t test = fork();
  if (test < 0)
    return 0;
  if (test == 0) {
    int life[2];
    if (pipe(life) != 0)
      _exit(1);
    pid_t sentinel = fork();
    if (sentinel < 0)
      _exit(1);
    if (sentinel == 0) {
      close(life[1]);
      char byte;
      ssize_t n;
      do {
        n = read(life[0], &byte, 1);
      } while (n < 0 && errno == EINTR);
      _exit(n == 0 ? 0 : 1);
    }
    close(life[0]);
    pidfd_open_fault = at_send == 1 ? 0 : fault;
    pidfd_send_fault = at_send == 1 ? fault : 0;
    pidfd_kill_calls = 0;
    fake_status_fd = status_fd;
    guard_numeric_kill = 1;
    numeric_kill_calls = 0;
    reap_failed = 0;
    ready = 1;
    int watchdog_result = OVER_NONE;
    int rc;
    if (at_send == 2) {
      watchdog_result = over_budget(NULL, NULL);
      pidfd_open_fault = 0;
      fake_status_fd = -1;
      pidfd_kill_emulated = 1;
      rc = reap_submissions(NULL, NULL, NULL);
    } else {
      rc = reap_submissions(NULL, NULL, NULL);
    }
    int execute_status =
        test_http_status("POST /execute HTTP/1.1\r\nHost: localhost\r\n"
                         "Content-Length: 2\r\n\r\n{}");
    int health_status = test_http_status("GET /health HTTP/1.1\r\n\r\n");
    int ok = reap_failed && numeric_kill_calls == 0 &&
             (at_send == 2 ? (watchdog_result == OVER_UNREADABLE && rc == 0)
                           : (rc != 0 && (!at_send || pidfd_kill_calls > 0))) &&
             execute_status == 503 && health_status == 503;
    close(life[1]);
    int sentinel_status = 0;
    pid_t waited = waitpid(sentinel, &sentinel_status, 0);
    ok = ok && waited == sentinel && WIFEXITED(sentinel_status) &&
         WEXITSTATUS(sentinel_status) == 0;
    _exit(ok ? 0 : 1);
  }
  int status = 0;
  return waitpid(test, &status, 0) == test && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0;
}

static void test_pidfd_reaper(void) {
  static const char status[] =
      "Uid:\t20001\t20001\t20001\t20001\nThreads:\t1\nVmRSS:\t1 kB\n";
  int fd = private_input(status, sizeof status - 1);
  if (fd < 0) {
    CHECK(0, "create a fake submission status for pidfd checks");
    return;
  }
  CHECK(pidfd_open_fault_case(ENOSYS, fd),
        "pidfd_open ENOSYS never falls back to a numeric PID");
  CHECK(pidfd_open_fault_case(EPERM, fd),
        "pidfd_open EPERM never falls back to a numeric PID");
  CHECK(pidfd_open_fault_case(ESRCH, fd),
        "pidfd_open ESRCH treats the process as gone");
  CHECK(reaper_fault_case(ENOSYS, fd, 0),
        "reaper pidfd_open ENOSYS stops execution and readiness without "
        "numeric kill");
  CHECK(reaper_fault_case(EPERM, fd, 0),
        "reaper pidfd_open EPERM stops execution and readiness without numeric "
        "kill");
  CHECK(reaper_fault_case(ENOSYS, fd, 1),
        "reaper pidfd_send_signal ENOSYS stops execution and readiness");
  CHECK(reaper_fault_case(EPERM, fd, 1),
        "reaper pidfd_send_signal EPERM stops execution and readiness");
  CHECK(reaper_fault_case(ENOSYS, fd, 2),
        "transient watchdog ENOSYS retires the instance after a clean reap");
  CHECK(reaper_fault_case(EPERM, fd, 2),
        "transient watchdog EPERM retires the instance after a clean reap");

  fake_status_fd = fd;
  guard_numeric_kill = 1;
  pidfd_kill_emulated = 1;
  struct census c;
  memset(&c, 0, sizeof c);
  pidfd_kill_calls = 0;
  numeric_kill_calls = 0;
  census_entry("/proc", (long)getpid(), 1, &c);
  CHECK(!c.broken && c.tasks == 1 && pidfd_kill_calls == 1 &&
            numeric_kill_calls == 0,
        "a live submission is signalled through its pidfd");
  const int faults[] = {ENOSYS, EPERM, EIO, ESRCH};
  for (size_t i = 0; i < sizeof faults / sizeof faults[0]; i++) {
    memset(&c, 0, sizeof c);
    pidfd_send_fault = faults[i];
    pidfd_kill_calls = 0;
    numeric_kill_calls = 0;
    census_entry("/proc", (long)getpid(), 1, &c);
    CHECK(c.broken == (faults[i] != ESRCH) && pidfd_kill_calls == 1 &&
              numeric_kill_calls == 0,
          "pidfd signal errors fail closed except for a gone process");
  }
  pidfd_send_fault = 0;
  memset(&c, 0, sizeof c);
  pidfd_poll_fault = EIO;
  pidfd_kill_calls = numeric_kill_calls = 0;
  census_entry("/proc", (long)getpid(), 1, &c);
  CHECK(c.broken && pidfd_kill_calls == 0 && numeric_kill_calls == 0,
        "pidfd poll errors fail closed without a signal");
  pidfd_poll_fault = 0;
  const int events[] = {POLLERR, POLLNVAL, POLLIN};
  for (size_t i = 0; i < sizeof events / sizeof events[0]; i++) {
    memset(&c, 0, sizeof c);
    pidfd_poll_events = events[i];
    pidfd_kill_calls = numeric_kill_calls = 0;
    census_entry("/proc", (long)getpid(), 1, &c);
    CHECK(c.broken == (events[i] != POLLIN) && pidfd_kill_calls == 0 &&
              numeric_kill_calls == 0,
          "pidfd poll rejects invalid events and skips an exited process");
  }
  pidfd_poll_events = 0;
  pidfd_kill_emulated = 0;
  guard_numeric_kill = 0;
  fake_status_fd = -1;
  close(fd);

  guard_numeric_kill = 1;
  numeric_kill_calls = 0;
  CHECK(pidfd_reaper_probe(getuid(), getgid()) == 0 && numeric_kill_calls == 0,
        "boot proves a real pidfd can kill a controlled child");
  const int unavailable[] = {ENOSYS, EPERM};
  for (size_t i = 0; i < sizeof unavailable / sizeof unavailable[0]; i++) {
    pidfd_open_fault = unavailable[i];
    numeric_kill_calls = 0;
    int rc = pidfd_reaper_probe(getuid(), getgid());
    CHECK(rc != 0 && errno == unavailable[i] && numeric_kill_calls == 0,
          "boot refuses unavailable pidfd_open without a numeric kill");
    pidfd_open_fault = 0;
    pidfd_send_fault = unavailable[i];
    numeric_kill_calls = 0;
    rc = pidfd_reaper_probe(getuid(), getgid());
    CHECK(rc != 0 && errno == unavailable[i] && numeric_kill_calls == 0,
          "boot refuses unavailable pidfd_send_signal without a numeric kill");
    pidfd_send_fault = 0;
  }
  guard_numeric_kill = 0;
}

static int resolve_cgroup(const char *membership, const char *mounts,
                          char *location, int *version) {
  FILE *groups = fmemopen((void *)membership, strlen(membership), "r");
  FILE *mountinfo = fmemopen((void *)mounts, strlen(mounts), "r");
  if (!groups || !mountinfo) {
    if (groups)
      fclose(groups);
    if (mountinfo)
      fclose(mountinfo);
    return -1;
  }
  int result = cgroup_location(groups, mountinfo, location, PATH_MAX, version);
  fclose(groups);
  fclose(mountinfo);
  return result;
}

static void test_budget(void) {
  struct census c;
  memset(&c, 0, sizeof c);
  c.tasks = BUDGET_TASKS + 1;
  CHECK(memory_verdict(&c, 0) == OVER_TASKS,
        "more submission threads than the budget is a breach");
  memset(&c, 0, sizeof c);
  /* A fork may multiply VmRSS without increasing the charged physical pages. */
  c.rss_kib = 3 * 350L * 1024L;
  CHECK(memory_verdict(&c, 350ULL << 20) == OVER_NONE,
        "shared fork pages are not charged once for every process");
  CHECK(memory_verdict(&c, 1152ULL << 20) == OVER_NONE,
        "1152 MiB of charged memory is within the budget");
  CHECK(memory_verdict(&c, (1152ULL << 20) + 1) == OVER_MEMORY,
        "charged memory above 1152 MiB exceeds the budget");
  c.broken = 1;
  CHECK(memory_verdict(&c, 0) == OVER_UNREADABLE,
        "an unreadable census is a breach");

  const char *v1_group = "3:cpu:/container0\n2:memory:/container0\n";
  const char *v1_mount = "29 24 0:26 /container0 /sys/fs/cgroup/memory "
                         "rw,nosuid,nodev,noexec - cgroup cgroup rw,memory\n";
  const char *v2_group = "0::/\n";
  const char *v2_mount = "30 24 0:27 / /sys/fs/cgroup rw,nosuid,nodev,noexec "
                         "- cgroup2 cgroup rw\n";
  char location[PATH_MAX];
  int version = 0;
  CHECK(resolve_cgroup(v1_group, v1_mount, location, &version) == 0 &&
            version == 1 && strcmp(location, "/sys/fs/cgroup/memory") == 0,
        "the Gen1 v1 memory group resolves to its own mount");
  CHECK(resolve_cgroup(v2_group, v2_mount, location, &version) == 0 &&
            version == 2 && strcmp(location, "/sys/fs/cgroup") == 0,
        "the unified v2 memory group resolves to its own mount");
  CHECK(resolve_cgroup("2:memory:/container0\n0::/\n", v1_mount, location,
                       &version) == 0 &&
            version == 1 && strcmp(location, "/sys/fs/cgroup/memory") == 0,
        "v1 memory takes precedence when a v2 entry follows");
  CHECK(resolve_cgroup("3:cpu:/container0\n", v1_mount, location, &version) !=
            0,
        "a missing memory controller is refused");
  CHECK(resolve_cgroup("2:memory:/other\n", v1_mount, location, &version) != 0,
        "a mount for a different group is refused");
  CHECK(resolve_cgroup("2:memory:/container0\n1:memory:/container0\n", v1_mount,
                       location, &version) != 0,
        "ambiguous memory hierarchies are refused");
  CHECK(resolve_cgroup(v1_group,
                       "29 24 0:26 /container0 /sys/fs/cgroup/memory rw - "
                       "cgroup cgroup rw,memory\n"
                       "30 24 0:27 /container0 /other rw - cgroup cgroup "
                       "rw,memory\n",
                       location, &version) != 0,
        "ambiguous mounts are refused");

  char path[] = "/tmp/runner-memory-unit-XXXXXX";
  int fd = mkstemp(path);
  CHECK(fd >= 0, "temporary memory counter");
  if (fd >= 0) {
    unlink(path);
    int previous = memory_usage_fd;
    memory_usage_fd = fd;
    uint64_t bytes = 0;
    CHECK(write(fd, "1207959552\n", 11) == 11 && memory_usage(&bytes) == 0 &&
              bytes == (1152ULL << 20),
          "memory counter reads the exact byte charge");
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "-1\n", 3) == 3 && memory_usage(&bytes) != 0,
          "negative counter values are refused");
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "18446744073709551616\n", 21) == 21 &&
              memory_usage(&bytes) != 0,
          "overflowing counter values are refused");
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "123x\n", 5) == 5 && memory_usage(&bytes) != 0,
          "a malformed counter is refused");
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "1048576\n", 8) == 8 && sample_memory_pressure() == 0,
          "a counter within budget permits executions");
    CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "1207959553\n", 11) == 11 &&
              sample_memory_pressure() == 1,
          "a counter above budget marks the instance busy without failing it");
    close(fd);
    CHECK(memory_usage(&bytes) != 0, "an unreadable counter is refused");
    memory_usage_fd = previous;
  }
}

static void test_memory_controls(void) {
  char base[] = "/tmp/runner-cgroup-controls-XXXXXX";
  char *dir = mkdtemp(base);
  CHECK(dir != NULL, "create cgroup guard fixture");
  if (!dir)
    return;
  int d = open(dir, O_RDONLY | O_DIRECTORY);
  int procs = d >= 0 ? openat(d, "cgroup.procs", O_CREAT | O_RDWR, 0600) : -1;
  int tasks = d >= 0 ? openat(d, "tasks", O_CREAT | O_RDWR, 0600) : -1;
  CHECK(d >= 0 && procs >= 0 && tasks >= 0, "create cgroup guard controls");
  if (d < 0 || procs < 0 || tasks < 0) {
    if (procs >= 0)
      close(procs);
    if (tasks >= 0)
      close(tasks);
    if (d >= 0) {
      unlinkat(d, "cgroup.procs", 0);
      unlinkat(d, "tasks", 0);
      close(d);
    }
    rmdir(dir);
    return;
  }
  uid_t owner = getuid();
  CHECK(cgroup_control_locked(d, "cgroup.procs", 1, owner) == 0,
        "a locked control file is accepted");
  CHECK(cgroup_control_locked(d, "missing", 1, owner) != 0,
        "a missing required control file is refused");
  CHECK(cgroup_control_locked(d, "cgroup.procs", 1, owner + 1) != 0,
        "a control file with the wrong owner is refused");
  CHECK(fchmod(procs, 0666) == 0 &&
            cgroup_control_locked(d, "cgroup.procs", 1, owner) != 0,
        "a group or world writable control file is refused");
  CHECK(fchmod(procs, 0600) == 0, "restore control file permissions");
  CHECK(cgroup_directory_locked(d, 1, owner) == 0,
        "a locked cgroup directory without descendants is accepted");
  CHECK(fchmod(d, 0777) == 0 && cgroup_directory_locked(d, 1, owner) != 0,
        "a writable cgroup directory is refused");
  CHECK(fchmod(d, 0700) == 0 && mkdirat(d, "child", 0700) == 0 &&
            cgroup_directory_locked(d, 1, owner) != 0,
        "a cgroup with a child directory is refused");
  unlinkat(d, "child", AT_REMOVEDIR);
  CHECK(symlinkat("/tmp", d, "escape") == 0 &&
            cgroup_directory_locked(d, 1, owner) != 0,
        "a cgroup directory with a symlink is refused");
  unlinkat(d, "escape", 0);
  struct statfs fs;
  CHECK(fstatfs(d, &fs) == 0 && cgroup_filesystem_valid(d, 1) != 0 &&
            cgroup_filesystem_valid(d, 2) != 0,
        "a non-cgroup filesystem is refused for both versions");

  char counter[] = "/tmp/runner-static-counter-XXXXXX";
  int fd = mkstemp(counter);
  CHECK(fd >= 0, "create a static memory counter");
  if (fd >= 0) {
    unlink(counter);
    int previous = memory_usage_fd;
    memory_usage_fd = fd;
    CHECK(write(fd, "0\n", 2) == 2 && memory_accounting_proof(dir) != 0,
          "boot refuses a counter that never charges allocations");
    memory_usage_fd = previous;
    close(fd);
  }
  close(procs);
  close(tasks);
  unlinkat(d, "cgroup.procs", 0);
  unlinkat(d, "tasks", 0);
  close(d);
  rmdir(dir);
}

static int test_tcp_response(const struct sockaddr_in *addr,
                             const char *request, char *response, size_t cap) {
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return -1;
  struct timeval timeout = {3, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  int status = -1;
  if (connect(s, (const struct sockaddr *)addr, sizeof *addr) == 0) {
    size_t len = strlen(request);
    if (send(s, request, len, MSG_NOSIGNAL) == (ssize_t)len) {
      size_t used = 0;
      ssize_t n;
      while (used + 1 < cap &&
             (n = recv(s, response + used, cap - used - 1, 0)) > 0)
        used += (size_t)n;
      response[used] = '\0';
      if (sscanf(response, "HTTP/1.1 %d", &status) != 1)
        status = -1;
    }
  }
  close(s);
  return status;
}

/* Stop the listener while queuing the body, so removing the drain must leave
 * bytes unread at close rather than relying on packet scheduling. */
static int test_large_busy_response(const struct sockaddr_in *addr,
                                    pid_t child) {
  int s = socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return 0;
  int child_status = 0;
  if (kill(child, SIGSTOP) != 0 ||
      waitpid(child, &child_status, WUNTRACED) != child ||
      !WIFSTOPPED(child_status)) {
    kill(child, SIGCONT);
    close(s);
    return 0;
  }
  struct timeval timeout = {3, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout);
  static char body[MAX_HEADERS * 4];
  memset(body, 'x', sizeof body);
  char header[256], response[1024];
  int h = snprintf(header, sizeof header,
                   "POST /execute HTTP/1.1\r\nHost: localhost\r\n"
                   "Content-Length: %zu\r\n\r\n",
                   sizeof body);
  int ok = connect(s, (const struct sockaddr *)addr, sizeof *addr) == 0 &&
           send(s, header, (size_t)h, MSG_NOSIGNAL) == h;
  size_t sent = 0;
  while (ok && sent < sizeof body) {
    ssize_t n = send(s, body + sent, sizeof body - sent, MSG_NOSIGNAL);
    if (n <= 0)
      ok = 0;
    else
      sent += (size_t)n;
  }
  if (kill(child, SIGCONT) != 0)
    ok = 0;
  size_t used = 0;
  ssize_t n = -1;
  while (ok && used + 1 < sizeof response &&
         (n = recv(s, response + used, sizeof response - used - 1, 0)) > 0)
    used += (size_t)n;
  response[used] = '\0';
  int status = -1;
  ok = ok && n == 0 && sscanf(response, "HTTP/1.1 %d", &status) == 1 &&
       status == 503 && strstr(response, "\r\nRetry-After: 1\r\n");
  close(s);
  return ok;
}

/* Drive the real accept loop with a persistent, initially high counter. */
static void test_memory_listener(int counter, const char *post) {
  int ls = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t addrlen = sizeof addr;
  int set_up =
      ls >= 0 && bind(ls, (struct sockaddr *)&addr, sizeof addr) == 0 &&
      getsockname(ls, (struct sockaddr *)&addr, &addrlen) == 0 &&
      listen(ls, 8) == 0 && pwrite(counter, "1207959553\n", 11, 0) == 11;
  CHECK(set_up, "set up a listener with a slow-releasing counter");
  if (!set_up) {
    if (ls >= 0)
      close(ls);
    return;
  }
  pid_t child = fork();
  CHECK(child >= 0, "start the pressured listener");
  if (child == 0)
    _exit(serve_loop(ls));
  close(ls);
  if (child < 0)
    return;
  char response[1024];
  CHECK(test_tcp_response(&addr, post, response, sizeof response) == 503 &&
            strstr(response, "\r\nRetry-After: 1\r\n") &&
            test_tcp_response(&addr, post, response, sizeof response) == 503 &&
            strstr(response, "\r\nRetry-After: 1\r\n") &&
            test_tcp_response(&addr, "GET /health HTTP/1.1\r\n\r\n", response,
                              sizeof response) == 200,
        "the listener stays alive and promptly rejects repeated executions");
  CHECK(test_large_busy_response(&addr, child),
        "a large busy response finishes without TCP reset");
  CHECK(pwrite(counter, "0001048576\n", 11, 0) == 11 &&
            test_tcp_response(&addr, post, response, sizeof response) == 400,
        "the same listener admits requests once the counter falls");
  kill(child, SIGTERM);
  waitpid(child, NULL, 0);
}

/* Advance a shared monotonic clock to test the real listener without sleeping.
 * The counter falls just before the first ceiling, then remains high through
 * a second ceiling. The parent observes the actual child exit in both cases. */
static void test_memory_deadline(int counter, const char *post) {
  volatile long *clock = mmap(NULL, sizeof *clock, PROT_READ | PROT_WRITE,
                              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
  CHECK(clock != MAP_FAILED, "create the shared pressure clock");
  if (clock == MAP_FAILED)
    return;
  fake_monotonic_ms = clock;
  *clock = 1000;
  memory_pressure = 0;
  int ls = socket(AF_INET, SOCK_STREAM, 0);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t addrlen = sizeof addr;
  int set_up =
      ls >= 0 && bind(ls, (struct sockaddr *)&addr, sizeof addr) == 0 &&
      getsockname(ls, (struct sockaddr *)&addr, &addrlen) == 0 &&
      listen(ls, 8) == 0 && pwrite(counter, "1207959553\n", 11, 0) == 11;
  CHECK(set_up, "set up the deadline listener");
  if (!set_up) {
    if (ls >= 0)
      close(ls);
    fake_monotonic_ms = NULL;
    munmap((void *)clock, sizeof *clock);
    return;
  }
  pid_t child = fork();
  CHECK(child >= 0, "start the deadline listener");
  if (child == 0)
    _exit(serve_loop(ls));
  close(ls);
  if (child < 0) {
    fake_monotonic_ms = NULL;
    munmap((void *)clock, sizeof *clock);
    return;
  }
  char response[1024];
  CHECK(test_tcp_response(&addr, post, response, sizeof response) == 503,
        "pressure starts the recovery clock");
  *clock = 1000 + MEMORY_PRESSURE_MAX_MS - 1;
  CHECK(test_tcp_response(&addr, post, response, sizeof response) == 503 &&
            pwrite(counter, "0001048576\n", 11, 0) == 11 &&
            test_tcp_response(&addr, post, response, sizeof response) == 400 &&
            waitpid(child, NULL, WNOHANG) == 0,
        "a charge settling just before the ceiling keeps the listener alive");

  *clock = 200000;
  CHECK(pwrite(counter, "1207959553\n", 11, 0) == 11 &&
            test_tcp_response(&addr, post, response, sizeof response) == 503,
        "new pressure starts a fresh recovery clock");
  *clock = 200000 + MEMORY_PRESSURE_MAX_MS - 1;
  CHECK(test_tcp_response(&addr, post, response, sizeof response) == 503 &&
            waitpid(child, NULL, WNOHANG) == 0,
        "the listener remains alive before the recovery ceiling");
  *clock = 200000 + MEMORY_PRESSURE_MAX_MS;
  /* Wake the listener if it has not already observed the expired deadline. */
  (void)test_tcp_response(&addr, post, response, sizeof response);
  int pfd = (int)syscall(SYS_pidfd_open, child, 0);
  struct pollfd observed = {pfd, POLLIN, 0};
  int signalled = pfd >= 0 && poll(&observed, 1, 1500) > 0;
  int status = 0;
  if (!signalled)
    kill(child, SIGTERM);
  int waited = waitpid(child, &status, 0) == child;
  CHECK(signalled && waited && WIFEXITED(status) && WEXITSTATUS(status) == 3,
        "continuous memory pressure replaces the instance at the ceiling");
  if (pfd >= 0)
    close(pfd);
  fake_monotonic_ms = NULL;
  memory_pressure = 0;
  munmap((void *)clock, sizeof *clock);
}

static void test_memory_admission(void) {
  char counter[] = "/tmp/runner-pressure-counter-XXXXXX";
  int fd = mkstemp(counter);
  CHECK(fd >= 0, "create a slow-releasing memory counter");
  if (fd < 0)
    return;
  unlink(counter);
  int previous = memory_usage_fd;
  int old_ready = ready, old_reap = reap_failed, old_wipe = wipe_failed;
  int old_unsafe = unsafe_mode, old_pressure = memory_pressure;
  long old_since = memory_pressure_since;
  memory_usage_fd = fd;
  ready = 1;
  reap_failed = wipe_failed = unsafe_mode = memory_pressure = 0;
  const char *post = "POST /execute HTTP/1.1\r\nHost: localhost\r\n"
                     "Content-Length: 2\r\n\r\n{}";
  char response[1024];
  CHECK(write(fd, "1207959553\n", 11) == 11 &&
            test_http_response(post, response, sizeof response) == 503 &&
            strstr(response, "\r\nRetry-After: 1\r\n") && memory_pressure &&
            !reap_failed,
        "above budget returns 503 with Retry-After and keeps the instance");
  CHECK(test_http_response(post, response, sizeof response) == 503 &&
            strstr(response, "\r\nRetry-After: 1\r\n") && !reap_failed &&
            test_http_status("GET /health HTTP/1.1\r\n\r\n") == 200,
        "continued pressure keeps refusing execution while health remains up");
  CHECK(ftruncate(fd, 0) == 0 && lseek(fd, 0, SEEK_SET) == 0 &&
            write(fd, "1048576\n", 8) == 8 &&
            test_http_response(post, response, sizeof response) == 400 &&
            !memory_pressure && !reap_failed,
        "when the counter falls, executions reach normal request validation");
  test_memory_listener(fd, post);
  test_memory_deadline(fd, post);
  volatile long clock = 1000;
  fake_monotonic_ms = &clock;
  memory_pressure = 0;
  CHECK(pwrite(fd, "1207959553\n", 11, 0) == 11 &&
            sample_memory_pressure() == 1,
        "the latch test starts above budget");
  clock += MEMORY_PRESSURE_MAX_MS;
  CHECK(sample_memory_pressure() == 2 &&
            pwrite(fd, "0001048576\n", 11, 0) == 11 &&
            sample_memory_pressure() == 2,
        "recovery remains due when memory falls after the ceiling");
  fake_monotonic_ms = NULL;
  memory_pressure = 0;
  close(fd);
  CHECK(test_http_response(post, response, sizeof response) == 503 &&
            reap_failed && !strstr(response, "\r\nRetry-After:") &&
            test_http_status("GET /health HTTP/1.1\r\n\r\n") == 503,
        "an unreadable counter fails closed and marks the instance unhealthy");
  memory_usage_fd = previous;
  ready = old_ready;
  reap_failed = old_reap;
  wipe_failed = old_wipe;
  unsafe_mode = old_unsafe;
  memory_pressure = old_pressure;
  memory_pressure_since = old_since;
}

static void test_scratch_tree(void) {
  char base[] = "/tmp/runner-unit-meter-XXXXXX";
  char outside[] = "/tmp/runner-unit-outside-XXXXXX";
  char *root = mkdtemp(base);
  int ext = mkstemp(outside);
  if (!root || ext < 0) {
    CHECK(0, "temporary files for scratch accounting");
    if (ext >= 0) {
      close(ext);
      unlink(outside);
    }
    return;
  }
  CHECK(ftruncate(ext, (off_t)BUDGET_SCRATCH_BYTES + 1) == 0,
        "outside file is larger than the scratch budget");
  close(ext);
  char file[512], linkname[512], symlinkname[512], blocked[512];
  snprintf(file, sizeof file, "%s/file", root);
  snprintf(linkname, sizeof linkname, "%s/link", root);
  snprintf(symlinkname, sizeof symlinkname, "%s/outside", root);
  snprintf(blocked, sizeof blocked, "%s/blocked", root);
  write_file(file, "data", 0600);
  CHECK(link(file, linkname) == 0 && symlink(outside, symlinkname) == 0,
        "scratch tree has a hard link and an outside symlink");
  unsigned long long bytes = 0, inodes = 0;
  int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  int rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == 0 && inodes == 3 && bytes >= 8 && bytes <= BUDGET_SCRATCH_BYTES,
        "scratch counts names without following a symlink outside the run");
  char vanished[512];
  snprintf(vanished, sizeof vanished, "%s/vanish", root);
  write_file(vanished, "temporary", 0600);
  bytes = inodes = 0;
  scan_fault = ENOENT;
  scan_fault_seen = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == 0 && scan_fault_seen == 1 && inodes == 3,
        "a file removed between readdir and fstatat is skipped");

  write_file(vanished, "temporary", 0600);
  bytes = inodes = 0;
  scan_fault = EACCES;
  scan_fault_seen = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == -1 && errno == EACCES && scan_fault_seen == 1,
        "a scratch fstatat permission error fails closed");

  bytes = inodes = 0;
  scan_fault = EIO;
  scan_fault_seen = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == -1 && errno == EIO && scan_fault_seen == 1,
        "a scratch fstatat I/O error fails closed");

  bytes = inodes = 0;
  scan_fault = -1;
  scan_fault_seen = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == -1 && errno == EIO && scan_fault_seen == 1,
        "a scratch directory iteration error fails closed");

  struct scratch_baseline baseline;
  CHECK(filesystem_usage(root, &baseline) == 0,
        "measure the scratch backing filesystem");
  scan_fault = -2;
  scan_fault_seen = 0;
  rc = scratch_usage(root, &baseline, &bytes, &inodes);
  CHECK(rc == -1 && errno == EACCES && scan_fault_seen == 1,
        "a scratch root-open error fails closed");
  unlink(vanished);
  fd = open(file, O_WRONLY | O_CLOEXEC);
  CHECK(fd >= 0 && ftruncate(fd, (off_t)BUDGET_SCRATCH_BYTES + 1) == 0,
        "create an over-budget sparse file in the run");
  if (fd >= 0)
    close(fd);
  bytes = inodes = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc == 0 && bytes > BUDGET_SCRATCH_BYTES,
        "scratch accounting stops when a run exceeds its byte budget");
  unlink(linkname);
  unlink(file);
  CHECK(mkdir(blocked, 0000) == 0, "create an unreadable scratch directory");
  bytes = inodes = 0;
  fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  rc = fd < 0 ? -1 : scratch_tree(fd, 0, &bytes, &inodes);
  CHECK(rc != 0, "an unreadable scratch subtree fails closed");
  chmod(blocked, 0700);
  remove_tree(root);
  unlink(outside);
}

static void test_unlinked_scratch(void) {
  char base[] = "/tmp/runner-unit-unlinked-XXXXXX";
  char *root = mkdtemp(base);
  struct scratch_baseline baseline;
  if (!root || filesystem_usage(root, &baseline) != 0) {
    CHECK(0, "measure the backing filesystem before the run");
    if (root)
      rmdir(root);
    return;
  }
  char name[512];
  snprintf(name, sizeof name, "%s/held", root);
  int fd = open(name, O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0600);
  if (fd < 0) {
    CHECK(0, "open a scratch file to unlink while held");
    rmdir(root);
    return;
  }
  CHECK(unlink(name) == 0 && posix_fallocate(fd, 0, 65536) == 0,
        "allocate an unlinked but open scratch file");
  unsigned long long bytes = 0, inodes = 0;
  int rc = scratch_usage(root, &baseline, &bytes, &inodes);
  CHECK(rc == 0 && bytes >= 65536,
        "filesystem growth cross-check sees allocated unlinked files");
  close(fd);
  rmdir(root);
}

/* A tree the walk can read: one file, one directory the uid cannot search
 * (pruned, not an error), and with broken set one directory the uid can search
 * but not read, which is a traversal error. */
static char *make_walk_root(int broken) {
  char *root = strdup("/tmp/runner-unit-walk-XXXXXX");
  if (!root || !mkdtemp(root))
    return NULL;
  char p[700];
  snprintf(p, sizeof p, "%s/tree", root);
  mkdir(p, 0755);
  snprintf(p, sizeof p, "%s/tree/file", root);
  write_file(p, "x\n", 0444);
  snprintf(p, sizeof p, "%s/sealed", root);
  mkdir(p, 0000);
  if (broken) {
    snprintf(p, sizeof p, "%s/unread", root);
    mkdir(p, 0100);
  }
  snprintf(p, sizeof p, "%s/tree", root);
  chmod(p, 0555);
  chmod(root, 0555);
  return root;
}

static void test_walk(void) {
  char *clean = make_walk_root(0);
  char *broken = make_walk_root(1);
  if (!clean || !broken) {
    CHECK(0, "temporary trees for the walk check");
    return;
  }
  char *envp[] = {(char *)"PATH=/usr/bin:/bin", NULL};
  char *argv1[] = {(char *)"/bin/sh", (char *)"-c", (char *)walk_script,
                   (char *)"walk",    clean,        NULL};
  struct outcome o;
  int rc = run_child(argv1, envp, clean, private_input("", 0), 60000L, 0, &o);
  CHECK(rc == 0 && contains(o.out.data, "SELFTEST-PROBE-DONE") &&
            !contains(o.out.data, "WRITABLE") &&
            !contains(o.out.data, "WALK-FAILED"),
        "a complete walk with nothing writable passes the boot gate");
  outcome_free(&o);
  char *argv2[] = {(char *)"/bin/sh", (char *)"-c", (char *)walk_script,
                   (char *)"walk",    broken,       NULL};
  rc = run_child(argv2, envp, broken, private_input("", 0), 60000L, 0, &o);
  CHECK(rc == 0 && contains(o.out.data, "WALK-FAILED") &&
            !contains(o.out.data, "SELFTEST-PROBE-DONE"),
        "a traversal error blocks the boot gate: the walk prints no completion "
        "marker");
  outcome_free(&o);
  char run[700], child[800], sibling[700];
  snprintf(run, sizeof run, "%s/run", clean);
  chmod(clean, 0700);
  CHECK(mkdir(run, 0700) == 0, "create the allowed scratch directory");
  static const char *sub[] = {"home", "tmp", "cache"};
  for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++) {
    snprintf(child, sizeof child, "%s/%s", run, sub[i]);
    CHECK(mkdir(child, 0700) == 0, "create an allowed scratch subdirectory");
  }
  chmod(clean, 0555);
  char *argv3[] = {(char *)"/bin/sh",
                   (char *)"-c",
                   (char *)walk_script,
                   (char *)"walk",
                   clean,
                   run,
                   NULL};
  rc = run_child(argv3, envp, run, private_input("", 0), 60000L, 0, &o);
  CHECK(rc == 0 && contains(o.out.data, "RUN-DIR-OK\n") &&
            !contains(o.out.data, "WRITABLE ") &&
            !contains(o.out.data, "OWNED "),
        "the walk accepts exactly the active writable scratch tree");
  outcome_free(&o);
  snprintf(sibling, sizeof sibling, "%s/sibling", clean);
  chmod(clean, 0700);
  CHECK(mkdir(sibling, 0777) == 0 && chmod(sibling, 0777) == 0,
        "create a writable sibling outside the allowed scratch");
  chmod(clean, 0555);
  rc = run_child(argv3, envp, run, private_input("", 0), 60000L, 0, &o);
  CHECK(rc == 0 && contains(o.out.data, "WRITABLE ") &&
            contains(o.out.data, "RUN-DIR-OK\n"),
        "the walk reports writable siblings outside the active scratch tree");
  outcome_free(&o);
  remove_tree(clean);
  remove_tree(broken);
  free(clean);
  free(broken);
}

int main(void) {
  if (getenv("RUNNER_MEMORY_UNIT_ONLY")) {
    test_budget();
    test_memory_controls();
    test_memory_admission();
    if (failures) {
      fprintf(stderr, "unit: %d check(s) failed\n", failures);
      return 1;
    }
    puts("unit: memory checks passed");
    return 0;
  }
  test_pidfd_reaper();
  test_parse();
  test_diagnostics();
  test_private_input();
  test_run_stdin();
  test_deep_removal();
  test_wipe_fails_closed();
  test_census();
  test_budget();
  test_memory_controls();
  test_memory_admission();
  test_scratch_tree();
  test_unlinked_scratch();
  test_walk();
  if (failures) {
    fprintf(stderr, "unit: %d check(s) failed\n", failures);
    return 1;
  }
  puts("unit: all checks passed");
  return 0;
}
