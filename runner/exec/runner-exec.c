/* Copyright 2026 iyilang contributors. Licensed under the Apache License,
 * Version 2.0.
 *
 * runner-exec: the supervisor of the iyi try runner.
 *
 * It runs as root and serves two endpoints:
 *   GET  /health   200 {"status":"ok",...} only after the boot self-test
 * passed. 503 otherwise. POST /execute  one submission, JSON in, JSON out
 * (contract C-R).
 *
 * Per submission it creates a fresh scratch directory owned by uid 20001,
 * writes the source and stdin before any uid-20001 process exists, runs the
 * compiler and the program as uid 20001 under no-egress (seccomp filter,
 * no_new_privs, proven in-process before exec), captures both output streams
 * with caps, enforces one wall clock across compile and run by killing the
 * session, kills every uid-20001 process after each run, and wipes the scratch.
 *
 * ALLOW_UNSAFE=true, spelled exactly, is the only opt-out. It runs everything
 * as the server's own uid with no filter and passes the server's environment
 * through, so the confinement proof can show what confinement stops. /health
 * answers 503 in that mode. It is for the negative control and local
 * development only.
 *
 * Requests are handled one at a time. The platform queue holds the rest
 * (Cloud Run concurrency 1).
 *
 * `runner-exec selftest` runs the boot gate the server runs before it listens:
 * uid and filter checks, a writable-set probe as uid 20001, and a real confined
 * compile and run. It exits 0 only when all of them hold.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <grp.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SCRATCH_ROOT "/scratch"
#define EXTRA_DENY "/usr/local/bin/extra-deny"
#define NO_EGRESS "/usr/local/bin/no-egress"
#define IYI "/opt/iyi/bin/iyi"
#define COMPILER_FILE "/opt/try/compiler.txt"
#define SUBMIT_UID 20001
#define SUBMIT_GID 20001
#define OUT_CAP 65536u
#define MAX_SOURCE 65536u
#define MAX_BODY (4u * MAX_SOURCE + 4096u)
#define MAX_HEADERS 8192u
#define MAX_WALL_MS 10000L
#define DEFAULT_PORT 9292
#define LIMIT_CPU_S 25
#define LIMIT_AS (3ULL << 30)
#define LIMIT_NPROC 256
#define LIMIT_FSIZE (64ULL << 20)
#define LIMIT_NOFILE 256
#define POLL_SLICE_MS 20
#define EXIT_GRACE_MS 200

extern char **environ;

struct buf {
  char *data; /* OUT_CAP + 1 bytes, always NUL terminated */
  size_t len;
  int truncated;
};

struct outcome {
  int exited;       /* the child was reaped with a status */
  int code;         /* exit status when it exited normally */
  int sig;          /* terminating signal, 0 when none */
  int timed_out;    /* the wall clock expired before the child finished */
  long ms;          /* elapsed wall time */
  long max_rss_kib; /* peak resident set of the child, from wait4 */
  struct buf out;
  struct buf err;
};

struct request {
  char mode[16]; /* run, check or format */
  long wall_ms;
  char *source;
  size_t source_len;
  char *stdin_bytes;
  size_t stdin_len;
};

static char compiler_line[256] = "unknown";
static volatile sig_atomic_t ready = 0;
static int log_requests = 1; /* off while the boot self-test runs */
static int unsafe_mode = 0;

