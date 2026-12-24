#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

void vstore_maybe_crash(const char *inject_pt, const char *point) {
    if (point && inject_pt && strcmp(inject_pt, point) == 0) {
        fprintf(stderr, "[INJECT_CRASH] point=%s\n", point);
        fflush(stderr);
        _exit(137);
    }
}

uint64_t vstore_fnv1a(const unsigned char *buf, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)buf[i];
        h *= 1099511628211ULL;
    }
    return h;
}

int vstore_fsync_dir(const char *dir_path) {
    int dfd = open(dir_path, O_RDONLY | O_DIRECTORY);
    if (dfd < 0) return -1;
    int rc = fsync(dfd);
    close(dfd);
    return rc;
}

int vstore_lock_doc(const char *root, const char *doc_id, int *out_fd) {
    char p[PATH_MAX + 256];
    snprintf(p, sizeof(p), "%s/state/%s.lock", root, doc_id);
    int fd = open(p, O_CREAT | O_RDWR, 0644);
    if (fd < 0 || flock(fd, LOCK_EX) != 0) { if (fd >= 0) close(fd); return -1; }
    *out_fd = fd;
    return 0;
}

void vstore_unlock_doc(int fd) {
    if (fd >= 0) { flock(fd, LOCK_UN); close(fd); }
}

int vstore_read_all(const char *path, unsigned char **out, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END) != 0) { if (f) fclose(f); return -1; }
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return -1; }
    rewind(f);
    unsigned char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return -1; }
    size_t n = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (n != (size_t)sz) { free(buf); return -1; }
    buf[n] = '\0';
    *out = buf; *out_len = n;
    return 0;
}

int vstore_write_all(const char *path, const unsigned char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    size_t n = fwrite(data, 1, len, f);
    fclose(f);
    return (n == len) ? 0 : -1;
}

int vstore_atomic_write(const char *tmp_dir, const char *target_path, const char *target_dir,
                        const unsigned char *data, size_t len, const char *inject_pt,
                        const char *crash_before_rename) {
    char tmpl[PATH_MAX + 256];
    snprintf(tmpl, sizeof(tmpl), "%s/vstore.XXXXXX", tmp_dir);
    int fd = mkstemp(tmpl);
    if (fd < 0) return -1;

    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) { close(fd); unlink(tmpl); return -1; }
        off += (size_t)w;
    }
    if (fsync(fd) != 0 || close(fd) != 0) { unlink(tmpl); return -1; }

    vstore_maybe_crash(inject_pt, crash_before_rename);
    if (rename(tmpl, target_path) != 0) { unlink(tmpl); return -1; }
    return vstore_fsync_dir(target_dir);
}
