/* Copyright 2026 iyilang contributors. Licensed under the Apache License,
 * Version 2.0.
 *
 * runner-exec: the supervisor of the iyi try runner.
 *
 * It runs as root and serves two endpoints:
 *   GET  /health   200 {"status":"ok",...} only after the boot self-test
 *                  passed. 503 otherwise.
 *   POST /execute  one submission, JSON in, JSON out (contract C-R).
 *
 * Per submission it creates a fresh scratch directory owned by uid 20001 and
 * writes the source there before any uid-20001 process exists. Stdin never
 * lives in the scratch tree. Each child gets its own sealed memfd, opened by
 * root before the child that reads it starts, so no learner code can replace
 * it by name. The compiler and the program run as uid 20001 under extra-deny
 * and no-egress (seccomp, no_new_privs, proven in-process before exec). Both
 * output streams are captured with caps. One wall clock spans compile and run.
 * While a child runs, a watchdog samples the instance budget (section 3.3),
 * including its scratch tree and backing filesystem growth, and kills it when
 * a limit is exceeded. Sampling is not a hard filesystem quota. After each
 * child, root kills every uid-20001 task and confirms none is left. The
 * scratch tree is removed by descriptor-relative calls. When a tree cannot be
 * removed the instance exits after it has answered, so Cloud Run replaces it.
 *
 * ALLOW_UNSAFE=true, spelled exactly, is the only opt-out. It runs everything
 * as the server's own uid with no filter and passes the server's environment
 * through, so the confinement proof can show what confinement stops. It binds
 * 127.0.0.1 only, and /health answers 503 in that mode. It is for the negative
 * control and local development only.
 *
 * Requests are handled one at a time. The platform queue holds the rest
 * (Cloud Run concurrency 1).
 *
 * `runner-exec selftest` runs the boot gate the server runs before it listens:
 * uid, filter and scratch checks, a writable-set walk as uid 20001, and a real
 * confined compile and run. It exits 0 only when all of them hold.
 *
 * `runner-exec tree <dir>` compiles and runs the main.iyi already in <dir>
 * under the same filter, limits, timer and reaper as /execute, and prints the
 * answer as JSON. The compile-time mechanism tests need it, because they use
 * more than one file. It is never reached over HTTP.
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <linux/magic.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/vfs.h>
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
#define SUPERVISOR_NOFILE 16384
#define POLL_SLICE_MS 20
#define WATCH_MS 20
#define EXIT_GRACE_MS 200
#define REAP_PASSES 2000

/* Instance budget (section 3.3). A child that exceeds one is killed. Its answer
 * has signal SIGKILL and a note in stderr that names the budget. */
#define BUDGET_TASKS 256L
/* Charged memory of the whole instance, as its cgroup counts it: anonymous
 * pages, file cache and tmpfs, each once however many processes touched them.
 * It includes the small supervisor and memory freed but not yet released. That
 * is conservative against the 2 GiB platform limit, and it replaces the sum of
 * per-process resident sets, which counted copy-on-write pages once per
 * process. */
#define BUDGET_MEMORY_BYTES (1152ULL << 20)
/* Recheck charged memory while the instance is refusing new executions. */
#define MEMORY_RECHECK_MS 1000
/* Gen1 retained a 250 MiB charge for at least 8 seconds in the observed
 * sample. Allow 60 seconds before replacing an instance that cannot recover. */
#define MEMORY_PRESSURE_MAX_MS 60000L
#define BUSY_DRAIN_MS 250L
#define BUDGET_SCRATCH_BYTES (256ULL << 20)
#define BUDGET_SCRATCH_INODES 8192ULL

enum overrun {
  OVER_NONE = 0,
  OVER_TASKS,
  OVER_MEMORY,
  OVER_SCRATCH_BYTES,
  OVER_SCRATCH_INODES,
  OVER_UNREADABLE
};

extern char **environ;

struct buf {
  char *data; /* OUT_CAP + 1 bytes, always NUL terminated once allocated */
  size_t len;
  int truncated;
};