static void fail(const char *what) {
  fprintf(stderr, "runner-exec: %s: %s\n", what, strerror(errno));
  exit(2);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static void buf_init(struct buf *b) {
  b->data = malloc(OUT_CAP + 1);
  if (!b->data)
    fail("malloc");
  b->data[0] = '\0';
  b->len = 0;
  b->truncated = 0;
}

static void buf_add(struct buf *b, const char *p, size_t n) {
  size_t room = OUT_CAP - b->len;
  if (n > room) {
    b->truncated = 1;
    n = room;
  }
  memcpy(b->data + b->len, p, n);
  b->len += n;
  b->data[b->len] = '\0';
}

/* Removes every occurrence of prefix, so paths in a learner's output read as
 * main.iyi and never as the server's layout. Only shrinks the buffer. */
static void strip_prefix_all(struct buf *b, const char *prefix) {
  size_t plen = strlen(prefix);
  size_t w = 0, r = 0;
  while (r < b->len) {
    if (b->len - r >= plen && memcmp(b->data + r, prefix, plen) == 0) {
      r += plen;
      continue;
    }
    b->data[w++] = b->data[r++];
  }
  b->len = w;
  b->data[w] = '\0';
}

/* Kills every process of uid 20001. The reaper switches uid and refuses to
 * continue unless it did: kill(-1) as root would reach the server. Orphans
 * reparent to this process (subreaper), so they are reaped here too. */
static void reap_submissions(void) {
  if (unsafe_mode)
    return; /* submissions run as the server's uid; see header */
  pid_t k = fork();
  if (k < 0)
    fail("fork reaper");
  if (k == 0) {
    if (setgroups(0, NULL) != 0 || setgid(SUBMIT_GID) != 0 ||
        setuid(SUBMIT_UID) != 0)
      _exit(3);
    if (getuid() != SUBMIT_UID)
      _exit(3);
    kill(-1, SIGKILL);
    _exit(0);
  }
  int st;
  if (waitpid(k, &st, 0) != k || !WIFEXITED(st) || WEXITSTATUS(st) != 0) {
    fprintf(stderr, "runner-exec: reaper did not run as uid %d\n", SUBMIT_UID);
    exit(2);
  }
  for (int i = 0; i < 200; i++) {
    pid_t r = waitpid(-1, NULL, WNOHANG);
    if (r > 0)
      continue;
    if (r < 0 && errno == ECHILD)
      break;
    struct timespec ts = {0, 2000000};
    nanosleep(&ts, NULL);
  }
}

static void set_limits(void) {
  struct rlimit r;
  r.rlim_cur = r.rlim_max = LIMIT_CPU_S;
  setrlimit(RLIMIT_CPU, &r);
  r.rlim_cur = r.rlim_max = LIMIT_AS;
  setrlimit(RLIMIT_AS, &r);
  r.rlim_cur = r.rlim_max = LIMIT_NPROC;
  setrlimit(RLIMIT_NPROC, &r);
  r.rlim_cur = r.rlim_max = LIMIT_FSIZE;
  setrlimit(RLIMIT_FSIZE, &r);
  r.rlim_cur = r.rlim_max = LIMIT_NOFILE;
  setrlimit(RLIMIT_NOFILE, &r);
}

/* Runs argv in a new session with stdin_fd (closed here), captures both
 * streams with caps, and enforces budget_ms. On deadline or cap breach the
 * session is killed and every uid-20001 process is reaped. */
/* no-egress announces its proof on stderr before exec. That line is for
 * operators, not the learner, so it is removed from the captured stream. */
static void drop_proof_line(struct buf *b) {
  static const char tag[] = "no-egress: verified in-process";
  size_t tlen = sizeof tag - 1;
  if (b->len < tlen || memcmp(b->data, tag, tlen) != 0)
    return;
  char *nl = memchr(b->data, '\n', b->len);
  size_t cut = nl ? (size_t)(nl - b->data) + 1 : b->len;
  memmove(b->data, b->data + cut, b->len - cut);
  b->len -= cut;
  b->data[b->len] = '\0';
}

static void run_child(char *const argv[], char *const envp[], const char *cwd,
                      int stdin_fd, long budget_ms, struct outcome *o) {
  int op[2], ep[2];
  memset(o, 0, sizeof *o);
  buf_init(&o->out);
  buf_init(&o->err);

  if (pipe2(op, O_CLOEXEC) != 0 || pipe2(ep, O_CLOEXEC) != 0)
    fail("pipe");

  long start = now_ms();
  pid_t pid = fork();
  if (pid < 0)
    fail("fork");

  if (pid == 0) {
    if (setsid() < 0)
      _exit(126);
    if (dup2(stdin_fd, 0) < 0 || dup2(op[1], 1) < 0 || dup2(ep[1], 2) < 0)
      _exit(126);
    for (int fd = 3; fd < 1024; fd++)
      close(fd);
    set_limits();
    if (chdir(cwd) != 0)
      _exit(126);
    execve(argv[0], argv, envp);
    _exit(127);
  }

  close(op[1]);
  close(ep[1]);
  close(stdin_fd);
  int ofd = op[0];
  int efd = ep[0];
  int exited = 0;
  int killed = 0;
  int status = 0;
  long exit_deadline = 0;
  struct rusage ru;
  memset(&ru, 0, sizeof ru);
  char tmp[4096];

  for (;;) {
    long elapsed = now_ms() - start;

    if (!exited && wait4(pid, &status, WNOHANG, &ru) == pid) {
      exited = 1;
      exit_deadline = elapsed + EXIT_GRACE_MS;
    }
    if (exited && ofd < 0 && efd < 0)
      break;
    /* A grandchild may keep a pipe open after the child exited; reaped below.
     */
    if (exited && elapsed >= exit_deadline)
      break;
    if (!exited && elapsed >= budget_ms) {
      o->timed_out = 1;
      break;
    }

    struct pollfd pf[2] = {{ofd, POLLIN, 0}, {efd, POLLIN, 0}};
    int rc = poll(pf, 2, POLL_SLICE_MS);
    if (rc < 0 && errno != EINTR)
      fail("poll");
    if (rc > 0) {
      for (int i = 0; i < 2; i++) {
        int *fdp = i == 0 ? &ofd : &efd;
        struct buf *b = i == 0 ? &o->out : &o->err;
        if (*fdp < 0 || !(pf[i].revents & (POLLIN | POLLHUP | POLLERR)))
          continue;
        ssize_t n = read(*fdp, tmp, sizeof tmp);
        if (n > 0) {
          buf_add(b, tmp, (size_t)n);
        } else if (n == 0 || (errno != EINTR && errno != EAGAIN)) {
          close(*fdp);
          *fdp = -1;
        }
      }
    }
    if (o->out.truncated || o->err.truncated) {
      killed = 1;
      break;
    }
  }

  if (!exited) {
    kill(-pid, SIGKILL);
    killed = 1;
    wait4(pid, &status, 0, &ru);
    exited = 1;
  }
  if (ofd >= 0)
    close(ofd);
  if (efd >= 0)
    close(efd);
  reap_submissions();

  if (WIFEXITED(status))
    o->code = WEXITSTATUS(status);
  else if (WIFSIGNALED(status))
    o->sig = WTERMSIG(status);
  if ((killed || o->timed_out) && o->sig == 0)
    o->sig = SIGKILL;
  drop_proof_line(&o->err);
  o->max_rss_kib = ru.ru_maxrss;
  o->exited = exited;
  o->ms = now_ms() - start;
}

static const char *sig_name(int sig) {
  switch (sig) {
  case SIGKILL:
    return "SIGKILL";
  case SIGSEGV:
    return "SIGSEGV";
  case SIGXCPU:
    return "SIGXCPU";
  case SIGABRT:
    return "SIGABRT";
  case SIGBUS:
    return "SIGBUS";
  case SIGFPE:
    return "SIGFPE";
  case SIGTERM:
    return "SIGTERM";
  default:
    return "SIGOTHER";
  }
}

/* A fresh scratch directory owned by the submission uid, with home, tmp and
 * cache subdirectories. */
static void make_scratch(char *dir, size_t n) {
  snprintf(dir, n, "%s/run-XXXXXX", SCRATCH_ROOT);
  if (!mkdtemp(dir))
    fail("mkdtemp scratch");
  if (chown(dir, SUBMIT_UID, SUBMIT_GID) != 0 || chmod(dir, 0700) != 0)
    fail("scratch owner");
  static const char *sub[] = {"home", "tmp", "cache"};
  for (int i = 0; i < 3; i++) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, sub[i]);
    if (mkdir(p, 0700) != 0 || chown(p, SUBMIT_UID, SUBMIT_GID) != 0)
      fail("scratch subdir");
  }
}

