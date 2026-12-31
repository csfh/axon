/*
 * runtime/axon_fs.c - Writing, copying, moving, and removing files: the C side
 * of the `runtime.fs_*` calls that change something. Those that only read are
 * in runtime/axon_sys.c.
 *
 * Every call returns 1 and an empty string, or 0 and an error that starts with
 * the path it is about: "out/a.txt: Permission denied (os error 13)".
 */

#define _GNU_SOURCE

#include "axon_internal.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static uint8_t done(axon_str_t *out) {
    *out = (axon_str_t){0};
    return 1;
}

static void *checked(void *at) {
    if (at == nullptr) {
        axon_rt_fatal("out of memory");
    }
    return at;
}

/* The error `err` about `path`. */
static uint8_t fail_path(const char *path, size_t len, int err, axon_str_t *out) {
    axon_str_t why;
    (void)axon_fail_errno(err, &why);
    size_t size = len + 2 + (size_t)why.len;
    char *text = axon_rc_alloc(size, 1, nullptr);
    if (len > 0) {
        memcpy(text, path, len);
    }
    memcpy(text + len, ": ", 2);
    memcpy(text + len + 2, why.ptr, (size_t)why.len);
    axon_rc_release(why.owner);
    *out = (axon_str_t){.ptr = text, .len = (int64_t)size, .owner = text};
    return 0;
}

/* Writes all of it. Returns 0 or an errno. */
static int write_all(int fd, const char *ptr, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, ptr, len);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            return errno;
        }
        ptr += n;
        len -= (size_t)n;
    }
    return 0;
}

/* Closes a file that was written: some file systems only now say that it did not
 * work. Returns `err` if that is one already. */
static int close_written(int fd, int err) {
    if (close(fd) != 0 && err == 0 && errno != EINTR) {
        return errno;
    }
    return err;
}

static uint8_t write_file(const char *path, int64_t path_len, const char *text, int64_t text_len,
                          int flags, axon_str_t *out) {
    char *cpath = axon_c_string(path, path_len);
    int fd = cpath != nullptr ? open(cpath, O_WRONLY | O_CREAT | O_CLOEXEC | flags, 0666) : -1;
    int err = fd < 0 ? errno : 0;
    free(cpath);
    if (fd >= 0) {
        err = close_written(fd, write_all(fd, text, (size_t)text_len));
    }
    return err == 0 ? done(out) : fail_path(path, (size_t)path_len, err, out);
}

uint8_t axon_fs_write(const char *path, int64_t path_len, const char *text, int64_t text_len,
                      axon_str_t *out) {
    return write_file(path, path_len, text, text_len, O_TRUNC, out);
}

uint8_t axon_fs_append(const char *path, int64_t path_len, const char *text, int64_t text_len,
                       axon_str_t *out) {
    return write_file(path, path_len, text, text_len, O_APPEND, out);
}

/* Makes one directory, or finds it there. Returns 0 or an errno. */
static int make_one_dir(const char *path) {
    if (mkdir(path, 0777) == 0) {
        return 0;
    }
    int err = errno;
    struct stat st;
    /* Also asked after other errors: a parent may be on a disk that is read-only. */
    return err != ENOENT && stat(path, &st) == 0 && S_ISDIR(st.st_mode) ? 0 : err;
}

/* Makes a directory with the parents it needs. One that is there already is fine. */
uint8_t axon_fs_make_dir(const char *path, int64_t path_len, axon_str_t *out) {
    size_t len = (size_t)path_len;
    char *cpath = axon_c_string(path, path_len);
    int err = cpath != nullptr ? make_one_dir(cpath) : errno;
    if (err == ENOENT) {
        err = len == 0 ? ENOENT : 0;
        for (size_t i = 1; i < (size_t)path_len && err == 0; i++) {
            if (cpath[i] == '/') {
                cpath[i] = '\0';
                err = make_one_dir(cpath);
                cpath[i] = '/';
                len = err != 0 ? i : len;
            }
        }
        err = err == 0 ? make_one_dir(cpath) : err;
    }
    free(cpath);
    return err == 0 ? done(out) : fail_path(path, len, err, out);
}

uint8_t axon_fs_rename(const char *from, int64_t from_len, const char *to, int64_t to_len,
                       axon_str_t *out) {
    char *cfrom = axon_c_string(from, from_len);
    char *cto = cfrom != nullptr ? axon_c_string(to, to_len) : nullptr;
    int err = cto == nullptr || rename(cfrom, cto) != 0 ? errno : 0;
    free(cfrom);
    free(cto);
    if (err == 0) {
        return done(out);
    }
    /* The system does not say which of the two it is about. */
    static const char arrow[] = " -> ";
    size_t len = (size_t)from_len + sizeof arrow - 1 + (size_t)to_len;
    char *both = checked(malloc(len));
    char *end = mempcpy(both, from_len > 0 ? from : "", (size_t)from_len);
    end = mempcpy(end, arrow, sizeof arrow - 1);
    (void)mempcpy(end, to_len > 0 ? to : "", (size_t)to_len);
    uint8_t failed = fail_path(both, len, err, out);
    free(both);
    return failed;
}

