#define _POSIX_C_SOURCE 200809L
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void vstore_maybe_crash(const char *inject_pt, const char *point);
uint64_t vstore_fnv1a(const unsigned char *buf, size_t len);
int vstore_fsync_dir(const char *dir_path);
int vstore_lock_doc(const char *root, const char *doc_id, int *out_fd);
void vstore_unlock_doc(int fd);
int vstore_read_all(const char *path, unsigned char **out, size_t *out_len);
int vstore_write_all(const char *path, const unsigned char *data, size_t len);
int vstore_atomic_write(const char *tmp_dir, const char *target_path, const char *target_dir,
                        const unsigned char *data, size_t len, const char *inject_pt,
                        const char *crash_before_rename);

static const char *g_inject = NULL;

static long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static int ensure_dir(const char *p) { return (mkdir(p, 0755) == 0 || errno == EEXIST) ? 0 : -1; }
static int valid_id(const char *id) { return id && *id && !strstr(id, "..") && !strchr(id, '/') && !strchr(id, '\\'); }

static int read_meta(const char *p, char *blob, size_t bsz, char *exp, size_t esz, unsigned long *ver) {
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    char k[64], v[128];
    blob[0] = exp[0] = '\0';
    if (ver) *ver = 0;
    while (fscanf(f, "%63s %127s", k, v) == 2) {
        if (strcmp(k, "version") == 0 && ver) *ver = strtoul(v, NULL, 10);
        else if (strcmp(k, "blob") == 0) snprintf(blob, bsz, "%s", v);
        else if (strcmp(k, "checksum") == 0) snprintf(exp, esz, "%s", v);
    }
    fclose(f);
    return (blob[0] && exp[0]) ? 0 : -1;
}

static int cmd_init(const char *root) {
    long long t0 = now_ns();
    const char *subs[] = {"blobs", "manifests", "tmp", "backups", "state"};
    if (ensure_dir(root) != 0) return 1;
    for (size_t i = 0; i < 5; i++) {
        char d[PATH_MAX + 256];
        snprintf(d, sizeof(d), "%s/%s", root, subs[i]);
        if (ensure_dir(d) != 0) return 1;
    }
    vstore_maybe_crash(g_inject, "after_init");
    printf("{\"cmd\":\"init\",\"status\":\"ok\",\"elapsed_ns\":%lld}\n", now_ns() - t0);
    return 0;
}

static int cmd_put(const char *root, const char *doc, const char *src) {
    long long t0 = now_ns();
    int lfd = -1;
    if (vstore_lock_doc(root, doc, &lfd) != 0) return 1;

    unsigned char *buf = NULL; size_t len = 0;
    if (vstore_read_all(src, &buf, &len) != 0) { vstore_unlock_doc(lfd); return 1; }

    uint64_t h = vstore_fnv1a(buf, len);
    char bdir[PATH_MAX + 256], tdir[PATH_MAX + 256], bpath[PATH_MAX + 256];
    snprintf(bdir, sizeof(bdir), "%s/blobs", root);
    snprintf(tdir, sizeof(tdir), "%s/tmp", root);
    snprintf(bpath, sizeof(bpath), "%s/%016llx.blob", bdir, (unsigned long long)h);
    if (vstore_atomic_write(tdir, bpath, bdir, buf, len, g_inject, NULL) != 0) {
        free(buf); vstore_unlock_doc(lfd); return 1;
    }

    char mdir[PATH_MAX + 256], mpath[PATH_MAX + 256], meta[512], bname[128], exp[128];
    snprintf(mdir, sizeof(mdir), "%s/manifests", root);
    snprintf(mpath, sizeof(mpath), "%s/%s.meta", mdir, doc);
    unsigned long ver = 1, old_v = 0;
    if (read_meta(mpath, bname, sizeof(bname), exp, sizeof(exp), &old_v) == 0) ver = old_v + 1;

    int mlen = snprintf(meta, sizeof(meta), "doc %s\nversion %lu\nblob %016llx.blob\nsize %zu\nchecksum %016llx\n",
                        doc, ver, (unsigned long long)h, len, (unsigned long long)h);
    int rc = vstore_atomic_write(tdir, mpath, mdir, (const unsigned char *)meta, (size_t)mlen,
                                 g_inject, "before_rename_manifest");
    free(buf);
    vstore_unlock_doc(lfd);
    if (rc != 0) return 1;

    printf("{\"cmd\":\"put\",\"doc\":\"%s\",\"version\":%lu,\"elapsed_ns\":%lld}\n", doc, ver, now_ns() - t0);
    return 0;
}

static int cmd_verify(const char *root, const char *doc, int print_content) {
    char mpath[PATH_MAX + 256], bpath[PATH_MAX + 256], bname[128], exp[128], act[64];
    snprintf(mpath, sizeof(mpath), "%s/manifests/%s.meta", root, doc);
    if (read_meta(mpath, bname, sizeof(bname), exp, sizeof(exp), NULL) != 0) {
        printf("{\"doc\":\"%s\",\"status\":\"MISSING_MANIFEST\"}\n", doc); return 1;
    }
    unsigned char *buf = NULL; size_t len = 0;
    snprintf(bpath, sizeof(bpath), "%s/blobs/%s", root, bname);
    if (vstore_read_all(bpath, &buf, &len) != 0) {
        printf("{\"doc\":\"%s\",\"status\":\"MISSING_BLOB\"}\n", doc); return 1;
    }
    snprintf(act, sizeof(act), "%016llx", (unsigned long long)vstore_fnv1a(buf, len));
    if (strcmp(act, exp) != 0) {
        free(buf);
        printf("{\"doc\":\"%s\",\"status\":\"CORRUPTED\"}\n", doc); return 1;
    }
    if (print_content) fwrite(buf, 1, len, stdout);
    else printf("{\"doc\":\"%s\",\"status\":\"OK\"}\n", doc);
    free(buf);
    return 0;
}