/* Root writes a scratch file before any submission process exists. O_EXCL and
 * O_NOFOLLOW refuse a planted link. */
static void write_scratch_file(const char *dir, const char *name,
                               const char *data, size_t len) {
  int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dfd < 0)
    fail("open scratch dir");
  int fd = openat(dfd, name,
                  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0)
    fail("create scratch file");
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
    if (w < 0 && errno == EINTR)
      continue;
    if (w <= 0)
      fail("write scratch file");
    off += (size_t)w;
  }
  if (fchown(fd, SUBMIT_UID, SUBMIT_GID) != 0)
    fail("chown scratch file");
  close(fd);
  close(dfd);
}

static int open_scratch_file(const char *dir, const char *name) {
  char p[512];
  snprintf(p, sizeof p, "%s/%s", dir, name);
  int fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    fail("open scratch input");
  return fd;
}

static int remove_cb(const char *path, const struct stat *sb, int flag,
                     struct FTW *ftw) {
  (void)sb;
  (void)flag;
  (void)ftw;
  return remove(path);
}

static void wipe_scratch(const char *dir) {
  nftw(dir, remove_cb, 64, FTW_DEPTH | FTW_PHYS);
}

/* Prefixes argv with no-egress as the submission uid, unless ALLOW_UNSAFE. */
static char *const *confine(char *const inner[], char *store[32]) {
  if (unsafe_mode)
    return inner;
  int n = 0;
  store[n++] = (char *)EXTRA_DENY;
  store[n++] = (char *)"--";
  store[n++] = (char *)NO_EGRESS;
  store[n++] = (char *)"--user";
  store[n++] = (char *)"20001:20001";
  for (int i = 0; inner[i] && n < 30; i++)
    store[n++] = inner[i];
  store[n] = NULL;
  return store;
}

/* JSON string writer. Invalid UTF-8 becomes U+FFFD so the answer always parses.
 */
static void json_bytes(FILE *f, const char *s, size_t n) {
  fputc('"', f);
  size_t i = 0;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    if (c == '"') {
      fputs("\\\"", f);
      i++;
    } else if (c == '\\') {
      fputs("\\\\", f);
      i++;
    } else if (c == '\n') {
      fputs("\\n", f);
      i++;
    } else if (c == '\r') {
      fputs("\\r", f);
      i++;
    } else if (c == '\t') {
      fputs("\\t", f);
      i++;
    } else if (c < 0x20) {
      fprintf(f, "\\u%04x", c);
      i++;
    } else if (c < 0x80) {
      fputc(c, f);
      i++;
    } else {
      size_t need = (c >= 0xC2 && c <= 0xDF)   ? 2
                    : (c >= 0xE0 && c <= 0xEF) ? 3
                    : (c >= 0xF0 && c <= 0xF4) ? 4
                                               : 0;
      int ok = need != 0 && i + need <= n;
      for (size_t k = 1; ok && k < need; k++)
        ok = ((unsigned char)s[i + k] & 0xC0) == 0x80;
      if (ok) {
        fwrite(s + i, 1, need, f);
        i += need;
      } else {
        fputs("\\ufffd", f);
        i++;
      }
    }
  }
  fputc('"', f);
}

static size_t trim_s(const struct buf *b, size_t *end) {
  size_t s = 0, e = b->len;
  while (s < e &&
         (b->data[s] == ' ' || b->data[s] == '\n' || b->data[s] == '\t'))
    s++;
  while (e > s && (b->data[e - 1] == ' ' || b->data[e - 1] == '\n' ||
                   b->data[e - 1] == '\t'))
    e--;
  *end = e;
  return s;
}

/* Compiler diagnostics are printed as JSON only when the whole output is one
 * array, so a capped or partial array never reaches the answer. */