struct outcome {
  int exited;       /* the child was reaped with a status */
  int code;         /* exit status when it exited normally */
  int sig;          /* terminating signal, 0 when none */
  int timed_out;    /* the wall clock expired before the child finished */
  int overrun;      /* an instance budget was exceeded (enum overrun) */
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
/* Set when a scratch tree could not be removed. The instance then exits after
 * it has answered, so the next visitor never runs next to a leftover. */
static int wipe_failed = 0;
static int reap_failed =
    0; /* set when the submission census is not proven empty */

static void fail(const char *what) {
  fprintf(stderr, "runner-exec: %s: %s\n", what, strerror(errno));
  exit(2);
}

static long now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

static int buf_init(struct buf *b) {
  b->len = 0;
  b->truncated = 0;
  b->data = malloc(OUT_CAP + 1);
  if (!b->data)
    return -1;
  b->data[0] = '\0';
  return 0;
}

static void buf_free(struct buf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->truncated = 0;
}

static void outcome_free(struct outcome *o) {
  buf_free(&o->out);
  buf_free(&o->err);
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

/* The submission tasks found by one scan of /proc. A census is empty only when
 * every entry was read or confirmed gone. broken is set by an entry that could
 * not be read or signalled, and by a failure to iterate /proc: such a scan says
 * nothing about the tasks it missed. */
struct census {
  long tasks;   /* threads and processes of SUBMIT_UID */
  long rss_kib; /* VmRSS of those tasks: diagnostic only, it double-counts
                   shared pages */
  int broken;
};

/* An open descriptor to this container's cgroup memory counter. */
static int memory_usage_fd = -1;
static int memory_diagnostic_remaining = 0;

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434 /* Linux 5.3 */
#endif
#ifndef SYS_pidfd_send_signal
#define SYS_pidfd_send_signal 424 /* Linux 5.1 */
#endif

static void close_fd(int fd) {
  if (fd >= 0)
    close(fd);
}

static int probe_wait_readable(int fd) {
  struct pollfd p = {fd, POLLIN, 0};
  int rc;
  do {
    rc = poll(&p, 1, 5000);
  } while (rc < 0 && errno == EINTR);
  if (rc <= 0 || !(p.revents & POLLIN)) {
    if (rc == 0)
      errno = ETIMEDOUT;
    else if (rc > 0)
      errno = EIO;
    return -1;
  }
  return 0;
}

/* Before readiness, prove that the supervisor can open and signal an actual
 * child running as the submission uid. On failure, closing the release pipe
 * lets the controlled child exit without signalling a numeric PID. */
static int pidfd_reaper_probe(uid_t uid, gid_t gid) {
  int ready_pipe[2] = {-1, -1}, release_pipe[2] = {-1, -1};
  int pfd = -1, result = -1, status = 0;
  pid_t child = -1;
  if (pipe2(ready_pipe, O_CLOEXEC) != 0 || pipe2(release_pipe, O_CLOEXEC) != 0)
    goto done;
  child = fork();
  if (child < 0)
    goto done;
  if (child == 0) {
    close_fd(ready_pipe[0]);
    close_fd(release_pipe[1]);
    if (geteuid() == 0) {
      if (setgroups(0, NULL) != 0 || setgid(gid) != 0 || setuid(uid) != 0)
        _exit(125);
    } else if (getuid() != uid || getgid() != gid) {
      _exit(125);
    }
    char byte = 'R';
    ssize_t n;
    do {
      n = write(ready_pipe[1], &byte, 1);
    } while (n < 0 && errno == EINTR);
    if (n != 1)
      _exit(125);
    close_fd(ready_pipe[1]);
    do {
      n = read(release_pipe[0], &byte, 1);
    } while (n < 0 && errno == EINTR);
    _exit(n == 0 ? 0 : 125);
  }
  close_fd(ready_pipe[1]);
  ready_pipe[1] = -1;
  close_fd(release_pipe[0]);
  release_pipe[0] = -1;
  if (probe_wait_readable(ready_pipe[0]) != 0)
    goto done;
  char byte;
  if (read(ready_pipe[0], &byte, 1) != 1 || byte != 'R') {
    errno = EIO;
    goto done;
  }
  pfd = (int)syscall(SYS_pidfd_open, child, 0L);
  if (pfd < 0 || syscall(SYS_pidfd_send_signal, pfd, SIGKILL, 0L, 0) != 0 ||
      probe_wait_readable(pfd) != 0)
    goto done;
  pid_t waited;
  do {
    waited = waitpid(child, &status, 0);
  } while (waited < 0 && errno == EINTR);
  if (waited != child || !WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
    errno = EIO;
    goto done;
  }
  child = -1;
  result = 0;

done: {
  int saved = errno;
  close_fd(pfd);
  close_fd(ready_pipe[0]);
  close_fd(ready_pipe[1]);
  close_fd(release_pipe[0]);
  close_fd(release_pipe[1]);
  if (child > 0)
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR)
      ;
  errno = saved;
  return result;
}
}

/* Optional diagnostics only: this is never used to decide the budget. */
static long diagnostic_pss_kib(int proc_fd, int *error) {
  *error = 0;
  int fd = openat(proc_fd, "smaps_rollup", O_RDONLY | O_CLOEXEC);
  if (fd < 0) {
    *error = errno;
    return -1;
  }
  FILE *f = fdopen(fd, "r");
  if (!f) {
    *error = errno;
    close(fd);
    return -1;
  }
  char line[256];
  long pss = -1;
  while (fgets(line, sizeof line, f)) {
    if (strncmp(line, "Pss:", 4) == 0) {
      pss = strtol(line + 4, NULL, 10);
      break;
    }
  }
  if (ferror(f))
    *error = EIO;
  else if (pss < 0)
    *error = ENODATA;
  fclose(f);
  return *error ? -1 : pss;
}

/* A pidfd identifies the same process even after its numeric PID is reused.
 * Open it before /proc/PID, then poll it: if the original process has exited,
 * do not use the proc entry. A signal always goes through that pidfd. Missing
 * or denied pidfd operations break the census rather than falling back to
 * kill(PID). */
static void census_entry(const char *proc, long pid, int kill_them,
                         struct census *c) {
  int pfd = -1;
  if (strcmp(proc, "/proc") == 0) {
    pfd = (int)syscall(SYS_pidfd_open, (pid_t)pid, 0L);
    if (pfd < 0) {
      if (errno != ESRCH)
        c->broken = 1;
      return;
    }
  }
  char dir[128];
  snprintf(dir, sizeof dir, "%s/%ld", proc, pid);
  int pd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (pd < 0) {
    if (errno != ENOENT)
      c->broken = 1;
    close_fd(pfd);
    return;
  }
  if (pfd >= 0) {
    /* Readable once the process has exited. A signal 0 probe needs permission
     * over a process of another uid, and root-owned processes refuse it. */
    struct pollfd pw = {pfd, POLLIN, 0};
    int pr;
    do {
      pr = poll(&pw, 1, 0);
    } while (pr < 0 && errno == EINTR);
    if (pr != 0) {
      if (pr < 0 || (pw.revents & (POLLERR | POLLNVAL)) ||
          !(pw.revents & (POLLIN | POLLHUP)))
        c->broken = 1;
      close_fd(pd);
      close_fd(pfd);
      return;
    }
  }
  int sf = openat(pd, "status", O_RDONLY | O_CLOEXEC);
  if (sf < 0) {
    if (errno != ENOENT) /* census:status */
      c->broken = 1;
    close_fd(pd);
    close_fd(pfd);
    return;
  }
  FILE *f = fdopen(sf, "r");
  if (!f) {
    close(sf);
    c->broken = 1;
    close_fd(pd);
    close_fd(pfd);
    return;
  }
  char line[256];
  long uid = -1, threads = -1, kib = 0, parent_pid = -1;
  int have_uid = 0, have_threads = 0;
  while (fgets(line, sizeof line, f)) {
    if (strncmp(line, "Uid:", 4) == 0) {
      uid = strtol(line + 4, NULL, 10);
      have_uid = 1;
    } else if (strncmp(line, "Threads:", 8) == 0) {
      threads = strtol(line + 8, NULL, 10);
      have_threads = 1;
    } else if (strncmp(line, "VmRSS:", 6) == 0) {
      kib = strtol(line + 6, NULL, 10);
    } else if (memory_diagnostic_remaining && strncmp(line, "PPid:", 5) == 0) {
      parent_pid = strtol(line + 5, NULL, 10);
    }
  }
  int bad = ferror(f) || !have_uid || !have_threads;
  fclose(f);
  if (bad) {
    c->broken = 1;
  } else if (uid == SUBMIT_UID) {
    c->tasks += threads; /* census:threads */
    c->rss_kib += kib;
    if (memory_diagnostic_remaining > 0) {
      memory_diagnostic_remaining--;
      int pss_error = 0;
      long pss = diagnostic_pss_kib(pd, &pss_error);
      fprintf(stderr,
              "runner-exec: memory process pid=%ld ppid=%ld threads=%ld "
              "rss_kib=%ld pss_kib=%ld pss_errno=%d\n",
              pid, parent_pid, threads, kib, pss, pss_error);
    }
    if (kill_them) {
      int rc = pfd < 0
                   ? -1
                   : (int)syscall(SYS_pidfd_send_signal, pfd, SIGKILL, 0L, 0);
      if (pfd < 0 || (rc != 0 && errno != ESRCH))
        c->broken = 1;
    }
  }
  close_fd(pd);
  close_fd(pfd);
}

/* One scan of /proc. An entry that vanishes during the scan is gone, not an
 * error. Any other failure, including an iteration error, marks the scan
 * broken. Process 1 and this process are never counted. */
static struct census scan_census(const char *proc, int kill_them) {
  struct census c;
  memset(&c, 0, sizeof c);
  DIR *d = opendir(proc);
  if (!d) {
    c.broken = 1;
    return c;
  }
  long self = (long)getpid();
  for (;;) {
    errno = 0;
    struct dirent *e = readdir(d);
    if (!e) {
      if (errno != 0)
        c.broken = 1;
      break;
    }
    if (e->d_name[0] < '1' || e->d_name[0] > '9')
      continue;
    char *end = NULL;
    long pid = strtol(e->d_name, &end, 10);
    if (*end != '\0' || pid <= 1 || pid == self)
      continue;
    census_entry(proc, pid, kill_them, &c);
  }
  closedir(d);
  return c;
}

/* Find the memory cgroup containing the supervisor. The visible cgroup root
 * must be exactly our group, not an ancestor or a subtree: otherwise its
 * counter may include unrelated work or omit part of this container. */
static int csv_has(const char *list, const char *name) {
  size_t n = strlen(name);
  while (*list) {
    const char *end = strchr(list, ',');
    size_t len = end ? (size_t)(end - list) : strlen(list);
    if (len == n && memcmp(list, name, n) == 0)
      return 1;
    if (!end)
      break;
    list = end + 1;
  }
  return 0;
}

static int cgroup_location(FILE *membership, FILE *mounts, char *location,
                           size_t location_cap, int *version) {
  char line[8192], group[PATH_MAX] = "";
  int v1 = 0, v2 = 0;
  while (fgets(line, sizeof line, membership)) {
    if (!strchr(line, '\n') && !feof(membership))
      goto bad;
    char *first = strchr(line, ':');
    char *second = first ? strchr(first + 1, ':') : NULL;
    if (!first || !second)
      goto bad;
    *first = *second = '\0';
    char *path = second + 1;
    path[strcspn(path, "\r\n")] = '\0';
    int is_v1 = csv_has(first + 1, "memory");
    int is_v2 = strcmp(line, "0") == 0 && first[1] == '\0';
    if (!is_v1 && !is_v2)
      continue;
    if ((is_v1 && v1++) || (is_v2 && v2++) || path[0] != '/' ||
        strchr(path, '\\') || strlen(path) >= sizeof group)
      goto bad;
    /* A v1 memory controller takes precedence on a hybrid hierarchy. */
    if (is_v1 || !v1)
      strcpy(group, path);
  }
  if (ferror(membership) || (!v1 && !v2))
    goto bad;
  *version = v1 ? 1 : 2;

  int found = 0;
  while (fgets(line, sizeof line, mounts)) {
    if (!strchr(line, '\n') && !feof(mounts))
      goto bad;
    char *separator = strstr(line, " - ");
    if (!separator)
      goto bad;
    char type[32], source[256], options[1024];
    if (sscanf(separator + 3, "%31s %255s %1023s", type, source, options) != 3)
      goto bad;
    if ((*version == 1 &&
         (strcmp(type, "cgroup") != 0 || !csv_has(options, "memory"))) ||
        (*version == 2 && strcmp(type, "cgroup2") != 0))
      continue;
    unsigned int id, parent;
    char device[32], root[4096], point[4096];
    if (sscanf(line, "%u %u %31s %4095s %4095s", &id, &parent, device, root,
               point) != 5)
      goto bad;
    if (strcmp(root, group) != 0)
      continue;
    if (found++ || point[0] != '/' || strchr(point, '\\') ||
        strlen(point) >= location_cap)
      goto bad;
    strcpy(location, point);
  }
  if (ferror(mounts) || found != 1)
    goto bad;
  return 0;
bad:
  errno = EINVAL;
  return -1;
}

static int cgroup_control_locked(int dirfd, const char *name, int required,
                                 uid_t owner) {
  struct stat st;
  if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0)
    return !required && errno == ENOENT ? 0 : -1;
  if (!S_ISREG(st.st_mode) || st.st_uid != owner || (st.st_mode & 022)) {
    errno = EPERM;
    return -1;
  }
  return 0;
}

/* The learner must not be able to move into another cgroup. A child cgroup
 * would also make v1 hierarchy settings relevant, so refuse one rather than
 * guessing whether the parent's counter includes it. */
