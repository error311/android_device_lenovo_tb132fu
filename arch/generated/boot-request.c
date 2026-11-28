/* One-shot OS-choice file transaction. No mounts, reboot, device I/O or eval.
 * The caller owns approved media discovery and NORMAL_BOOT admission.
 * A successful consume requires a checked rename, identity and directory flush.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#define LIMIT 256
#define MAGIC "TB132FU_ARCH_BOOT_REQUEST_V1\n"
enum { IO_ERROR = 1, BAD_ARGUMENTS = 2, NO_REQUEST = 3, REJECTED = 4 };
struct request { char kernel[65], generation[33], nonce[33]; };
static const char *phase = "arguments";

static int hex(const char *s, size_t n)
{
    size_t i;
    if (strlen(s) != n) return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return 1;
}

static int generation(const char *s)
{
    size_t i, n = strlen(s);
    if (!n || n > 32 || !((s[0] >= 'a' && s[0] <= 'z') ||
                           (s[0] >= '0' && s[0] <= '9'))) return 0;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') ||
              s[i] == '-' || s[i] == '_')) return 0;
    return 1;
}

static int line(const char **p, size_t *left, const char *key, char *out, size_t max)
{
    size_t k = strlen(key), n;
    const char *end;
    if (*left < k || memcmp(*p, key, k)) return -1;
    end = memchr(*p + k, '\n', *left - k);
    if (!end) return -1;
    n = (size_t)(end - (*p + k));
    if (!n || n > max) return -1;
    memcpy(out, *p + k, n); out[n] = 0;
    *left -= (size_t)(end + 1 - *p); *p = end + 1;
    return 0;
}

static int parse(const char *data, size_t n, struct request *r)
{
    size_t m = sizeof(MAGIC) - 1;
    if (n < m || memchr(data, 0, n) || memcmp(data, MAGIC, m)) return -1;
    data += m; n -= m;
    if (line(&data, &n, "kernel=", r->kernel, 64) ||
        line(&data, &n, "generation=", r->generation, 32) ||
        line(&data, &n, "nonce=", r->nonce, 32) || n ||
        !hex(r->kernel, 64) || !generation(r->generation) || !hex(r->nonce, 32))
        return -1;
    return 0;
}

static int same(const struct stat *a, const struct stat *b)
{
    return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
           a->st_size == b->st_size && a->st_mode == b->st_mode &&
           a->st_nlink == 1 && b->st_nlink == 1;
}

static int read_request(int dir, const char *name, struct request *r, struct stat *id,
                        char raw[LIMIT + 1], size_t *length)
{
    struct stat after;
    ssize_t n;
    size_t used = 0;
    int fd, saved = 0;
    phase = "open-request";
    fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) return errno == ENOENT ? NO_REQUEST : IO_ERROR;
    phase = "read-request";
    if (fstat(fd, id)) goto fail;
    if (!S_ISREG(id->st_mode) || id->st_nlink != 1 || id->st_size <= 0 || id->st_size > LIMIT) {
        saved = EINVAL; goto reject;
    }
    while (used < LIMIT + 1) {
        n = read(fd, raw + used, LIMIT + 1 - used);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) goto fail;
        if (!n) break;
        used += (size_t)n;
    }
    if (fstat(fd, &after)) goto fail;
    if (!same(id, &after) || used != (size_t)id->st_size || used > LIMIT ||
        parse(raw, used, r)) { saved = EINVAL; goto reject; }
    if (close(fd)) return IO_ERROR;
    *length = used;
    return 0;
fail:
    saved = errno;
    (void)close(fd); errno = saved;
    return IO_ERROR;
reject:
    (void)close(fd); errno = saved;
    return REJECTED;
}

static int retired_name(char name[64], const char *kind, const char *nonce)
{
    int n = snprintf(name, 64, "%s-%s", kind, nonce);
    return n > 0 && n < 64 ? 0 : -1;
}

static int arm(int dir, const char *kernel, const char *gen, const char *nonce)
{
    char raw[LIMIT], temporary[64], retired[64];
    struct stat id;
    size_t used = 0;
    ssize_t n;
    int fd, length, saved;
    phase = "arm-replay-check";
    for (int i = 0; i < 2; i++) {
        if (retired_name(retired, i ? "cancelled" : "consumed", nonce)) return BAD_ARGUMENTS;
        if (!fstatat(dir, retired, &id, AT_SYMLINK_NOFOLLOW)) { errno = EALREADY; return REJECTED; }
        if (errno != ENOENT) return IO_ERROR;
    }
    length = snprintf(raw, sizeof(raw), MAGIC "kernel=%s\ngeneration=%s\nnonce=%s\n",
                      kernel, gen, nonce);
    if (length <= 0 || length >= LIMIT || retired_name(temporary, "pending", nonce)) return BAD_ARGUMENTS;
    phase = "arm-create";
    fd = openat(dir, temporary, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return IO_ERROR;
    phase = "arm-write";
    while (used < (size_t)length) {
        n = write(fd, raw + used, (size_t)length - used);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { saved = n < 0 ? errno : EIO; (void)close(fd); errno = saved; return IO_ERROR; }
        used += (size_t)n;
    }
    phase = "arm-file-flush";
    if (fsync(fd)) { saved = errno; (void)close(fd); errno = saved; return IO_ERROR; }
    if (close(fd)) return IO_ERROR;
    phase = "arm-publish";
    if (renameat2(dir, temporary, dir, "request", 0)) return IO_ERROR;
    phase = "arm-published-directory-flush";
    if (fsync(dir)) return IO_ERROR; /* Publication may exist; never claim rollback. */
    return printf("armed %s %s\n", gen, nonce) < 0 ? IO_ERROR : 0;
}