static int is_whole_array(const struct buf *b) {
  if (b->truncated)
    return 0;
  size_t e, s = trim_s(b, &e);
  return e - s >= 2 && b->data[s] == '[' && b->data[e - 1] == ']';
}

static void write_whole_array(FILE *f, const struct buf *b) {
  size_t e, s = trim_s(b, &e);
  fwrite(b->data + s, 1, e - s, f);
}

/* The learner's environment is an allowlist. ALLOW_UNSAFE passes the server's.
 */
static char **make_env(const char *home, const char *tmpdir, const char *cache,
                       int compile) {
  static char bufs[8][512];
  static char *env[8];
  if (unsafe_mode)
    return environ;
  int n = 0;
  snprintf(bufs[n], sizeof bufs[n], "PATH=/opt/iyi/bin:/usr/bin:/bin");
  env[n] = bufs[n];
  n++;
  snprintf(bufs[n], sizeof bufs[n], "HOME=%s", home);
  env[n] = bufs[n];
  n++;
  snprintf(bufs[n], sizeof bufs[n], "TMPDIR=%s", tmpdir);
  env[n] = bufs[n];
  n++;
  snprintf(bufs[n], sizeof bufs[n], "LANG=C.UTF-8");
  env[n] = bufs[n];
  n++;
  if (compile) {
    snprintf(bufs[n], sizeof bufs[n], "IYI_CACHE_DIR=%s", cache);
    env[n] = bufs[n];
    n++;
    snprintf(bufs[n], sizeof bufs[n], "CC=cc");
    env[n] = bufs[n];
    n++;
  }
  env[n] = NULL;
  return env;
}

static void load_compiler_line(void) {
  FILE *f = fopen(COMPILER_FILE, "r");
  if (!f)
    return;
  if (fgets(compiler_line, sizeof compiler_line, f)) {
    size_t l = strlen(compiler_line);
    while (l > 0 &&
           (compiler_line[l - 1] == '\n' || compiler_line[l - 1] == '\r'))
      compiler_line[--l] = '\0';
  }
  fclose(f);
}

/* Runs one request and writes its answer as JSON. The scratch tree is removed
 * on every path. */
static void execute(const struct request *q, FILE *out) {
  char dir[256];
  make_scratch(dir, sizeof dir);
  char home[512], tmpdir[512], cache[512], prefix[300];
  snprintf(home, sizeof home, "%s/home", dir);
  snprintf(tmpdir, sizeof tmpdir, "%s/tmp", dir);
  snprintf(cache, sizeof cache, "%s/cache", dir);
  snprintf(prefix, sizeof prefix, "%s/", dir);

  write_scratch_file(dir, "stdin.txt", q->stdin_bytes, q->stdin_len);
  write_scratch_file(dir, "main.iyi", q->source, q->source_len);

  char *const format_inner[] = {(char *)IYI, "tool", "format", "-", NULL};
  char *const check_inner[] = {(char *)IYI, "check",    "-f",
                               "json",      "main.iyi", NULL};
  char *const build_inner[] = {(char *)IYI, "build",      "-f",
                               "json",      "--no-color", "-o",
                               "prog",      "main.iyi",   NULL};
  char *const prog_inner[] = {(char *)"./prog", NULL};
  char *store_f[32], *store_c[32], *store_b[32], *store_p[32];

  int formatting = strcmp(q->mode, "format") == 0;
  int checking = strcmp(q->mode, "check") == 0;
  int running = strcmp(q->mode, "run") == 0;

  struct outcome c, r;
  memset(&r, 0, sizeof r);
  if (formatting) {
    run_child(confine(format_inner, store_f), make_env(home, tmpdir, cache, 1),
              dir, open_scratch_file(dir, "main.iyi"), q->wall_ms, &c);
  } else {
    run_child(confine(checking ? check_inner : build_inner,
                      checking ? store_c : store_b),
              make_env(home, tmpdir, cache, 1), dir,
              open_scratch_file(dir, "stdin.txt"), q->wall_ms, &c);
  }

  struct outcome *final = &c;
  const char *phase = "compile";
  long compile_ms = c.ms, run_ms = 0;
  int compiled_ok = c.exited && !c.timed_out && c.sig == 0 && c.code == 0;

  if (running && compiled_ok) {
    long left = q->wall_ms - c.ms;
    if (left <= 0) {
      buf_init(&r.out);
      buf_init(&r.err);
      r.exited = 0;
      r.code = 0;
      r.sig = SIGKILL;
      r.timed_out = 1;
      r.ms = 0;
    } else {
      run_child(confine(prog_inner, store_p), make_env(home, tmpdir, cache, 0),
                dir, open_scratch_file(dir, "stdin.txt"), left, &r);
    }
    final = &r;
    phase = "run";
    run_ms = r.ms;
  }

  strip_prefix_all(&final->out, prefix);
  strip_prefix_all(&final->err, prefix);

  int compile_phase = final == &c;
  int have_exit = final->exited && !final->timed_out && final->sig == 0;
  /* iyi prints -f json diagnostics on stdout for build and on stderr for check.
   */
  const struct buf *dsrc = is_whole_array(&c.out) ? &c.out : &c.err;
  int diagnostics = compile_phase && !formatting && c.exited && c.code != 0 &&
                    is_whole_array(dsrc);
  int formatted_present = formatting && have_exit;

  if (log_requests)
    fprintf(stderr,
            "runner-exec: mode=%s phase=%s exit=%d signal=%s timed_out=%d "
            "source_bytes=%zu compile_ms=%ld run_ms=%ld compile_rss_kib=%ld "
            "run_rss_kib=%ld\n",
            q->mode, phase, have_exit ? final->code : -1,
            final->sig ? sig_name(final->sig) : "none",
            final->timed_out ? 1 : 0, q->source_len, compile_ms, run_ms,
            c.max_rss_kib, final == &r ? r.max_rss_kib : 0L);
  fputs("{\"phase\":", out);
  json_bytes(out, phase, strlen(phase));
  fputs(",\"exit_code\":", out);
  if (have_exit)
    fprintf(out, "%d", final->code);
  else
    fputs("null", out);
  fputs(",\"signal\":", out);
  if (final->sig) {
    const char *name = sig_name(final->sig);
    json_bytes(out, name, strlen(name));
  } else {
    fputs("null", out);
  }
  fprintf(out, ",\"timed_out\":%s", final->timed_out ? "true" : "false");
  fputs(",\"stdout\":", out);
  json_bytes(out, final->out.data, final->out.len);
  fputs(",\"stderr\":", out);
  json_bytes(out, final->err.data, final->err.len);
  fprintf(out, ",\"stdout_truncated\":%s",
          final->out.truncated ? "true" : "false");
  fprintf(out, ",\"stderr_truncated\":%s",
          final->err.truncated ? "true" : "false");
  fputs(",\"diagnostics\":", out);
  if (diagnostics)
    write_whole_array(out, dsrc);
  else
    fputs("null", out);
  fputs(",\"formatted\":", out);
  if (formatted_present)
    json_bytes(out, c.out.data, c.out.len);
  else
    fputs("null", out);
  fprintf(out, ",\"compile_ms\":%ld,\"run_ms\":%ld", compile_ms, run_ms);
  fputs(",\"compiler\":", out);
  json_bytes(out, compiler_line, strlen(compiler_line));
  fputs("}\n", out);
  fflush(out);

  wipe_scratch(dir);
}