/* Copies the rest of `in` to `to`. Returns 0 or an errno, and whether reading gave it. */
static int copy_rest(int in, int to, bool *reading) {
    static constexpr size_t PART = (size_t)1 << 30;
    /* The system copies, where it can. Any problem shows again below. */
    while (copy_file_range(in, nullptr, to, nullptr, PART, 0) > 0) {
    }
    static constexpr size_t SIZE = 65536;
    char *buf = checked(malloc(SIZE));
    int err = 0;
    *reading = false;
    while (err == 0) {
        ssize_t n = read(in, buf, SIZE);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            err = errno;
            *reading = true;
        }
        if (n <= 0) {
            break;
        }
        err = write_all(to, buf, (size_t)n);
    }
    free(buf);
    return err;
}

/* Opens the file to copy to, empty and with the permissions of the one it comes from.
 * Returns 0 with -1 in `fd` when it is that one, or an errno. */
static int open_copy(const char *path, const struct stat *from, int *fd) {
    bool regular = S_ISREG(from->st_mode);
    mode_t mode = regular ? from->st_mode & 0777 : 0666;
    *fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, mode);
    struct stat st;
    if (*fd < 0 || fstat(*fd, &st) != 0) {
        return errno;
    }
    if (st.st_dev == from->st_dev && st.st_ino == from->st_ino) {
        (void)close(*fd);
        *fd = -1;
        return 0;
    }
    if (!S_ISREG(st.st_mode)) {
        return 0;
    }
    /* Before there is anything in it that others may not read. */
    if (regular && (st.st_mode & 07777) != mode && fchmod(*fd, mode) != 0) {
        return errno;
    }
    return st.st_size > 0 && ftruncate(*fd, 0) != 0 ? errno : 0;
}

/* Copies a file with its permissions. Copying one to itself changes nothing. */
uint8_t axon_fs_copy(const char *from, int64_t from_len, const char *to, int64_t to_len,
                     axon_str_t *out) {
    char *cfrom = axon_c_string(from, from_len);
    int in = cfrom != nullptr ? open(cfrom, O_RDONLY | O_CLOEXEC) : -1;
    struct stat st;
    int err = in < 0 || fstat(in, &st) != 0 ? errno : S_ISDIR(st.st_mode) ? EISDIR : 0;
    free(cfrom);
    bool about_from = true;
    if (err == 0) {
        char *cto = axon_c_string(to, to_len);
        int fd = -1;
        err = cto != nullptr ? open_copy(cto, &st, &fd) : errno;
        free(cto);
        about_from = false;
        if (err == 0 && fd >= 0) {
            err = copy_rest(in, fd, &about_from);
        }
        if (fd >= 0) {
            err = close_written(fd, err);
        }
    }
    if (in >= 0) {
        (void)close(in);
    }
    if (err == 0) {
        return done(out);
    }
    return about_from ? fail_path(from, (size_t)from_len, err, out)
                      : fail_path(to, (size_t)to_len, err, out);
}

/* Removes a file, a link, or an empty directory. */
uint8_t axon_fs_remove(const char *path, int64_t path_len, axon_str_t *out) {
    char *cpath = axon_c_string(path, path_len);
    int err = cpath == nullptr || remove(cpath) != 0 ? errno : 0;
    free(cpath);
    return err == 0 ? done(out) : fail_path(path, (size_t)path_len, err, out);
}

/* A directory being emptied. Its files are gone, and these are the ones in it. */
typedef struct {
    char **dirs;
    size_t count;
    dev_t dev;
    ino_t ino;
} level_t;

typedef struct {
    level_t *levels;
    size_t depth;
    size_t cap;
    int fd;          /* of the last level: the others are not open */
    const char *bad; /* the name in it that `err` is about, if it is not about itself */
    int err;
} remover_t;

static bool is_dots(const char *name) {
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
}

/* Removes what is in the open directory but for its directories, which it notes. */
static void remove_files(remover_t *r, level_t *level) {
    int fd = fcntl(r->fd, F_DUPFD_CLOEXEC, 0);
    DIR *dir = fd >= 0 ? fdopendir(fd) : nullptr;
    if (dir == nullptr) {
        r->err = errno;
        if (fd >= 0) {
            (void)close(fd);
        }
        return;
    }
    size_t cap = 0;
    while (r->err == 0) {
        errno = 0;
        const struct dirent *de = readdir(dir);
        if (de == nullptr) {
            r->err = errno;
            break;
        }
        if (is_dots(de->d_name)) {
            continue;
        }
        int err = EISDIR;
        if (de->d_type != DT_DIR) {
            err = unlinkat(r->fd, de->d_name, 0) == 0 || errno == ENOENT ? 0 : errno;
        }
        if (err == 0) {
            continue;
        }
        if (level->count == cap) {
            cap = cap * 2 + 8;
            level->dirs = checked(realloc(level->dirs, cap * sizeof *level->dirs));
        }
        char *name = checked(strdup(de->d_name));
        level->dirs[level->count++] = name;
        if (err != EISDIR) {
            r->bad = name;
            r->err = err;
        }
    }
    (void)closedir(dir);
}

