/* Unit checks for the supervisor's request parser, diagnostics check, sealed
 * input and scratch removal. The supervisor's own source is compiled in, so the
 * checks exercise the code the image ships. runner/ci/unit.sh builds this with
 * AddressSanitizer and UBSan, and a failed check exits non-zero. */

#define main runner_exec_main
#include "../exec/runner-exec.c"
#undef main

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

int main(void) {
  test_parse();
  test_diagnostics();
  test_private_input();
  test_run_stdin();
  test_deep_removal();
  test_wipe_fails_closed();
  if (failures) {
    fprintf(stderr, "unit: %d check(s) failed\n", failures);
    return 1;
  }
  puts("unit: all checks passed");
  return 0;
}