static int contains(const char *hay, const char *needle) {
  return strstr(hay, needle) != NULL;
}

/* The boot gate (section 3.3). Any failed check makes the instance refuse. */
static int selftest(void) {
  if (getuid() != 0) {
    fprintf(stderr, "selftest: supervisor must run as root\n");
    return 1;
  }
  if (getpwuid(SUBMIT_UID) == NULL) {
    fprintf(stderr, "selftest: uid %d does not exist\n", SUBMIT_UID);
    return 1;
  }
  if (access(IYI, X_OK) != 0 || access(NO_EGRESS, X_OK) != 0) {
    fprintf(stderr, "selftest: compiler or no-egress missing\n");
    return 1;
  }

  /* Writable-set probe as the submission uid, under the real filter. The only
   * writable directory must be its own scratch. */
  char dir[256];
  make_scratch(dir, sizeof dir);
  const char *script =
      "id -u; "
      "for d in / /etc /tmp /usr/local/bin /opt/iyi /opt/try /scratch; do "
      "  if (: > \"$d/.probe-$$\") 2>/dev/null; then echo \"WRITABLE $d\"; "
      "rm -f \"$d/.probe-$$\"; fi; "
      "done; "
      "grep -E '^(CapEff|NoNewPrivs|Seccomp):' /proc/self/status; "
      "echo SELFTEST-PROBE-DONE";
  char *const probe_inner[] = {(char *)"/bin/sh", (char *)"-c", (char *)script,
                               NULL};
  char *const probe_env[] = {(char *)"PATH=/usr/bin:/bin",
                             (char *)"LANG=C.UTF-8", NULL};
  char *store[32];
  struct outcome o;
  run_child(confine(probe_inner, store), probe_env, dir,
            open(dir, O_RDONLY | O_DIRECTORY), 5000, &o);
  wipe_scratch(dir);

  if (!o.exited || o.code != 0 || o.timed_out) {
    fprintf(stderr, "selftest: probe did not run (exit %d, timed_out %d)\n",
            o.code, o.timed_out);
    fprintf(stderr,
            "selftest: probe stdout:\n%s\nselftest: probe stderr:\n%s\n",
            o.out.data, o.err.data);
    return 1;
  }
  if (!contains(o.out.data, "20001\n") ||
      !contains(o.out.data, "SELFTEST-PROBE-DONE")) {
    fprintf(stderr, "selftest: probe did not run as uid 20001:\n%s\n",
            o.out.data);
    return 1;
  }
  if (contains(o.out.data, "WRITABLE")) {
    fprintf(stderr, "selftest: submission uid can write outside scratch:\n%s\n",
            o.out.data);
    return 1;
  }
  if (!contains(o.out.data, "CapEff:\t0000000000000000")) {
    fprintf(stderr, "selftest: submission uid holds capabilities:\n%s\n",
            o.out.data);
    return 1;
  }
  if (!contains(o.out.data, "NoNewPrivs:\t1")) {
    fprintf(stderr, "selftest: no_new_privs not set:\n%s\n", o.out.data);
    return 1;
  }
  if (!contains(o.out.data, "Seccomp:\t2")) {
    fprintf(stderr, "selftest: seccomp filter not installed:\n%s\n",
            o.out.data);
    return 1;
  }

  /* A real confined compile and run of a fixed program. */
  struct request q;
  memset(&q, 0, sizeof q);
  static char src[] = "puts \"selftest ok\"\n";
  static char empty[] = "";
  strcpy(q.mode, "run");
  q.wall_ms = MAX_WALL_MS;
  q.source = src;
  q.source_len = strlen(src);
  q.stdin_bytes = empty;
  q.stdin_len = 0;
  char *mem = NULL;
  size_t memlen = 0;
  FILE *f = open_memstream(&mem, &memlen);
  if (!f)
    fail("open_memstream");
  log_requests = 0;
  execute(&q, f);
  log_requests = 1;
  fclose(f);
  int ok = contains(mem, "\"phase\":\"run\"") &&
           contains(mem, "\"exit_code\":0") &&
           contains(mem, "\"stdout\":\"selftest ok\\n\"");
  if (!ok)
    fprintf(stderr, "selftest: confined compile and run failed:\n%s\n", mem);
  free(mem);
  return ok ? 0 : 1;
}