/* Goes into the directory `name` of the open one, or of the current one at first. */
static void enter(remover_t *r, const char *name) {
    int fd = openat(r->fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        r->err = errno;
        r->bad = name;
        if (fd >= 0) {
            (void)close(fd);
        }
        return;
    }
    if (r->depth > 0) {
        (void)close(r->fd);
    }
    r->fd = fd;
    if (r->depth == r->cap) {
        r->cap = r->cap * 2 + 8;
        r->levels = checked(realloc(r->levels, r->cap * sizeof *r->levels));
    }
    level_t *level = &r->levels[r->depth++];
    *level = (level_t){.dev = st.st_dev, .ino = st.st_ino};
    remove_files(r, level);
}

/* Goes back to the directory around the open one, if it still is the one it was. */
static void leave(remover_t *r) {
    const level_t *outer = &r->levels[r->depth - 2];
    int fd = openat(r->fd, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) {
        r->err = errno;
    } else if (st.st_dev != outer->dev || st.st_ino != outer->ino) {
        r->err = ESTALE; /* moved by someone else meanwhile */
    }
    if (r->err != 0) {
        if (fd >= 0) {
            (void)close(fd);
        }
        return;
    }
    (void)close(r->fd);
    r->fd = fd;
    free(r->levels[--r->depth].dirs);
}

/* The error of `r`, about the path that it is at. */
static uint8_t fail_removing(const remover_t *r, const char *root, axon_str_t *out) {
    size_t len = strlen(root);
    for (size_t i = 0; i + 1 < r->depth; i++) {
        const level_t *level = &r->levels[i];
        len += 1 + strlen(level->dirs[level->count - 1]);
    }
    bool named = r->bad != nullptr && r->depth > 0;
    len += named ? 1 + strlen(r->bad) : 0;
    char *path = checked(malloc(len + 1));
    char *end = stpcpy(path, root);
    for (size_t i = 0; i + 1 < r->depth; i++) {
        const level_t *level = &r->levels[i];
        *end++ = '/';
        end = stpcpy(end, level->dirs[level->count - 1]);
    }
    if (named) {
        *end++ = '/';
        (void)stpcpy(end, r->bad);
    }
    uint8_t failed = fail_path(path, len, r->err, out);
    free(path);
    return failed;
}

/*
 * Removes the directory `path` and all that is in it, by way of open
 * directories: a link that someone puts there meanwhile is not followed. Only
 * one of them is open at a time, so that a deep tree is no problem.
 */
static uint8_t remove_tree(const char *path, axon_str_t *out) {
    remover_t r = {.fd = AT_FDCWD};
    enter(&r, path);
    while (r.err == 0) {
        level_t *level = &r.levels[r.depth - 1];
        if (level->count > 0) {
            enter(&r, level->dirs[level->count - 1]);
            continue;
        }
        if (r.depth == 1) {
            r.err = rmdir(path) == 0 || errno == ENOENT ? 0 : errno;
            break;
        }
        leave(&r);
        if (r.err == 0) {
            level = &r.levels[r.depth - 1];
            char *name = level->dirs[level->count - 1];
            if (unlinkat(r.fd, name, AT_REMOVEDIR) != 0 && errno != ENOENT) {
                r.err = errno;
                r.bad = name;
                break;
            }
            free(name);
            level->count--;
        }
    }
    uint8_t ok = r.err == 0 ? done(out) : fail_removing(&r, path, out);
    for (size_t i = 0; i < r.depth; i++) {
        for (size_t k = 0; k < r.levels[i].count; k++) {
            free(r.levels[i].dirs[k]);
        }
        free(r.levels[i].dirs);
    }
    if (r.depth > 0) {
        (void)close(r.fd);
    }
    free(r.levels);
    return ok;
}

size_t axon_fs_removable(const char *path) {
    size_t end = strlen(path);
    while (end > 0 && path[end - 1] == '/') {
        end--;
    }
    size_t start = end;
    while (start > 0 && path[start - 1] != '/') {
        start--;
    }
    size_t len = end - start;
    bool dots = (len == 1 || len == 2) && strncmp(path + start, "..", len) == 0;
    return dots ? 0 : end;
}

/* Removes whatever is at `path`, a directory with all that is in it. Nothing there is fine. */
uint8_t axon_fs_remove_all(const char *path, int64_t path_len, axon_str_t *out) {
    char *cpath = axon_c_string(path, path_len);
    int err = cpath != nullptr ? 0 : errno;
    if (err == 0) {
        size_t len = axon_fs_removable(cpath);
        cpath[len] = '\0';
        err = len == 0 ? EINVAL : 0;
    }
    if (err == 0 && unlink(cpath) != 0 && errno != ENOENT) {
        err = errno;
    }
    uint8_t ok = err == EISDIR ? remove_tree(cpath, out)
                 : err == 0    ? done(out)
                               : fail_path(path, (size_t)path_len, err, out);
    free(cpath);
    return ok;
}