static int cgroup_directory_locked(int dirfd, int version, uid_t owner) {
  struct stat st;
  if (fstat(dirfd, &st) != 0)
    return -1;
  if (!S_ISDIR(st.st_mode) || st.st_uid != owner || (st.st_mode & 022) ||
      cgroup_control_locked(dirfd, "cgroup.procs", 1, owner) != 0 ||
      cgroup_control_locked(dirfd, version == 1 ? "tasks" : "cgroup.threads",
                            version == 1, owner) != 0) {
    errno = EPERM;
    return -1;
  }
  int copy = openat(dirfd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  DIR *dir = copy >= 0 ? fdopendir(copy) : NULL;
  if (!dir) {
    if (copy >= 0)
      close(copy);
    return -1;
  }
  int rc = 0;
  struct dirent *entry;
  errno = 0;
  while ((entry = readdir(dir))) {
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
      continue;
    if (fstatat(dirfd, entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
        S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) {
      rc = -1;
      break;
    }
    errno = 0;
  }
  if (errno)
    rc = -1;
  int saved = errno;
  closedir(dir);
  if (rc) {
    errno = saved ? saved : EPERM;
    return -1;
  }
  return 0;
}

static int cgroup_filesystem_valid(int dirfd, int version) {
  struct statfs fs;
  if (fstatfs(dirfd, &fs) != 0)
    return -1;
  if ((unsigned long)fs.f_type != (unsigned long)(version == 1
                                                      ? CGROUP_SUPER_MAGIC
                                                      : CGROUP2_SUPER_MAGIC)) {
    errno = ENODEV;
    return -1;
  }
  return 0;
}

/* An absolute cgroup charge includes anonymous memory, charged file cache and
 * tmpfs once each. In particular, forked mappings are not summed per process.
 * It also conservatively includes the supervisor and retained cached pages. */
static int memory_source_init(void) {
  FILE *membership = fopen("/proc/self/cgroup", "r");
  FILE *mounts = fopen("/proc/self/mountinfo", "r");
  char location[PATH_MAX];
  int version = 0;
  if (!membership || !mounts ||
      cgroup_location(membership, mounts, location, sizeof location,
                      &version)) {
    int saved = errno;
    if (membership)
      fclose(membership);
    if (mounts)
      fclose(mounts);
    errno = saved;
    return -1;
  }
  fclose(membership);
  fclose(mounts);
  int dirfd = open(location, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
  if (dirfd < 0)
    return -1;
  int fd = -1;
  if (cgroup_filesystem_valid(dirfd, version) != 0 ||
      cgroup_directory_locked(dirfd, version, 0) != 0 ||
      cgroup_control_locked(
          dirfd, version == 1 ? "memory.usage_in_bytes" : "memory.current", 1,
          0) != 0)
    goto out;
  fd = openat(dirfd, version == 1 ? "memory.usage_in_bytes" : "memory.current",
              O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
out: {
  int saved = errno;
  close(dirfd);
  errno = saved;
}
  if (fd < 0)
    return -1;
  memory_usage_fd = fd;
  return 0;
}

static int memory_usage(uint64_t *bytes) {
  char text[64];
  if (memory_usage_fd < 0) {
    errno = EBADF;
    return -1;
  }
  if (lseek(memory_usage_fd, 0, SEEK_SET) < 0)
    return -1;
  ssize_t n;
  do {
    n = read(memory_usage_fd, text, sizeof text - 1);
  } while (n < 0 && errno == EINTR);
  if (n <= 0 || (size_t)n == sizeof text - 1) {
    errno = EIO;
    return -1;
  }
  text[n] = '\0';
  if (text[0] < '0' || text[0] > '9') {
    errno = EINVAL;
    return -1;
  }
  char *end;
  errno = 0;
  unsigned long long value = strtoull(text, &end, 10);
  if (errno || (*end != '\0' && strcmp(end, "\n") != 0)) {
    errno = EINVAL;
    return -1;
  }
  *bytes = value;
  return 0;
}

static int memory_verdict(const struct census *c, uint64_t memory_bytes) {
  if (c->broken)
    return OVER_UNREADABLE;
  if (c->tasks > BUDGET_TASKS)
    return OVER_TASKS;
  if (memory_bytes > BUDGET_MEMORY_BYTES) /* census:memory */
    return OVER_MEMORY;
  return OVER_NONE;
}

/* Writes all of buf to fd, retrying short writes and EINTR. */
static int write_all(int fd, const char *buf, size_t len) {
  while (len > 0) {
    ssize_t n = write(fd, buf, len);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return -1;
    buf += n;
    len -= (size_t)n;
  }
  return 0;
}

static int grew_at_least(uint64_t before, uint64_t after, uint64_t want) {
  return after >= before && after - before >= want;
}

/* Proves the counter sees each way a learner can hold memory: anonymous pages,
 * a file in the scratch tree, and a memfd. Every step keeps its memory until
 * the proof ends, so pages freed by an earlier step cannot be reused to hide a
 * step that was not charged. A kernel without memfd_create gives the learner no
 * memfd either. Any other failure means the counter cannot bound the learner.
 */
static int memory_accounting_proof(const char *dir) {
  enum { STEP = 32 << 20, FLOOR = STEP - STEP / 8 };
  static char chunk[1 << 20];
  char path[512];
  char *block = NULL;
  int file = -1, mfd = -1, created = 0, ok = 0;
  uint64_t before = 0, after = 0;

  memset(chunk, 0x5a, sizeof chunk);
  if (snprintf(path, sizeof path, "%s/memory-proof", dir) >= (int)sizeof path) {
    errno = ENAMETOOLONG;
    return -1;
  }
  do {
    if (memory_usage(&before) != 0)
      break;
    block = malloc(STEP);
    if (!block)
      break;
    memset(block, 0x5a, STEP);
    if (memory_usage(&after) != 0 || !grew_at_least(before, after, FLOOR)) {
      errno = EIO;
      break;
    }

    file = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (file < 0)
      break;
    created = 1;
    int wrote = memory_usage(&before) == 0;
    for (size_t done = 0; wrote && done < (size_t)STEP; done += sizeof chunk)
      wrote = write_all(file, chunk, sizeof chunk) == 0;
    if (!wrote || memory_usage(&after) != 0 ||
        !grew_at_least(before, after, FLOOR)) {
      errno = EIO;
      break;
    }

    mfd = memfd_create("runner-memory-proof", MFD_CLOEXEC);
    if (mfd < 0 && errno == ENOSYS) {
      ok = 1;
      break;
    }
    if (mfd < 0)
      break;
    wrote = memory_usage(&before) == 0;
    for (size_t done = 0; wrote && done < (size_t)STEP; done += sizeof chunk)
      wrote = write_all(mfd, chunk, sizeof chunk) == 0;
    if (!wrote || memory_usage(&after) != 0 ||
        !grew_at_least(before, after, FLOOR)) {
      errno = EIO;
      break;
    }
    ok = 1;
  } while (0);

  int saved = errno;
  free(block);
  if (mfd >= 0)
    close(mfd);
  if (file >= 0)
    close(file);
  if (created)
    unlink(path);
  errno = saved;
  return ok ? 0 : -1;
}

/* Keep the listener available during a temporary high charge. Replace the
 * instance if every observed sample stays high for the recovery ceiling. */
static int memory_pressure = 0;
static long memory_pressure_since = 0;
static int sample_memory_pressure(void) {
  if (unsafe_mode)
    return 0;
  /* Once the ceiling has been reached, an answer in flight must not undo the
   * replacement decision if the counter falls before the connection closes. */
  if (memory_pressure == 2)
    return 2;
  uint64_t bytes = 0;
  if (memory_usage(&bytes) != 0) {
    reap_failed = 1;
    return -1;
  }
  if (bytes <= BUDGET_MEMORY_BYTES) {
    memory_pressure = 0;
    return 0;
  }
  long now = now_ms();
  if (!memory_pressure)
    memory_pressure_since = now;
  memory_pressure = 1;
  if (now - memory_pressure_since >= MEMORY_PRESSURE_MAX_MS) {
    memory_pressure = 2;
    return 2;
  }
  return 1;
}

struct scratch_baseline {
  unsigned long long bytes;
  unsigned long long inodes;
};

static int budget_verdict(const struct census *c, const char *dir,
                          const struct scratch_baseline *baseline);

/* Kills every submission task and waits until one full scan finds none. The
 * census is empty only when every entry was read. Anything it could not read,
 * and any task that survives REAP_PASSES, sets reap_failed: the request is
 * answered, then serve() exits so the instance is replaced. The watchdog's
 * verdict is taken on every pass, so a task that outlives its child is still
 * budgeted, and the first breach is recorded on the outcome. */
static int reap_submissions(struct outcome *o, const char *dir,
                            const struct scratch_baseline *baseline) {
  if (unsafe_mode)
    return 0;
  long most = 0;
  for (int pass = 0; pass < REAP_PASSES; pass++) {
    struct census c = scan_census("/proc", 1);
    if (c.broken) {
      reap_failed = 1;
      fprintf(stderr, "runner-exec: submission census could not be read\n");
      return -1;
    }
    if (c.tasks > most)
      most = c.tasks;
    if (o && o->overrun == OVER_NONE) {
      int why = budget_verdict(&c, dir, baseline);
      if (why != OVER_NONE)
        o->overrun = why;
    }
    while (waitpid(-1, NULL, WNOHANG) > 0)
      ;
    if (c.tasks == 0) {
      if (most > 0)
        fprintf(stderr, "runner-exec: reaped up to %ld submission task(s)\n",
                most);
      return 0;
    }
    struct timespec ts = {0, 2000000};
    nanosleep(&ts, NULL);
  }
  reap_failed = 1;
  fprintf(stderr, "runner-exec: submission tasks survived the reaper\n");
  return -1;
}

/* Returns 0 when every limit was applied. A failure is reported to the parent
 * before the child execs, so no learner code runs without its limits. */
static int set_limits(void) {
  struct rlimit r;
  r.rlim_cur = r.rlim_max = LIMIT_CPU_S;
  if (setrlimit(RLIMIT_CPU, &r) != 0)
    return -1;
  r.rlim_cur = r.rlim_max = LIMIT_AS;
  if (setrlimit(RLIMIT_AS, &r) != 0)
    return -1;
  r.rlim_cur = r.rlim_max = LIMIT_NPROC;
  if (setrlimit(RLIMIT_NPROC, &r) != 0)
    return -1;
  r.rlim_cur = r.rlim_max = LIMIT_FSIZE;
  if (setrlimit(RLIMIT_FSIZE, &r) != 0)
    return -1;
  r.rlim_cur = r.rlim_max = LIMIT_NOFILE;
  return setrlimit(RLIMIT_NOFILE, &r);
}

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

static const char *overrun_text(int why) {
  switch (why) {
  case OVER_TASKS:
    return "tasks";
  case OVER_MEMORY:
    return "memory";
  case OVER_SCRATCH_BYTES:
    return "scratch bytes";
  case OVER_SCRATCH_INODES:
    return "scratch entries";
  default:
    return "budget unreadable";
  }
}

/* Used space on the run's backing filesystem. On a shared filesystem this is
 * only a coarse cross-check: other writers can change the same counters. */
static int filesystem_usage(const char *dir, struct scratch_baseline *usage) {
  struct statvfs sv;
  if (statvfs(dir, &sv) != 0)
    return -1;
  unsigned long long size = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
  if (!size || sv.f_bfree > sv.f_blocks || !sv.f_files ||
      sv.f_ffree > sv.f_files ||
      (unsigned long long)(sv.f_blocks - sv.f_bfree) > UINT64_MAX / size) {
    errno = EIO;
    return -1;
  }
  usage->bytes = (unsigned long long)(sv.f_blocks - sv.f_bfree) * size;
  usage->inodes = (unsigned long long)(sv.f_files - sv.f_ffree);
  return 0;
}

/* Diagnostic only. The supervisor handles one request at a time. */
static const char *scratch_failure_step = "unknown";

/* Count one run by descriptor, without following symlinks. Each name counts
 * as an entry. Hard links count bytes more than once, conservatively. Stop once
 * a limit is exceeded. A name confirmed gone by fstatat is skipped; every
 * other failure makes the sample unreadable. fd is consumed. */
static int scratch_tree(int fd, unsigned int depth, unsigned long long *bytes,
                        unsigned long long *inodes) {
  if (depth >= 1024) {
    scratch_failure_step = "scratch scan depth";
    close(fd);
    errno = ELOOP;
    return -1;
  }
  DIR *dir = fdopendir(fd);
  if (!dir) {
    scratch_failure_step = "fdopendir";
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  int result = 0;
  for (;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) {
      if (errno) {
        scratch_failure_step = "readdir";
        result = -1;
      }
      break;
    }
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
      continue;
    struct stat st;
    if (fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
      if (errno == ENOENT)
        continue;
      scratch_failure_step = "fstatat";
      result = -1;
      break;
    }
    if (++*inodes > BUDGET_SCRATCH_INODES)
      break;
    unsigned long long blocks =
        st.st_blocks > 0 ? (unsigned long long)st.st_blocks : 0;
    unsigned long long amount = blocks > BUDGET_SCRATCH_BYTES / 512
                                    ? BUDGET_SCRATCH_BYTES + 1
                                    : blocks * 512;
    if (S_ISREG(st.st_mode) && st.st_size > 0 &&
        (unsigned long long)st.st_size > amount)
      amount = (unsigned long long)st.st_size;
    if (amount > BUDGET_SCRATCH_BYTES - *bytes) {
      *bytes = BUDGET_SCRATCH_BYTES + 1;
      break;
    }
    *bytes += amount;
    if (S_ISDIR(st.st_mode)) {
      int child = openat(dirfd(dir), entry->d_name,
                         O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (child < 0) {
        scratch_failure_step = "openat";
        result = -1;
        break;
      }
      if (scratch_tree(child, depth + 1, bytes, inodes) != 0) {
        result = -1;
        break;
      }
      if (*bytes > BUDGET_SCRATCH_BYTES || *inodes > BUDGET_SCRATCH_INODES)
        break;
    }
  }
  int saved = errno;
  if (closedir(dir) != 0 && result == 0) {
    scratch_failure_step = "closedir";
    saved = errno;
    result = -1;
  }
  errno = saved;
  return result;
}

static int scratch_usage(const char *dir,
                         const struct scratch_baseline *baseline,
                         unsigned long long *bytes,
                         unsigned long long *inodes) {
  /* A directory can disappear between fstatat and openat. Retry the whole
   * sample only for that race; never accept an unreadable partial tree. */
  int complete = 0;
  for (int attempt = 0; attempt < 4; attempt++) {
    scratch_failure_step = "open run directory";
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
      return -1;
    *bytes = 0;
    *inodes = 0;
    if (scratch_tree(fd, 0, bytes, inodes) == 0) {
      complete = 1;
      break;
    }
    if (errno != ENOENT)
      return -1;
  }
  if (!complete) {
    errno = ENOENT;
    return -1;
  }
  struct scratch_baseline now;
  if (filesystem_usage(dir, &now) != 0) {
    scratch_failure_step = "statvfs";
    return -1;
  }
  unsigned long long fs_bytes =
      now.bytes > baseline->bytes ? now.bytes - baseline->bytes : 0;
  unsigned long long fs_inodes =
      now.inodes > baseline->inodes ? now.inodes - baseline->inodes : 0;
  if (fs_bytes > *bytes)
    *bytes = fs_bytes;
  if (fs_inodes > *inodes)
    *inodes = fs_inodes;
  return 0;
}

/* The instance's charged memory, its submission tasks, and its scratch tree
 * and /dev/shm count against the budgets. An unreadable sample is a breach. */
static int budget_verdict(const struct census *c, const char *dir,
                          const struct scratch_baseline *baseline) {
  if (c->broken) {
    fprintf(stderr, "runner-exec: /proc submission census could not be read\n");
    return OVER_UNREADABLE;
  }
  unsigned long long bytes = 0, inodes = 0;
  if (scratch_usage(dir, baseline, &bytes, &inodes) != 0) {
    fprintf(stderr, "runner-exec: scratch accounting %s failed: %s\n",
            scratch_failure_step, strerror(errno));
    return OVER_UNREADABLE;
  }
  unsigned long long shm_bytes = 0;
  struct statvfs sv;
  if (statvfs("/dev/shm", &sv) == 0) {
    unsigned long long frsize = sv.f_frsize ? sv.f_frsize : sv.f_bsize;
    shm_bytes = sv.f_blocks > sv.f_bfree
                    ? (unsigned long long)(sv.f_blocks - sv.f_bfree) * frsize
                    : 0;
  } else if (errno != ENOENT) {
    fprintf(stderr, "runner-exec: statvfs /dev/shm failed: %s\n",
            strerror(errno));
    return OVER_UNREADABLE;
  }
  uint64_t memory_bytes = 0;
  if (memory_usage(&memory_bytes) != 0) {
    fprintf(stderr, "runner-exec: cgroup memory accounting failed: %s\n",
            strerror(errno));
    reap_failed = 1;
    return OVER_UNREADABLE;
  }
  int v = memory_verdict(c, memory_bytes);
  if (v == OVER_MEMORY) {
    fprintf(stderr,
            "runner-exec: memory budget cgroup_bytes=%llu rss_sum_kib=%ld "
            "limit_bytes=%llu\n",
            (unsigned long long)memory_bytes, c->rss_kib, BUDGET_MEMORY_BYTES);
    const char *diagnostic = getenv("RUNNER_MEMORY_DIAGNOSTICS");
    if (diagnostic && strcmp(diagnostic, "true") == 0) {
      memory_diagnostic_remaining = 8;
      struct census snapshot = scan_census("/proc", 0);
      memory_diagnostic_remaining = 0;
      if (snapshot.broken)
        reap_failed = 1;
    }
  }
  if (v != OVER_NONE)
    return v;
  if (shm_bytes > BUDGET_SCRATCH_BYTES ||
      bytes > BUDGET_SCRATCH_BYTES - shm_bytes)
    return OVER_SCRATCH_BYTES;
  if (inodes > BUDGET_SCRATCH_INODES)
    return OVER_SCRATCH_INODES;
  return OVER_NONE;
}

/* Sampling continues after child exit until the submission census is empty. */
static int over_budget(const char *dir,
                       const struct scratch_baseline *baseline) {
  struct census c = scan_census("/proc", 0);
  if (c.broken)
    reap_failed = 1;
  return budget_verdict(&c, dir, baseline);
}

/* Runs argv in a new session with stdin_fd, captures both streams with caps,
 * and enforces budget_ms as this child's wall clock. With a baseline, the
 * instance budget is enforced while the child runs. Every uid-20001 task is
 * killed and reaped before this returns. The call always takes ownership of
 * stdin_fd and closes it. Returns 0 when the child started. Returns -1 with
 * errno set when it did not start, and then nothing learner-controlled ran.
 * It also returns -1 when a submission task could not be reaped: reap_failed
 * is then set, and serve() exits after it answers. */
static int run_child(char *const argv[], char *const envp[], const char *cwd,
                     int stdin_fd, long budget_ms,
                     const struct scratch_baseline *baseline,
                     struct outcome *o) {
  int op[2] = {-1, -1}, ep[2] = {-1, -1}, sp[2] = {-1, -1};
  int rc = -1;
  int child_err = 0;
  ssize_t got = 0;
  int exited = 0, killed = 0, status = 0;
  int ofd = -1, efd = -1;
  long start = 0, exit_deadline = 0, next_watch = 0;
  pid_t pid = -1;
  struct rusage ru;
  char tmp[4096];

  memset(o, 0, sizeof *o);
  memset(&ru, 0, sizeof ru);
  if (buf_init(&o->out) != 0 || buf_init(&o->err) != 0) {
    errno = ENOMEM;
    goto out;
  }
  if (pipe2(op, O_CLOEXEC) != 0 || pipe2(ep, O_CLOEXEC) != 0 ||
      pipe2(sp, O_CLOEXEC) != 0)
    goto out;

  start = now_ms();
  pid = fork();
  if (pid < 0)
    goto out;
  if (pid == 0) {
    int err = 0;
    if (setsid() < 0) {
      err = errno;
    } else if (dup2(stdin_fd, 0) < 0 || dup2(op[1], 1) < 0 ||
               dup2(ep[1], 2) < 0) {
      err = errno;
    } else {
      for (int fd = 3; fd < 1024; fd++)
        if (fd != sp[1])
          close(fd);
      if (set_limits() != 0)
        err = errno ? errno : EINVAL;
      else if (chdir(cwd) != 0)
        err = errno;
    }
    if (err == 0) {
      execve(argv[0], argv, envp);
      err = errno;
    }
    ssize_t w = write(sp[1], &err, sizeof err);
    (void)w;
    _exit(126);
  }

  close(op[1]);
  op[1] = -1;
  close(ep[1]);
  ep[1] = -1;
  close(sp[1]);
  sp[1] = -1;
  close(stdin_fd);
  stdin_fd = -1;

  /* Zero bytes means the exec succeeded: sp[1] closed on exec. Four bytes
   * carry the errno of a child that could not start. */
  do {
    got = read(sp[0], &child_err, sizeof child_err);
  } while (got < 0 && errno == EINTR);
  close(sp[0]);
  sp[0] = -1;
  if (got != 0) {
    waitpid(pid, &status, 0);
    errno = got == (ssize_t)sizeof child_err ? child_err : EIO;
    goto out;
  }

  ofd = op[0];
  efd = ep[0];
  op[0] = -1;
  ep[0] = -1;

  for (;;) {
    long elapsed = now_ms() - start;

    if (!exited && wait4(pid, &status, WNOHANG, &ru) == pid) {
      exited = 1;
      exit_deadline = elapsed + EXIT_GRACE_MS;
    }
    if (exited && ofd < 0 && efd < 0)
      break;
    /* A grandchild may keep a pipe open after the child exited. Reaped below.
     */
    if (exited && elapsed >= exit_deadline)
      break;
    if (!exited && elapsed >= budget_ms) {
      o->timed_out = 1;
      break;
    }
    if (baseline && !unsafe_mode && elapsed >= next_watch) {
      next_watch = elapsed + WATCH_MS;
      int why = over_budget(cwd, baseline);
      if (why != OVER_NONE) {
        o->overrun = why;
        break;
      }
    }

    struct pollfd pf[2] = {{ofd, POLLIN, 0}, {efd, POLLIN, 0}};
    int rcp = poll(pf, 2, POLL_SLICE_MS);
    if (rcp < 0 && errno != EINTR) {
      killed = 1;
      break;
    }
    if (rcp > 0) {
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
    while (wait4(pid, &status, 0, &ru) < 0 && errno == EINTR)
      ;
    exited = 1;
  }
  if (ofd >= 0)
    close(ofd);
  if (efd >= 0)
    close(efd);
  if (reap_submissions(baseline ? o : NULL, cwd, baseline) != 0)
    return -1;

  if (WIFEXITED(status))
    o->code = WEXITSTATUS(status);
  else if (WIFSIGNALED(status))
    o->sig = WTERMSIG(status);
  if ((killed || o->timed_out || o->overrun) && o->sig == 0)
    o->sig = SIGKILL;
  o->exited = exited;
  o->max_rss_kib = ru.ru_maxrss;
  o->ms = now_ms() - start;
  drop_proof_line(&o->err);
  if (o->overrun) {
    char note[160];
    snprintf(note, sizeof note,
             "runner-exec: stopped, instance budget exceeded (%s)\n",
             overrun_text(o->overrun));
    buf_add(&o->err, note, strlen(note));
  }
  rc = 0;

out:
  if (op[0] >= 0)
    close(op[0]);
  if (op[1] >= 0)
    close(op[1]);
  if (ep[0] >= 0)
    close(ep[0]);
  if (ep[1] >= 0)
    close(ep[1]);
  if (sp[0] >= 0)
    close(sp[0]);
  if (sp[1] >= 0)
    close(sp[1]);
  if (stdin_fd >= 0)
    close(stdin_fd);
  return rc;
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

/* Creates the home, tmp and cache subdirectories of a run directory, owned by
 * the submission uid. */
static int make_subdirs(const char *dir) {
  static const char *sub[] = {"home", "tmp", "cache"};
  for (int i = 0; i < 3; i++) {
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, sub[i]);
    if (mkdir(p, 0700) != 0 && errno != EEXIST)
      return -1;
    if (chown(p, SUBMIT_UID, SUBMIT_GID) != 0)
      return -1;
  }
  return 0;
}

/* A fresh scratch directory owned by the submission uid. Returns 0 with dir
 * set. Returns -1 with dir set when the directory exists and must be wiped, or
 * with dir empty when it could not be created at all. */
static int make_scratch(char *dir, size_t n) {
  dir[0] = '\0';
  snprintf(dir, n, "%s/run-XXXXXX", SCRATCH_ROOT);
  if (!mkdtemp(dir)) {
    dir[0] = '\0';
    return -1;
  }
  if (chown(dir, SUBMIT_UID, SUBMIT_GID) != 0 || chmod(dir, 0700) != 0)
    return -1;
  return make_subdirs(dir);
}

/* Root writes the source before any submission process exists. O_EXCL and
 * O_NOFOLLOW refuse a planted link. */
static int write_scratch_file(const char *dir, const char *name,
                              const char *data, size_t len) {
  int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (dfd < 0)
    return -1;
  int fd = openat(dfd, name,
                  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    int saved = errno;
    close(dfd);
    errno = saved;
    return -1;
  }
  int rc = 0;
  size_t off = 0;
  while (off < len) {
    ssize_t w = write(fd, data + off, len - off);
    if (w < 0 && errno == EINTR)
      continue;
    if (w <= 0) {
      rc = -1;
      break;
    }
    off += (size_t)w;
  }
  if (rc == 0 && fchown(fd, SUBMIT_UID, SUBMIT_GID) != 0)
    rc = -1;
  int saved = errno;
  close(fd);
  close(dfd);
  errno = saved;
  return rc;
}

/* Input for one child: a sealed memfd holding data. It has no name in any
 * directory, the learner can read it through its descriptor but cannot write
 * it, and every child gets its own, so the offsets never share a file
 * description. Returns the descriptor, or -1 with errno set. */
static int private_input(const char *data, size_t len) {
  int fd = memfd_create("runner-input", MFD_CLOEXEC | MFD_ALLOW_SEALING);
  if (fd < 0)
    return -1;
  size_t off = 0;
  while (off < len) {
    ssize_t n = write(fd, data + off, len - off);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      goto error;
    off += (size_t)n;
  }
  if (lseek(fd, 0, SEEK_SET) < 0 ||
      fcntl(fd, F_ADD_SEALS,
            F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) < 0)
    goto error;
  return fd;

error: {
  int saved = errno;
  close(fd);
  errno = saved;
  return -1;
}
}

/* The run's stdin is the request's own bytes in a sealed memfd. Learner code
 * runs after the request was written and before this call, and it may rewrite
 * any name in dir, so the run never reads its stdin back through a name. dir
 * stays in the signature so the unit probe can plant a learner-written
 * stdin.txt and check that nothing reads it. */
static int run_stdin_fd(const char *dir, const struct request *q) {
  (void)dir;
  return private_input(q->stdin_bytes, q->stdin_len);
}

/* Removes name under parent, recursing by descriptor. Each lookup is relative
 * to a directory that is already open, so the depth of the tree never makes a
 * path too long. No symlink is followed: unlinkat removes a link itself.
 * Returns 0 when the entry is gone. */
static int remove_at(int parent, const char *name, unsigned int depth) {
  if (unlinkat(parent, name, 0) == 0 || errno == ENOENT)
    return 0;
  if (errno != EISDIR && errno != EPERM)
    return -1;
  if (depth >= SUPERVISOR_NOFILE / 2) {
    errno = ELOOP;
    return -1;
  }
  int fd =
      openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return -1;
  DIR *dir = fdopendir(fd);
  if (!dir) {
    int saved = errno;
    close(fd);
    errno = saved;
    return -1;
  }
  int result = 0;
  for (;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) {
      if (errno != 0)
        result = -1;
      break;
    }
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
      continue;
    if (remove_at(dirfd(dir), entry->d_name, depth + 1) != 0) {
      result = -1;
      break;
    }
  }
  int saved = errno;
  if (closedir(dir) != 0 && result == 0) {
    saved = errno;
    result = -1;
  }
  if (result != 0) {
    errno = saved;
    return -1;
  }
  if (unlinkat(parent, name, AT_REMOVEDIR) != 0 && errno != ENOENT)
    return -1;
  return 0;
}

/* Removes name under root, then checks that it is gone. A failure, or an entry
 * that is still there, sets wipe_failed: the instance will exit after it has
 * answered. */
static void wipe_in(int root, const char *name) {
  if (remove_at(root, name, 0) != 0) {
    wipe_failed = 1;
    fprintf(stderr, "runner-exec: scratch %s could not be removed: %s\n", name,
            strerror(errno));
    return;
  }
  struct stat st;
  if (fstatat(root, name, &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) {
    wipe_failed = 1;
    fprintf(stderr, "runner-exec: scratch %s is still present\n", name);
  }
}

/* Removes the run directory under SCRATCH_ROOT. */
static void wipe_scratch(const char *dir) {
  const char *name = strrchr(dir, '/');
  if (!name || name[1] == '\0') {
    wipe_failed = 1;
    return;
  }
  name++;
  int root =
      open(SCRATCH_ROOT, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (root < 0) {
    wipe_failed = 1;
    return;
  }
  wipe_in(root, name);
  close(root);
}

/* Prefixes argv with extra-deny and no-egress as the submission uid, unless
 * ALLOW_UNSAFE. */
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

/* Compiler diagnostics are only candidates for the answer when the whole output
 * is one bracketed array. A capped or partial array never reaches the answer.
 */
static int is_whole_array(const struct buf *b) {
  if (b->truncated || !b->data)
    return 0;
  size_t e, s = trim_s(b, &e);
  return e - s >= 2 && b->data[s] == '[' && b->data[e - 1] == ']';
}

/* Strict JSON (RFC 8259) for the diagnostics. The compiler's output is text the
 * learner's code can shape, so a bracketed array is not enough: it must parse
 * as JSON before any of it is written into an answer. Strings must be valid
 * UTF-8 with no raw control characters. Nesting is bounded. */
struct jcheck {
  const unsigned char *p;
  const unsigned char *end;
  int depth;
};

static int jc_value(struct jcheck *j);

static void jc_ws(struct jcheck *j) {
  while (j->p < j->end &&
         (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
    j->p++;
}

static int jc_hex(unsigned char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
         (c >= 'A' && c <= 'F');
}

static int jc_string(struct jcheck *j) {
  if (j->p >= j->end || *j->p != '"')
    return -1;
  j->p++;
  while (j->p < j->end) {
    unsigned char c = *j->p++;
    if (c == '"')
      return 0;
    if (c < 0x20)
      return -1;
    if (c == '\\') {
      if (j->p >= j->end)
        return -1;
      unsigned char e = *j->p++;
      if (e == 'u') {
        if (j->end - j->p < 4)
          return -1;
        for (int i = 0; i < 4; i++)
          if (!jc_hex(j->p[i]))
            return -1;
        j->p += 4;
      } else if (!(e == '"' || e == '\\' || e == '/' || e == 'b' || e == 'f' ||
                   e == 'n' || e == 'r' || e == 't')) {
        return -1;
      }
      continue;
    }
    if (c < 0x80)
      continue;
    /* A multi-byte UTF-8 sequence: lead byte, then continuation bytes. The
     * second byte has its own range, which excludes overlong forms and
     * surrogates. */
    unsigned int need;
    unsigned char lo = 0x80, hi = 0xBF;
    if (c >= 0xC2 && c <= 0xDF) {
      need = 1;
    } else if (c == 0xE0) {
      need = 2;
      lo = 0xA0;
    } else if (c >= 0xE1 && c <= 0xEC) {
      need = 2;
    } else if (c == 0xED) {
      need = 2;
      hi = 0x9F;
    } else if (c >= 0xEE && c <= 0xEF) {
      need = 2;
    } else if (c == 0xF0) {
      need = 3;
      lo = 0x90;
    } else if (c >= 0xF1 && c <= 0xF3) {
      need = 3;
    } else if (c == 0xF4) {
      need = 3;
      hi = 0x8F;
    } else {
      return -1;
    }
    if ((size_t)(j->end - j->p) < need)
      return -1;
    if (j->p[0] < lo || j->p[0] > hi)
      return -1;
    for (unsigned int k = 1; k < need; k++)
      if (j->p[k] < 0x80 || j->p[k] > 0xBF)
        return -1;
    j->p += need;
  }
  return -1;
}

static int jc_digits(struct jcheck *j) {
  if (j->p >= j->end || *j->p < '0' || *j->p > '9')
    return -1;
  while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
    j->p++;
  return 0;
}

static int jc_number(struct jcheck *j) {
  if (j->p < j->end && *j->p == '-')
    j->p++;
  if (j->p < j->end && *j->p == '0')
    j->p++;
  else if (jc_digits(j) != 0)
    return -1;
  if (j->p < j->end && *j->p == '.') {
    j->p++;
    if (jc_digits(j) != 0)
      return -1;
  }
  if (j->p < j->end && (*j->p == 'e' || *j->p == 'E')) {
    j->p++;
    if (j->p < j->end && (*j->p == '+' || *j->p == '-'))
      j->p++;
    if (jc_digits(j) != 0)
      return -1;
  }
  return 0;
}

static int jc_literal(struct jcheck *j, const char *lit) {
  size_t n = strlen(lit);
  if ((size_t)(j->end - j->p) < n || memcmp(j->p, lit, n) != 0)
    return -1;
  j->p += n;
  return 0;
}

static int jc_array(struct jcheck *j) {
  j->p++; /* [ */
  jc_ws(j);
  if (j->p < j->end && *j->p == ']') {
    j->p++;
    return 0;
  }
  for (;;) {
    if (jc_value(j) != 0)
      return -1;
    jc_ws(j);
    if (j->p >= j->end)
      return -1;
    if (*j->p == ',') {
      j->p++;
      continue;
    }
    if (*j->p == ']') {
      j->p++;
      return 0;
    }
    return -1;
  }
}

static int jc_object(struct jcheck *j) {
  j->p++; /* { */
  jc_ws(j);
  if (j->p < j->end && *j->p == '}') {
    j->p++;
    return 0;
  }
  for (;;) {
    jc_ws(j);
    if (jc_string(j) != 0)
      return -1;
    jc_ws(j);
    if (j->p >= j->end || *j->p != ':')
      return -1;
    j->p++;
    if (jc_value(j) != 0)
      return -1;
    jc_ws(j);
    if (j->p >= j->end)
      return -1;
    if (*j->p == ',') {
      j->p++;
      continue;
    }
    if (*j->p == '}') {
      j->p++;
      return 0;
    }
    return -1;
  }
}

static int jc_value(struct jcheck *j) {
  int rc;
  if (++j->depth > 64)
    return -1;
  jc_ws(j);
  if (j->p >= j->end)
    rc = -1;
  else if (*j->p == '{')
    rc = jc_object(j);
  else if (*j->p == '[')
    rc = jc_array(j);
  else if (*j->p == '"')
    rc = jc_string(j);
  else if (*j->p == 't')
    rc = jc_literal(j, "true");
  else if (*j->p == 'f')
    rc = jc_literal(j, "false");
  else if (*j->p == 'n')
    rc = jc_literal(j, "null");
  else
    rc = jc_number(j);
  j->depth--;
  return rc;
}

static int json_document_ok(const char *s, size_t n) {
  struct jcheck j = {(const unsigned char *)s, (const unsigned char *)s + n, 0};
  if (jc_value(&j) != 0)
    return 0;
  jc_ws(&j);
  return j.p == j.end;
}

/* Diagnostics may enter the answer only as one whole, valid JSON array. */
static int diagnostics_ok(const struct buf *b) {
  if (!is_whole_array(b))
    return 0;
  size_t e, s = trim_s(b, &e);
  return json_document_ok(b->data + s, e - s);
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

/* Compiles, and for run also runs, the main.iyi in dir as the request asks, and
 * writes the answer as JSON to out. The caller owns dir and its removal.
 * Returns 0 when the answer is complete. Returns -1 when a child could not
 * start, and then nothing is written. */
static int pipeline(const char *dir, const struct request *q, FILE *out,
                    int watch) {
  char home[512], tmpdir[512], cache[512], prefix[300];
  char *const format_inner[] = {(char *)IYI, "tool", "format", "-", NULL};
  char *const check_inner[] = {(char *)IYI, "check",    "-f",
                               "json",      "main.iyi", NULL};
  char *const build_inner[] = {(char *)IYI, "build",      "-f",
                               "json",      "--no-color", "-o",
                               "prog",      "main.iyi",   NULL};
  char *const prog_inner[] = {(char *)"./prog", NULL};
  char *store_f[32], *store_c[32], *store_b[32], *store_p[32];
  char *const *argv_c;
  struct outcome c, r;
  struct scratch_baseline baseline;
  const struct scratch_baseline *limits = watch ? &baseline : NULL;
  struct outcome *final = &c;
  const char *phase = "compile";
  long compile_ms = 0, run_ms = 0;
  int formatting = strcmp(q->mode, "format") == 0;
  int checking = strcmp(q->mode, "check") == 0;
  int running = strcmp(q->mode, "run") == 0;
  int have_r = 0, have_exit = 0, compile_phase = 0, diagnostics = 0;
  int in = -1, rc = -1;
  const struct buf *dsrc;

  memset(&c, 0, sizeof c);
  memset(&r, 0, sizeof r);
  snprintf(home, sizeof home, "%s/home", dir);
  snprintf(tmpdir, sizeof tmpdir, "%s/tmp", dir);
  snprintf(cache, sizeof cache, "%s/cache", dir);
  snprintf(prefix, sizeof prefix, "%s/", dir);
  if (limits && filesystem_usage(dir, &baseline) != 0)
    goto done;

  in = formatting ? private_input(q->source, q->source_len)
                  : private_input(q->stdin_bytes, q->stdin_len);
  if (in < 0)
    goto done;
  argv_c = formatting ? confine(format_inner, store_f)
           : checking ? confine(check_inner, store_c)
                      : confine(build_inner, store_b);
  int fd_c = in;
  in = -1; /* run_child takes the descriptor and closes it on every path */
  if (run_child(argv_c, make_env(home, tmpdir, cache, 1), dir, fd_c, q->wall_ms,
                limits, &c) != 0)
    goto done;

  compile_ms = c.ms;
  int compiled_ok = c.exited && !c.timed_out && c.sig == 0 && c.code == 0 &&
                    c.overrun == OVER_NONE;
  if (running && compiled_ok) {
    long left = q->wall_ms - c.ms;
    if (left <= 0) {
      /* The compile used the whole clock, so the program never starts. */
      if (buf_init(&r.out) != 0 || buf_init(&r.err) != 0)
        goto done;
      r.timed_out = 1;
      r.sig = SIGKILL;
      have_r = 1;
    } else {
      int fd_r = run_stdin_fd(dir, q);
      if (fd_r < 0 || run_child(confine(prog_inner, store_p),
                                make_env(home, tmpdir, cache, 0), dir, fd_r,
                                left, limits, &r) != 0)
        goto done;
      have_r = 1;
    }
    final = &r;
    phase = "run";
    run_ms = r.ms;
  }

  strip_prefix_all(&final->out, prefix);
  strip_prefix_all(&final->err, prefix);

  compile_phase = final == &c;
  have_exit = final->exited && !final->timed_out && final->sig == 0 &&
              final->overrun == OVER_NONE;
  /* iyi prints -f json diagnostics on stdout for build and on stderr for check.
   */
  dsrc = is_whole_array(&c.out) ? &c.out : &c.err;
  diagnostics = compile_phase && !formatting && c.exited && c.code != 0 &&
                diagnostics_ok(dsrc);

  if (log_requests)
    fprintf(stderr,
            "runner-exec: mode=%s phase=%s exit=%d signal=%s timed_out=%d "
            "source_bytes=%zu compile_ms=%ld run_ms=%ld compile_rss_kib=%ld "
            "run_rss_kib=%ld\n",
            q->mode, phase, have_exit ? final->code : -1,
            final->sig ? sig_name(final->sig) : "none",
            final->timed_out ? 1 : 0, q->source_len, compile_ms, run_ms,
            c.max_rss_kib, have_r ? r.max_rss_kib : 0L);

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
  if (formatting && have_exit)
    json_bytes(out, c.out.data, c.out.len);
  else
    fputs("null", out);
  fprintf(out, ",\"compile_ms\":%ld,\"run_ms\":%ld", compile_ms, run_ms);
  fputs(",\"compiler\":", out);
  json_bytes(out, compiler_line, strlen(compiler_line));
  fputs("}\n", out);
  fflush(out);
  rc = 0;

done:
  if (in >= 0)
    close(in);
  outcome_free(&c);
  outcome_free(&r);
  return rc;
}

static void request_free(struct request *q) {
  free(q->source);
  free(q->stdin_bytes);
  q->source = NULL;
  q->stdin_bytes = NULL;
}

/* Runs one submission in a fresh scratch directory and writes its answer to
 * out. The scratch tree is removed on every path. Returns 0 when the answer is
 * complete. */
static int execute(const struct request *q, FILE *out) {
  char dir[256];
  int rc = -1;
  if (make_scratch(dir, sizeof dir) == 0 &&
      write_scratch_file(dir, "main.iyi", q->source, q->source_len) == 0)
    rc = pipeline(dir, q, out, 1);
  if (dir[0])
    wipe_scratch(dir);
  return rc;
}

/* Cloud Run may mount these after image construction. Close the runtime
 * directories through descriptors before any submission can run. An absent
 * optional path is harmless; an unchangeable or substituted path is not. */
static int close_runtime_dir(const char *path, int required) {
  int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return !required && errno == ENOENT ? 0 : -1;
  struct stat st;
  int rc = fstat(fd, &st);
  if (rc == 0 && (st.st_uid != 0 || st.st_gid != 0))
    rc = fchown(fd, 0, 0);
  if (rc == 0 && (st.st_mode & 07777) != 0755)
    rc = fchmod(fd, 0755);
  int saved = errno;
  close(fd);
  errno = saved;
  return rc;
}

static int prepare_scratch(void) {
  if (mkdir(SCRATCH_ROOT, 0755) != 0 && errno != EEXIST)
    return -1;
  static const char *paths[] = {SCRATCH_ROOT, "/tmp",       "/var/tmp",
                                "/var/log",   "/run",       "/run/lock",
                                "/dev/shm",   "/dev/mqueue"};
  for (size_t i = 0; i < sizeof paths / sizeof paths[0]; i++) {
    if (close_runtime_dir(paths[i], i == 0) != 0) {
      fprintf(stderr, "selftest: cannot close %s: %s\n", paths[i],
              strerror(errno));
      return -1;
    }
  }
  DIR *dir = opendir(SCRATCH_ROOT);
  if (!dir)
    return -1;
  int rc = 0;
  for (;;) {
    errno = 0;
    struct dirent *entry = readdir(dir);
    if (!entry) {
      if (errno)
        rc = -1;
      break;
    }
    if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0) {
      errno = ENOTEMPTY;
      rc = -1;
      break;
    }
  }
  int saved = errno;
  if (closedir(dir) != 0 && rc == 0) {
    saved = errno;
    rc = -1;
  }
  errno = saved;
  if (rc != 0)
    return -1;
  struct scratch_baseline usage;
  return filesystem_usage(SCRATCH_ROOT, &usage);
}

static int contains(const char *hay, const char *needle) {
  return strstr(hay, needle) != NULL;
}

/* Check every reachable directory and file except this run's scratch tree.
 * A submission-owned path is unsafe even without a write bit: its owner could
 * chmod it. A failed traversal never emits the completion marker. */
static const char walk_script[] =
    "root=\"${1:-/}\"; allowed=\"${2:-}\"; "
    "id -u; "
    "if [ -n \"$allowed\" ] && [ \"$PWD\" = \"$allowed\" ] && "
    "[ -w \"$allowed\" ] && [ -w \"$allowed/home\" ] && "
    "[ -w \"$allowed/tmp\" ] && [ -w \"$allowed/cache\" ]; "
    "then echo RUN-DIR-OK; fi; "
    "out=$(find \"$root\" \\( -path /proc -o -path /sys -o -path \"$allowed\" "
    "\\) "
    "-prune -o \\( \\( -type d -o -type f \\) -uid 20001 -printf 'OWNED %p\\n' "
    "\\) -o "
    "\\( -type d -writable -printf 'WRITABLE %p\\n' \\) -o "
    "\\( -type d ! -executable -prune \\) -o "
    "\\( -type f -writable -printf 'WRITABLE %p\\n' \\) 2>/dev/null); "
    "walkrc=$?; "
    "if [ -n \"$out\" ]; then printf '%s\\n' \"$out\"; fi; "
    "grep -E '^(CapEff|NoNewPrivs|Seccomp):' /proc/self/status; "
    "if [ \"$walkrc\" -eq 0 ]; then echo SELFTEST-PROBE-DONE; "
    "else echo \"WALK-FAILED find status $walkrc\"; fi";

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
  if (access(IYI, X_OK) != 0 || access(NO_EGRESS, X_OK) != 0 ||
      access(EXTRA_DENY, X_OK) != 0) {
    fprintf(stderr, "selftest: compiler or a confinement helper is missing\n");
    return 1;
  }
  uint64_t initial_memory = 0;
  if (memory_source_init() != 0 || memory_usage(&initial_memory) != 0) {
    fprintf(stderr, "selftest: cgroup memory accounting unavailable: %s\n",
            strerror(errno));
    return 1;
  }
  if (initial_memory > BUDGET_MEMORY_BYTES) {
    fprintf(stderr, "selftest: cgroup memory budget already exceeded\n");
    return 1;
  }
  if (pidfd_reaper_probe(SUBMIT_UID, SUBMIT_GID) != 0) {
    fprintf(stderr, "selftest: pidfd reaper probe failed: %s\n",
            strerror(errno));
    return 1;
  }
  fprintf(stderr, "selftest: pidfd reaper probe passed\n");
  if (prepare_scratch() != 0) {
    fprintf(stderr, "selftest: scratch or runtime mounts are not safe: %s\n",
            strerror(errno));
    return 1;
  }

  char dir[256];
  if (make_scratch(dir, sizeof dir) != 0) {
    fprintf(stderr, "selftest: cannot create a scratch directory\n");
    if (dir[0])
      wipe_scratch(dir);
    return 1;
  }
  if (memory_accounting_proof(dir) != 0) {
    fprintf(stderr,
            "selftest: cgroup memory accounting does not see this "
            "instance's memory: %s\n",
            strerror(errno));
    wipe_scratch(dir);
    return 1;
  }
  char *const probe_inner[] = {(char *)"/bin/sh",
                               (char *)"-c",
                               (char *)walk_script,
                               (char *)"walk",
                               (char *)"/",
                               dir,
                               NULL};
  char *const probe_env[] = {(char *)"PATH=/usr/bin:/bin",
                             (char *)"LANG=C.UTF-8", NULL};
  char *store[32];
  struct outcome o;
  int started = run_child(confine(probe_inner, store), probe_env, dir,
                          private_input("", 0), 60000L, 0, &o) == 0;
  wipe_scratch(dir);
  int walk_ok = 0;
  if (reap_failed) {
    fprintf(stderr, "selftest: submission census not proven empty\n");
  } else if (!started) {
    fprintf(stderr, "selftest: the writable-set walk did not start\n");
  } else if (!o.exited || o.code != 0 || o.timed_out || o.overrun) {
    fprintf(stderr, "selftest: the writable-set walk did not finish\n%s\n",
            o.err.data ? o.err.data : "");
  } else if (contains(o.out.data, "WALK-FAILED")) {
    fprintf(stderr,
            "selftest: the writable-set walk had a traversal error, so the "
            "boot gate refuses:\n%s\n",
            o.out.data);
  } else if (!contains(o.out.data, "20001\n") ||
             !contains(o.out.data, "SELFTEST-PROBE-DONE") ||
             !contains(o.out.data, "RUN-DIR-OK\n")) {
    fprintf(stderr, "selftest: uid 20001 cannot use exactly its scratch:\n%s\n",
            o.out.data);
  } else if (contains(o.out.data, "WRITABLE ") ||
             contains(o.out.data, "OWNED ")) {
    fprintf(stderr,
            "selftest: uid 20001 can change paths outside its scratch:\n%s\n",
            o.out.data);
  } else if (!contains(o.out.data, "CapEff:\t0000000000000000")) {
    fprintf(stderr, "selftest: submission uid holds capabilities:\n%s\n",
            o.out.data);
  } else if (!contains(o.out.data, "NoNewPrivs:\t1")) {
    fprintf(stderr, "selftest: no_new_privs not set:\n%s\n", o.out.data);
  } else if (!contains(o.out.data, "Seccomp:\t2")) {
    fprintf(stderr, "selftest: seccomp filter not installed:\n%s\n",
            o.out.data);
  } else {
    walk_ok = 1;
  }
  outcome_free(&o);
  if (!walk_ok || wipe_failed)
    return 1;

  /* A real confined compile and run of a fixed program. */
  struct request q;
  memset(&q, 0, sizeof q);
  static char src[] = "puts \"selftest ok\"\n";
  strcpy(q.mode, "run");
  q.wall_ms = MAX_WALL_MS;
  q.source = src;
  q.source_len = strlen(src);
  char *mem = NULL;
  size_t memlen = 0;
  FILE *f = open_memstream(&mem, &memlen);
  if (!f)
    fail("open_memstream");
  log_requests = 0;
  int executed = execute(&q, f) == 0;
  log_requests = 1;
  fclose(f);
  int ok = executed && contains(mem, "\"phase\":\"run\"") &&
           contains(mem, "\"exit_code\":0") &&
           contains(mem, "\"stdout\":\"selftest ok\\n\"") && !wipe_failed;
  if (!ok)
    fprintf(stderr, "selftest: confined compile and run failed:\n%s\n",
            mem ? mem : "");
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

static void respond_memory_busy(int fd) {
  static const char body[] = "{\"error\":\"instance memory is settling\"}\n";
  char head[256];
  int h = snprintf(head, sizeof head,
                   "HTTP/1.1 503 Service Unavailable\r\n"
                   "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                   "Cache-Control: no-store\r\nRetry-After: 1\r\n"
                   "Connection: close\r\n\r\n",
                   sizeof body - 1);
  send_all(fd, head, (size_t)h);
  send_all(fd, body, sizeof body - 1);
}

/* Drain a bounded request body before a busy response so closing the socket
 * does not discard the 503 via TCP reset. A slow sender cannot hold the sole
 * runner indefinitely. Bytes already received with the headers need no read. */
static void drain_busy_body(int fd, size_t remaining) {
  char buf[8192];
  long deadline = now_ms() + BUSY_DRAIN_MS;
  while (remaining) {
    long left = deadline - now_ms();
    if (left <= 0)
      return;
    struct pollfd input = {fd, POLLIN, 0};
    int n = poll(&input, 1, (int)left);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return;
    size_t want = remaining < sizeof buf ? remaining : sizeof buf;
    ssize_t got = recv(fd, buf, want, MSG_DONTWAIT);
    if (got < 0 && (errno == EINTR || errno == EAGAIN))
      continue;
    if (got <= 0)
      return;
    remaining -= (size_t)got;
  }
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

/* Decodes a JSON string into out. cap is the most bytes the decoded value may
 * occupy; the caller reserves room for its own terminator. Returns 0 on
 * success, -1 on malformed input, -2 when the decoded value would exceed cap.
 */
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

/* Skips a string, a number, true, false or null without keeping it. */
static int jskip_scalar(struct jp *j) {
  if (j->p >= j->end)
    return -1;
  if (*j->p == '"') {
    char scratch[8];
    size_t l;
    /* Decoding into a small buffer only checks the syntax; -2 means it was
     * valid but longer than the scratch buffer, which is fine for a skipped
     * value. */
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

/* An integer JSON value, read within the input bounds only. Fractions and
 * exponents are refused, and at most nine digits are accepted. */
static int jnumber(struct jp *j, long *v) {
  int neg = 0;
  unsigned long acc = 0;
  int digits = 0;
  if (j->p < j->end && *j->p == '-') {
    neg = 1;
    j->p++;
  }
  while (j->p < j->end && *j->p >= '0' && *j->p <= '9') {
    if (++digits > 9)
      return -1;
    acc = acc * 10 + (unsigned long)(*j->p - '0');
    j->p++;
  }
  if (digits == 0)
    return -1;
  if (j->p < j->end && (*j->p == '.' || *j->p == 'e' || *j->p == 'E'))
    return -1;
  *v = neg ? -(long)acc : (long)acc;
  return 0;
}

/* Parses the request object. Returns 0 on success, 400 for malformed JSON or a
 * missing source, 413 for a string over its limit, and 500 when memory is
 * unavailable. The caller frees whatever q holds, in every case. */
static int parse_body(const char *body, size_t len, struct request *q) {
  struct jp j = {body, body + len};
  int seen_source = 0;

  memset(q, 0, sizeof *q);
  strcpy(q->mode, "run");
  q->wall_ms = MAX_WALL_MS;
  q->source = malloc(MAX_SOURCE + 1);
  q->stdin_bytes = malloc(MAX_SOURCE + 1);
  if (!q->source || !q->stdin_bytes)
    return 500;

  jws(&j);
  if (j.p >= j.end || *j.p != '{')
    return 400;
  j.p++;
  jws(&j);
  if (j.p < j.end && *j.p == '}')
    return 400; /* no source */
  for (;;) {
    /* A key is kept in 32 bytes with room for the terminator. Longer keys are
     * not ours and are refused. */
    char key[32];
    size_t klen = 0;
    jws(&j);
    if (jstring(&j, key, sizeof key - 1, &klen) != 0)
      return 400;
    key[klen] = '\0';
    jws(&j);
    if (j.p >= j.end || *j.p != ':')
      return 400;
    j.p++;
    jws(&j);

    if (strcmp(key, "source") == 0 || strcmp(key, "stdin") == 0 ||
        strcmp(key, "mode") == 0) {
      char *dst = strcmp(key, "source") == 0  ? q->source
                  : strcmp(key, "stdin") == 0 ? q->stdin_bytes
                                              : q->mode;
      size_t cap = strcmp(key, "mode") == 0 ? sizeof q->mode - 1 : MAX_SOURCE;
      size_t vlen = 0;
      int rc = jstring(&j, dst, cap, &vlen);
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
    } else if (strcmp(key, "wall_ms") == 0) {
      if (jnumber(&j, &q->wall_ms) != 0)
        return 400;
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
    if (!ready || reap_failed || wipe_failed) {
      respond_error(fd, 503, "Service Unavailable",
                    "instance is not ready or is not clean");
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
  if (reap_failed || wipe_failed) {
    respond_error(fd, 503, "Service Unavailable",
                  "instance is not clean, replace it");
    return;
  }
  if (clen <= 0 || clen > (long)MAX_BODY) {
    respond_error(fd, 413, "Payload Too Large", "body size out of range");
    return;
  }
  int pressure = sample_memory_pressure();
  if (pressure < 0) {
    respond_error(fd, 503, "Service Unavailable",
                  "instance memory accounting unavailable");
    return;
  }
  if (pressure) {
    size_t have = hlen - (size_t)(body_start - head);
    if (have < (size_t)clen)
      drain_busy_body(fd, (size_t)clen - have);
    respond_memory_busy(fd);
    return;
  }

  size_t have = hlen - (size_t)(body_start - head);
  if (have > (size_t)clen)
    have = (size_t)clen;
  char *body = malloc((size_t)clen);
  if (!body) {
    respond_error(fd, 500, "Internal Server Error", "out of memory");
    return;
  }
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
  if (prc != 0) {
    request_free(&q);
    if (prc == 413)
      respond_error(fd, 413, "Payload Too Large", "source or stdin too large");
    else if (prc == 500)
      respond_error(fd, 500, "Internal Server Error", "out of memory");
    else
      respond_error(fd, 400, "Bad Request", "invalid request body");
    return;
  }

  char *mem = NULL;
  size_t memlen = 0;
  FILE *f = open_memstream(&mem, &memlen);
  if (!f) {
    request_free(&q);
    respond_error(fd, 500, "Internal Server Error", "out of memory");
    return;
  }
  int answered = execute(&q, f) == 0;
  fclose(f);
  if (answered)
    respond(fd, 200, "OK", mem, memlen);
  else
    respond_error(fd, 500, "Internal Server Error", "request setup failed");
  free(mem);
  request_free(&q);
}

/* Raises the supervisor's descriptor limit. The scratch tree is walked with one
 * descriptor per level, so the limit must be above the entry budget. */
static void raise_nofile(void) {
  struct rlimit r;
  if (getrlimit(RLIMIT_NOFILE, &r) != 0)
    fail("getrlimit");
  rlim_t want = SUPERVISOR_NOFILE;
  if (r.rlim_max != RLIM_INFINITY && r.rlim_max < want)
    want = r.rlim_max;
  if (want > r.rlim_cur) {
    r.rlim_cur = want;
    if (setrlimit(RLIMIT_NOFILE, &r) != 0)
      fail("setrlimit");
  }
}

static int serve_loop(int ls);

static int serve(void) {
  const char *ps = getenv("PORT");
  int port = ps ? atoi(ps) : DEFAULT_PORT;
  if (port <= 0 || port > 65535)
    port = DEFAULT_PORT;

  if (unsafe_mode) {
    fprintf(stderr, "runner-exec: ALLOW_UNSAFE=true, submissions are NOT "
                    "confined, listening on 127.0.0.1 only\n");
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
  a.sin_addr.s_addr = htonl(unsafe_mode ? INADDR_LOOPBACK : INADDR_ANY);
  a.sin_port = htons((uint16_t)port);
  if (bind(ls, (struct sockaddr *)&a, sizeof a) != 0)
    fail("bind");
  if (listen(ls, 16) != 0)
    fail("listen");

  ready = 1;
  fprintf(stderr, "runner-exec: listening on %d (%s, %s)\n", port,
          unsafe_mode ? "UNSAFE" : "confined", compiler_line);
  return serve_loop(ls);
}

static int serve_loop(int ls) {

  for (;;) {
    if (!unsafe_mode && memory_pressure) {
      struct pollfd listener = {ls, POLLIN, 0};
      int n = poll(&listener, 1, MEMORY_RECHECK_MS);
      if (n < 0) {
        if (errno == EINTR)
          continue;
        fail("poll");
      }
      if (n == 0) {
        int pressure = sample_memory_pressure();
        if (pressure < 0 || pressure == 2) {
          fprintf(stderr,
                  "runner-exec: cgroup memory %s, "
                  "exiting so the instance is replaced\n",
                  pressure < 0 ? "accounting unreadable"
                               : "pressure persisted");
          return 3;
        }
        continue;
      }
    }
    int cfd = accept(ls, NULL, NULL);
    if (cfd < 0) {
      if (errno == EINTR)
        continue;
      fail("accept");
    }
    fcntl(cfd, F_SETFD, FD_CLOEXEC);
    handle(cfd);
    close(cfd);
    if (wipe_failed) {
      /* The answer above is sent. The instance does not serve another visitor.
       */
      fprintf(stderr, "runner-exec: scratch could not be removed, exiting so "
                      "the instance is replaced\n");
      return 3;
    }
    if (reap_failed) {
      fprintf(stderr, "runner-exec: submission census not proven empty, "
                      "exiting so the instance is replaced\n");
      return 3;
    }
    int pressure = sample_memory_pressure();
    if (pressure < 0 || pressure == 2) {
      fprintf(stderr,
              "runner-exec: cgroup memory %s, "
              "exiting so the instance is replaced\n",
              pressure < 0 ? "accounting unreadable" : "pressure persisted");
      return 3;
    }
  }
}

/* The mechanism tests: one main.iyi in dir, compiled and run through the same
 * pipeline as /execute. The answer goes to stdout as one JSON line. */
static int tree_mode(const char *dir) {
  char path[512];
  struct request q;
  memset(&q, 0, sizeof q);
  strcpy(q.mode, "run");
  q.wall_ms = MAX_WALL_MS;
  if (snprintf(path, sizeof path, "%s/main.iyi", dir) >= (int)sizeof path)
    return 2;
  FILE *f = fopen(path, "rb");
  if (!f) {
    perror("runner-exec tree");
    return 2;
  }
  q.source = malloc(MAX_SOURCE + 1);
  if (!q.source) {
    fclose(f);
    return 2;
  }
  q.source_len = fread(q.source, 1, MAX_SOURCE + 1, f);
  int too_big = q.source_len > MAX_SOURCE;
  fclose(f);
  if (too_big || make_subdirs(dir) != 0) {
    request_free(&q);
    return 2;
  }
  uint64_t initial_memory = 0;
  if (!unsafe_mode &&
      (memory_source_init() != 0 || memory_usage(&initial_memory) != 0 ||
       initial_memory > BUDGET_MEMORY_BYTES)) {
    request_free(&q);
    return 2;
  }
  int rc = pipeline(dir, &q, stdout, 1);
  request_free(&q);
  return rc == 0 ? 0 : 1;
}

int main(int argc, char **argv) {
  if (prctl(PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) != 0)
    fail("subreaper");
  signal(SIGPIPE, SIG_IGN);
  unsafe_mode = getenv("ALLOW_UNSAFE") != NULL &&
                strcmp(getenv("ALLOW_UNSAFE"), "true") == 0;
  load_compiler_line();
  raise_nofile();

  if (argc == 2 && strcmp(argv[1], "selftest") == 0)
    return selftest();
  if (argc == 3 && strcmp(argv[1], "tree") == 0)
    return tree_mode(argv[2]);
  if (argc == 1)
    return serve();
  fprintf(stderr, "usage: runner-exec [selftest | tree <dir>]\n");
  return 2;
}