/* ---- HTTP front ------------------------------------------------------------
 */

static void send_all(int fd, const char *p, size_t n) {
  while (n > 0) {
    ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
    if (w < 0 && errno == EINTR)
      continue;
    if (w <= 0)
      return;
    p += w;
    n -= (size_t)w;
  }
}

static void respond(int fd, int code, const char *reason, const char *body,
                    size_t len) {
  char head[256];
  int h = snprintf(head, sizeof head,
                   "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
                   "Content-Length: %zu\r\nCache-Control: "
                   "no-store\r\nConnection: close\r\n\r\n",
                   code, reason, len);
  send_all(fd, head, (size_t)h);
  send_all(fd, body, len);
}

static void respond_error(int fd, int code, const char *reason,
                          const char *message) {
  char body[256];
  int n = snprintf(body, sizeof body, "{\"error\":\"%s\"}\n", message);
  respond(fd, code, reason, body, (size_t)n);
}

/* Reads until n bytes arrive or the peer stops. Returns the count read. */
static size_t read_full(int fd, char *p, size_t n) {
  size_t off = 0;
  while (off < n) {
    ssize_t r = recv(fd, p + off, n - off, 0);
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0)
      break;
    off += (size_t)r;
  }
  return off;
}

/* Minimal JSON reader for the request object: strings, numbers, booleans and
 * null at the top level. Nested objects and arrays are refused. */
struct jp {
  const char *p;
  const char *end;
};