static int inspect_or_retire(int dir, const char *kernel, const char *expected_nonce, int consume)
{
    struct request r, check;
    struct stat id, current, moved;
    char raw[LIMIT + 1], moved_raw[LIMIT + 1], name[64];
    size_t n, moved_n;
    int ret = read_request(dir, "request", &r, &id, raw, &n);
    if (ret) return ret;
    phase = "request-kernel";
    if (strcmp(kernel, r.kernel)) { errno = ESTALE; return REJECTED; }
    if (expected_nonce && strcmp(expected_nonce, r.nonce)) { errno = ESTALE; return REJECTED; }
    if (consume || expected_nonce) {
        phase = "retire-identity";
        if (fstatat(dir, "request", &current, AT_SYMLINK_NOFOLLOW)) return IO_ERROR;
        if (!same(&id, &current)) { errno = ESTALE; return REJECTED; }
        if (retired_name(name, expected_nonce && !consume ? "cancelled" : "consumed", r.nonce)) return BAD_ARGUMENTS;
        phase = "retire-rename";
        if (renameat2(dir, "request", dir, name, RENAME_NOREPLACE))
            return errno == EEXIST ? REJECTED : IO_ERROR;
        phase = "retired-directory-flush";
        if (fsync(dir)) return IO_ERROR; /* No boot admission after failed flush. */
        ret = read_request(dir, name, &check, &moved, moved_raw, &moved_n);
        if (ret) return ret;
        phase = "retired-readback";
        if (!same(&id, &moved) || moved_n != n || memcmp(raw, moved_raw, n)) {
            errno = ESTALE; return REJECTED;
        }
    }
    return printf("%s %s %s\n", expected_nonce && !consume ? "cancelled" : "arch",
                  r.generation, r.nonce) < 0 ? IO_ERROR : 0;
}

int main(int argc, char **argv)
{
    int dir, ret, saved;
    if (argc < 4 || !hex(argv[3], 64) ||
        (strcmp(argv[1], "arm") && strcmp(argv[1], "inspect") &&
         strcmp(argv[1], "consume") && strcmp(argv[1], "cancel"))) return BAD_ARGUMENTS;
    if ((!strcmp(argv[1], "arm") &&
         (argc != 6 || !generation(argv[4]) || !hex(argv[5], 32))) ||
        (!strcmp(argv[1], "cancel") && (argc != 5 || !hex(argv[4], 32))) ||
        (!strcmp(argv[1], "consume") && (argc > 5 ||
            (argc == 5 && !hex(argv[4], 32)))) ||
        (!strcmp(argv[1], "inspect") && argc != 4)) return BAD_ARGUMENTS;
    phase = "open-directory";
    dir = open(argv[2], O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir < 0) { fprintf(stderr, "boot-request phase=%s errno=%d\n", phase, errno); return IO_ERROR; }
    phase = "directory-lock";
    if (flock(dir, LOCK_EX | LOCK_NB)) ret = IO_ERROR;
    else if (!strcmp(argv[1], "arm")) ret = arm(dir, argv[3], argv[4], argv[5]);
    else ret = inspect_or_retire(dir, argv[3],
                                  !strcmp(argv[1], "cancel") || argc == 5 ? argv[4] : NULL,
                                  !strcmp(argv[1], "consume"));
    saved = errno;
    if (close(dir) && !ret) { ret = IO_ERROR; saved = errno; phase = "directory-close"; }
    if (ret) fprintf(stderr, "boot-request phase=%s errno=%d result=%d\n", phase, saved, ret);
    if (!ret && fflush(stdout)) return IO_ERROR;
    return ret;
}