static int cmd_recover(const char *root) {
    char tdir[PATH_MAX + 256];
    snprintf(tdir, sizeof(tdir), "%s/tmp", root);
    DIR *d = opendir(tdir);
    int n = 0;
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            char fp[PATH_MAX + 512];
            snprintf(fp, sizeof(fp), "%s/%s", tdir, e->d_name);
            if (unlink(fp) == 0) n++;
        }
        closedir(d);
        vstore_fsync_dir(tdir);
    }
    printf("{\"cmd\":\"recover\",\"removed_tmp\":%d}\n", n);
    return 0;
}

static int cmd_export(const char *root, const char *doc, const char *out_dir) {
    ensure_dir(out_dir);
    char msrc[PATH_MAX + 256], mdst[PATH_MAX + 256], bname[128], exp[128];
    snprintf(msrc, sizeof(msrc), "%s/manifests/%s.meta", root, doc);
    if (read_meta(msrc, bname, sizeof(bname), exp, sizeof(exp), NULL) != 0) return 1;
    unsigned char *mb = NULL, *bb = NULL; size_t ml = 0, bl = 0;
    char bsrc[PATH_MAX + 256], bdst[PATH_MAX + 256];
    snprintf(bsrc, sizeof(bsrc), "%s/blobs/%s", root, bname);
    snprintf(mdst, sizeof(mdst), "%s/%s.meta", out_dir, doc);
    snprintf(bdst, sizeof(bdst), "%s/%s", out_dir, bname);
    if (vstore_read_all(msrc, &mb, &ml) != 0 || vstore_read_all(bsrc, &bb, &bl) != 0) return 1;
    int ok = (vstore_write_all(mdst, mb, ml) == 0 && vstore_write_all(bdst, bb, bl) == 0);
    free(mb); free(bb);
    printf("{\"cmd\":\"export\",\"status\":\"%s\"}\n", ok ? "ok" : "err");
    return ok ? 0 : 1;
}

static int cmd_restore(const char *root, const char *doc, const char *in_dir) {
    char msrc[PATH_MAX + 256], bsrc[PATH_MAX + 256], bname[128], exp[128], act[64];
    snprintf(msrc, sizeof(msrc), "%s/%s.meta", in_dir, doc);
    if (read_meta(msrc, bname, sizeof(bname), exp, sizeof(exp), NULL) != 0) return 1;
    snprintf(bsrc, sizeof(bsrc), "%s/%s", in_dir, bname);
    unsigned char *bb = NULL, *mb = NULL; size_t bl = 0, ml = 0;
    if (vstore_read_all(bsrc, &bb, &bl) != 0) return 1;
    snprintf(act, sizeof(act), "%016llx", (unsigned long long)vstore_fnv1a(bb, bl));
    if (strcmp(act, exp) != 0 || vstore_read_all(msrc, &mb, &ml) != 0) { free(bb); return 1; }

    char bdir[PATH_MAX + 256], bdst[PATH_MAX + 256], mdir[PATH_MAX + 256], mdst[PATH_MAX + 256], tdir[PATH_MAX + 256];
    snprintf(tdir, sizeof(tdir), "%s/tmp", root);
    snprintf(bdir, sizeof(bdir), "%s/blobs", root); snprintf(bdst, sizeof(bdst), "%s/%s", bdir, bname);
    snprintf(mdir, sizeof(mdir), "%s/manifests", root); snprintf(mdst, sizeof(mdst), "%s/%s.meta", mdir, doc);
    int ok = (vstore_atomic_write(tdir, bdst, bdir, bb, bl, NULL, NULL) == 0 &&
              vstore_atomic_write(tdir, mdst, mdir, mb, ml, NULL, NULL) == 0);
    free(bb); free(mb);
    printf("{\"cmd\":\"restore\",\"status\":\"%s\"}\n", ok ? "ok" : "err");
    return ok ? 0 : 1;
}

int main(int argc, char **argv) {
    const char *root = NULL, *cmd = NULL, *doc = NULL, *arg = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--store-dir") == 0 && i + 1 < argc) root = argv[++i];
        else if (strcmp(argv[i], "--inject") == 0 && i + 1 < argc) g_inject = argv[++i];
        else if (!cmd) cmd = argv[i];
        else if (!doc) doc = argv[i];
        else if (!arg) arg = argv[i];
    }
    if (!root || !cmd) return 2;
    if (strcmp(cmd, "init") == 0) return cmd_init(root);
    if (strcmp(cmd, "recover") == 0) return cmd_recover(root);
    if (!valid_id(doc)) { fprintf(stderr, "Invalid doc_id\n"); return 2; }
    if (strcmp(cmd, "put") == 0) return arg ? cmd_put(root, doc, arg) : 2;
    if (strcmp(cmd, "get") == 0) return cmd_verify(root, doc, 1);
    if (strcmp(cmd, "verify") == 0) return cmd_verify(root, doc, 0);
    if (strcmp(cmd, "export") == 0) return arg ? cmd_export(root, doc, arg) : 2;
    if (strcmp(cmd, "restore") == 0) return arg ? cmd_restore(root, doc, arg) : 2;
    return 2;
}