static void jws(struct jp *j) {
  while (j->p < j->end &&
         (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
    j->p++;
}

static int hexval(int c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static void utf8_put(char *out, size_t *n, uint32_t cp) {
  if (cp < 0x80) {
    out[(*n)++] = (char)cp;
  } else if (cp < 0x800) {
    out[(*n)++] = (char)(0xC0 | (cp >> 6));
    out[(*n)++] = (char)(0x80 | (cp & 0x3F));
  } else if (cp < 0x10000) {
    out[(*n)++] = (char)(0xE0 | (cp >> 12));
    out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[(*n)++] = (char)(0x80 | (cp & 0x3F));
  } else {
    out[(*n)++] = (char)(0xF0 | (cp >> 18));
    out[(*n)++] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[(*n)++] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[(*n)++] = (char)(0x80 | (cp & 0x3F));
  }
}

static int read_hex4(struct jp *j, uint32_t *v) {
  if (j->end - j->p < 4)
    return -1;
  uint32_t cp = 0;
  for (int i = 0; i < 4; i++) {
    int h = hexval((unsigned char)j->p[i]);
    if (h < 0)
      return -1;
    cp = (cp << 4) | (uint32_t)h;
  }
  j->p += 4;
  *v = cp;
  return 0;
}

/* Decodes a JSON string into out (capacity cap). Returns 0 on success, -1 on
 * malformed input, -2 when the decoded value would exceed cap. */
static int jstring(struct jp *j, char *out, size_t cap, size_t *outlen) {
  if (j->p >= j->end || *j->p != '"')
    return -1;
  j->p++;
  size_t n = 0;
  while (j->p < j->end) {
    unsigned char c = (unsigned char)*j->p++;
    if (c == '"') {
      *outlen = n;
      return 0;
    }
    if (c < 0x20)
      return -1;
    if (c != '\\') {
      if (n + 1 > cap)
        return -2;
      out[n++] = (char)c;
      continue;
    }
    if (j->p >= j->end)
      return -1;
    uint32_t cp;
    switch (*j->p++) {
    case '"':
      cp = '"';
      break;
    case '\\':
      cp = '\\';
      break;
    case '/':
      cp = '/';
      break;
    case 'b':
      cp = '\b';
      break;
    case 'f':
      cp = '\f';
      break;
    case 'n':
      cp = '\n';
      break;
    case 'r':
      cp = '\r';
      break;
    case 't':
      cp = '\t';
      break;
    case 'u': {
      if (read_hex4(j, &cp) != 0)
        return -1;
      if (cp >= 0xD800 && cp <= 0xDBFF) {
        uint32_t lo;
        if (j->end - j->p < 2 || j->p[0] != '\\' || j->p[1] != 'u')
          return -1;
        j->p += 2;
        if (read_hex4(j, &lo) != 0 || lo < 0xDC00 || lo > 0xDFFF)
          return -1;
        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
      } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
        return -1;
      }
      break;
    }
    default:
      return -1;
    }
    if (n + 4 > cap)
      return -2;
    utf8_put(out, &n, cp);
  }
  return -1;
}

/* Skips a string, a number, true, false or null without decoding it. */
static int jskip_scalar(struct jp *j) {
  if (j->p >= j->end)
    return -1;
  if (*j->p == '"') {
    char scratch[8];
    size_t l;
    /* Decoding into a small buffer only checks the syntax; -2 means it was
     * valid but longer than the scratch buffer, which is fine for a skipped
     * key. */
    int rc = jstring(j, scratch, sizeof scratch, &l);
    return rc == -2 ? 0 : rc;
  }
  if (j->end - j->p >= 4 && strncmp(j->p, "true", 4) == 0) {
    j->p += 4;
    return 0;
  }
  if (j->end - j->p >= 5 && strncmp(j->p, "false", 5) == 0) {
    j->p += 5;
    return 0;
  }
  if (j->end - j->p >= 4 && strncmp(j->p, "null", 4) == 0) {
    j->p += 4;
    return 0;
  }
  if (*j->p == '-' || (*j->p >= '0' && *j->p <= '9')) {
    while (j->p < j->end &&
           (*j->p == '-' || *j->p == '+' || *j->p == '.' || *j->p == 'e' ||
            *j->p == 'E' || (*j->p >= '0' && *j->p <= '9')))
      j->p++;
    return 0;
  }
  return -1;
}

/* Parses the request object. Returns 0 on success, 400 for malformed JSON or
 * a missing source, 413 for a string over its limit. */
static int parse_body(const char *body, size_t len, struct request *q) {
  struct jp j = {body, body + len};
  int seen_source = 0;

  memset(q, 0, sizeof *q);
  strcpy(q->mode, "run");
  q->wall_ms = MAX_WALL_MS;
  q->source = malloc(MAX_SOURCE + 1);
  q->stdin_bytes = malloc(MAX_SOURCE + 1);
  if (!q->source || !q->stdin_bytes)
    return 400;

  jws(&j);
  if (j.p >= j.end || *j.p != '{')
    return 400;
  j.p++;
  jws(&j);
  if (j.p < j.end && *j.p == '}')
    return 400; /* no source */
  for (;;) {
    jws(&j);
    char key[32];
    size_t klen;
    if (jstring(&j, key, sizeof key, &klen) != 0)
      return 400;
    key[klen] = '\0';
    jws(&j);
    if (j.p >= j.end || *j.p != ':')
      return 400;
    j.p++;
    jws(&j);

    int rc = 0;
    if (strcmp(key, "source") == 0 || strcmp(key, "stdin") == 0 ||
        strcmp(key, "mode") == 0) {
      char *dst = strcmp(key, "source") == 0  ? q->source
                  : strcmp(key, "stdin") == 0 ? q->stdin_bytes
                                              : q->mode;
      size_t cap = strcmp(key, "mode") == 0 ? sizeof q->mode - 1 : MAX_SOURCE;
      size_t vlen = 0;
      rc = jstring(&j, dst, cap, &vlen);
      if (rc == -2)
        return 413;
      if (rc != 0)
        return 400;
      dst[vlen] = '\0';
      if (strcmp(key, "source") == 0) {
        q->source_len = vlen;
        seen_source = 1;
      } else if (strcmp(key, "stdin") == 0) {
        q->stdin_len = vlen;
      }
      if (strcmp(key, "mode") == 0)
        q->mode[vlen] = '\0';
    } else if (strcmp(key, "wall_ms") == 0) {
      char *end = NULL;
      long v = strtol(j.p, &end, 10);
      if (end == j.p || end > j.end)
        return 400;
      j.p = end;
      q->wall_ms = v;
    } else if (jskip_scalar(&j) != 0) {
      return 400;
    }

    jws(&j);
    if (j.p < j.end && *j.p == ',') {
      j.p++;
      continue;
    }
    if (j.p < j.end && *j.p == '}') {
      j.p++;
      break;
    }
    return 400;
  }
  jws(&j);
  if (j.p != j.end || !seen_source)
    return 400;
  if (strcmp(q->mode, "run") != 0 && strcmp(q->mode, "check") != 0 &&
      strcmp(q->mode, "format") != 0)
    return 400;
  if (q->wall_ms < 1)
    q->wall_ms = 1;
  if (q->wall_ms > MAX_WALL_MS)
    q->wall_ms = MAX_WALL_MS;
  return 0;
}

/* Handles one connection: one request, one response. */
static void handle(int fd) {
  static char head[MAX_HEADERS + 1];
  size_t hlen = 0;
  char *body_start = NULL;
  for (;;) {
    if (hlen >= MAX_HEADERS) {
      respond_error(fd, 431, "Request Header Fields Too Large",
                    "headers too large");
      return;
    }
    ssize_t r = recv(fd, head + hlen, MAX_HEADERS - hlen, 0);
    if (r < 0 && errno == EINTR)
      continue;
    if (r <= 0)
      return;
    hlen += (size_t)r;
    head[hlen] = '\0';
    char *end = strstr(head, "\r\n\r\n");
    if (end) {
      body_start = end + 4;
      break;
    }
  }

  char method[16] = "", path[64] = "";
  if (sscanf(head, "%15s %63s", method, path) != 2) {
    respond_error(fd, 400, "Bad Request", "malformed request line");
    return;
  }

  long clen = 0;
  for (const char *h = strstr(head, "\r\n"); h && *h;) {
    h += 2;
    if (strncasecmp(h, "Content-Length:", 15) == 0)
      clen = strtol(h + 15, NULL, 10);
    h = strstr(h, "\r\n");
  }

  if (strcmp(path, "/health") == 0) {
    if (strcmp(method, "GET") != 0) {
      respond_error(fd, 405, "Method Not Allowed", "use GET");
      return;
    }
    if (unsafe_mode) {
      static const char unsafe[] =
          "{\"status\":\"unsafe\",\"confined\":false}\n";
      respond(fd, 503, "Service Unavailable", unsafe, sizeof unsafe - 1);
      return;
    }
    if (!ready) {
      respond_error(fd, 503, "Service Unavailable",
                    "boot self-test has not passed");
      return;
    }
    static const char ok[] =
        "{\"status\":\"ok\",\"version\":\"0.22.0\",\"confined\":true}\n";
    respond(fd, 200, "OK", ok, sizeof ok - 1);
    return;
  }

  if (strcmp(path, "/execute") != 0) {
    respond_error(fd, 404, "Not Found", "not found");
    return;
  }
  if (strcmp(method, "POST") != 0) {
    respond_error(fd, 405, "Method Not Allowed", "use POST");
    return;
  }
  if (!ready) {
    respond_error(fd, 503, "Service Unavailable",
                  "boot self-test has not passed");
    return;
  }
  if (clen <= 0 || clen > (long)MAX_BODY) {
    respond_error(fd, 413, "Payload Too Large", "body size out of range");
    return;
  }

  size_t have = (size_t)(hlen - (size_t)(body_start - head));
  if (have > (size_t)clen)
    have = (size_t)clen;
  char *body = malloc((size_t)clen + 1);
  if (!body)
    fail("malloc body");
  memcpy(body, body_start, have);
  size_t rest = read_full(fd, body + have, (size_t)clen - have);
  if (have + rest != (size_t)clen) {
    free(body);
    respond_error(fd, 400, "Bad Request", "body shorter than Content-Length");
    return;
  }

  struct request q;
  int prc = parse_body(body, (size_t)clen, &q);
  free(body);
  if (prc == 413) {
    respond_error(fd, 413, "Payload Too Large", "source or stdin too large");
    return;
  }
  if (prc != 0) {
    respond_error(fd, 400, "Bad Request", "invalid request body");
    return;
  }

  char *mem = NULL;
  size_t memlen = 0;
  FILE *f = open_memstream(&mem, &memlen);
  if (!f)
    fail("open_memstream");
  execute(&q, f);
  fclose(f);
  respond(fd, 200, "OK", mem, memlen);
  free(mem);
  free(q.source);
  free(q.stdin_bytes);
}

static int serve(void) {
  const char *ps = getenv("PORT");
  int port = ps ? atoi(ps) : DEFAULT_PORT;
  if (port <= 0 || port > 65535)
    port = DEFAULT_PORT;

  if (unsafe_mode) {
    fprintf(stderr,
            "runner-exec: ALLOW_UNSAFE=true, submissions are NOT confined\n");
  } else if (selftest() != 0) {
    fprintf(stderr, "runner-exec: refusing to serve, boot self-test failed\n");
    return 1;
  }

  int ls = socket(AF_INET, SOCK_STREAM, 0);
  if (ls < 0)
    fail("socket");
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  struct sockaddr_in a;
  memset(&a, 0, sizeof a);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_ANY);
  a.sin_port = htons((uint16_t)port);
  if (bind(ls, (struct sockaddr *)&a, sizeof a) != 0)
    fail("bind");
  if (listen(ls, 16) != 0)
    fail("listen");

  ready = 1; /* unsafe mode answers /health 503 itself; /execute still runs */
  fprintf(stderr, "runner-exec: listening on %d (%s, %s)\n", port,
          unsafe_mode ? "UNSAFE" : "confined", compiler_line);

  for (;;) {
    int cfd = accept(ls, NULL, NULL);
    if (cfd < 0) {
      if (errno == EINTR)
        continue;
      fail("accept");
    }
    fcntl(cfd, F_SETFD, FD_CLOEXEC);
    handle(cfd);
    close(cfd);
  }
}

int main(int argc, char **argv) {
  if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0)
    fail("subreaper");
  signal(SIGPIPE, SIG_IGN);
  unsafe_mode = getenv("ALLOW_UNSAFE") != NULL &&
                strcmp(getenv("ALLOW_UNSAFE"), "true") == 0;
  load_compiler_line();

  if (argc == 2 && strcmp(argv[1], "selftest") == 0)
    return selftest();
  if (argc == 1)
    return serve();
  fprintf(stderr, "usage: runner-exec [selftest]\n");
  return 2;
}
