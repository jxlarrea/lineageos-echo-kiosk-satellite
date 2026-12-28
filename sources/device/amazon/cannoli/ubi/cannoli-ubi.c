/*
 * SPDX-FileCopyrightText: 2026 The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * Static UBI volume management and OTA flasher for the Echo Dot (5th gen).
 *
 * Used both inside TWRP (packed into the OTA zip as install/bin/cannoli-ubi)
 * and as a PID 1 tmpfs flasher on reboot,ota after SystemUpdate has verified
 * the signed OTA package in /mnt/biscuit-ota/update.zip.
 *
 * Slot B (boot_b and uboot_b) holds the headless TWRP recovery installed
 * during unlock and is rejected as a write target here.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <linux/loop.h>
#include <mtd/ubi-user.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <zlib.h>

#define UBI_SYS_DIR "/sys/class/ubi"
#define UBI_CTRL_DEV "/dev/ubi0"
#define DEFAULT_MIN_SYSTEM_BYTES 189665280LL /* 735 * 258048 B */
#define REQUIRED_BOOT_A_LEBS 53              /* U-Boot reads full bootimage_size (53 LEBs) */
#define MISC_ABB_OFFSET 0x360
#define SQUASHFS_MAGIC_LE 0x73717368U        /* "hsqs" */
#define FIT_MAGIC_LE 0xedfe0dd0U             /* 0xd00dfeed big-endian */

/* Compact SHA-256 implementation for readback verification ---------------- */

struct sha256_ctx {
    uint32_t state[8];
    uint64_t count;
    uint8_t buf[64];
};

static const uint32_t kSha256K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U,
    0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U,
    0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU,
    0x5b9cca4fU, 0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

static inline uint32_t rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32 - n));
}

static void sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + kSha256K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

static void sha256_init(struct sha256_ctx* ctx) {
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->count = 0;
}

static void sha256_update(struct sha256_ctx* ctx, const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    size_t idx = (size_t)(ctx->count & 63);
    ctx->count += len;
    if (idx > 0) {
        size_t fill = 64 - idx;
        if (len < fill) {
            memcpy(ctx->buf + idx, p, len);
            return;
        }
        memcpy(ctx->buf + idx, p, fill);
        sha256_transform(ctx->state, ctx->buf);
        p += fill;
        len -= fill;
    }
    while (len >= 64) {
        sha256_transform(ctx->state, p);
        p += 64;
        len -= 64;
    }
    if (len > 0) {
        memcpy(ctx->buf, p, len);
    }
}

static void sha256_final(struct sha256_ctx* ctx, uint8_t out[32]) {
    uint64_t bits = ctx->count * 8;
    uint8_t pad = 0x80;
    sha256_update(ctx, &pad, 1);
    pad = 0;
    while ((ctx->count & 63) != 56) {
        sha256_update(ctx, &pad, 1);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++) {
        len_be[i] = (uint8_t)(bits >> ((7 - i) * 8));
    }
    sha256_update(ctx, len_be, 8);
    for (int i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)ctx->state[i];
    }
}

/* Logging ----------------------------------------------------------------- */

static FILE* g_log = NULL;
static int g_kmsg_fd = -1;
static char g_last_err[256];

static void log_msg(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    fprintf(stdout, "%s\n", line);
    fflush(stdout);

    if (g_log) {
        fprintf(g_log, "%s\n", line);
        fflush(g_log);
    }
    if (g_kmsg_fd >= 0) {
        char kbuf[560];
        int n = snprintf(kbuf, sizeof(kbuf), "<6>cannoli-ota: %s\n", line);
        if (n > 0) (void)write(g_kmsg_fd, kbuf, (size_t)n < sizeof(kbuf) ? (size_t)n : sizeof(kbuf));
    }
}

static int fail_msg(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_err, sizeof(g_last_err), fmt, ap);
    va_end(ap);
    fprintf(stderr, "cannoli-ubi: %s\n", g_last_err);
    if (g_log) {
        fprintf(g_log, "ERROR: %s\n", g_last_err);
        fflush(g_log);
    }
    if (g_kmsg_fd >= 0) {
        char kbuf[320];
        int n = snprintf(kbuf, sizeof(kbuf), "<3>cannoli-ota: ERROR: %s\n", g_last_err);
        if (n > 0) (void)write(g_kmsg_fd, kbuf, (size_t)n < sizeof(kbuf) ? (size_t)n : sizeof(kbuf));
    }
    return -1;
}

/* UBI sysfs helpers ------------------------------------------------------- */

struct ubi_vol_info {
    int vol_id;
    int64_t reserved_ebs;
    int64_t usable_eb_size;
    int64_t data_bytes;
    char dev_node[64];
};

static bool is_allowed_write_volume(const char* name) {
    return strcmp(name, "system_a") == 0 || strcmp(name, "boot_a") == 0 ||
           strcmp(name, "userdata") == 0 || strcmp(name, "cache") == 0;
}

static int read_sysfs_str(const char* path, char* out, size_t out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, out, out_len - 1);
    close(fd);
    if (n < 0) return -1;
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r')) n--;
    out[n] = '\0';
    return 0;
}

static int read_sysfs_i64(const char* path, int64_t* out) {
    char buf[64];
    if (read_sysfs_str(path, buf, sizeof(buf)) < 0) return -1;
    char* end = NULL;
    errno = 0;
    long long v = strtoll(buf, &end, 10);
    if (errno != 0 || end == buf || *end != '\0') return -1;
    *out = (int64_t)v;
    return 0;
}

static int find_ubi_volume(const char* target_name, struct ubi_vol_info* info) {
    DIR* dir = opendir(UBI_SYS_DIR);
    if (!dir) return fail_msg("cannot open %s: %s", UBI_SYS_DIR, strerror(errno));

    struct dirent* de;
    while ((de = readdir(dir)) != NULL) {
        int id = -1;
        char extra = '\0';
        if (sscanf(de->d_name, "ubi0_%d%c", &id, &extra) != 1 || id < 0) continue;

        char path[PATH_MAX];
        char name[128];
        snprintf(path, sizeof(path), "%s/%s/name", UBI_SYS_DIR, de->d_name);
        if (read_sysfs_str(path, name, sizeof(name)) < 0) continue;
        if (strcmp(name, target_name) != 0) continue;

        memset(info, 0, sizeof(*info));
        info->vol_id = id;
        snprintf(info->dev_node, sizeof(info->dev_node), "/dev/ubi0_%d", id);

        snprintf(path, sizeof(path), "%s/%s/reserved_ebs", UBI_SYS_DIR, de->d_name);
        if (read_sysfs_i64(path, &info->reserved_ebs) < 0) {
            closedir(dir);
            return fail_msg("cannot read reserved_ebs for %s", target_name);
        }
        snprintf(path, sizeof(path), "%s/%s/usable_eb_size", UBI_SYS_DIR, de->d_name);
        if (read_sysfs_i64(path, &info->usable_eb_size) < 0) {
            closedir(dir);
            return fail_msg("cannot read usable_eb_size for %s", target_name);
        }
        snprintf(path, sizeof(path), "%s/%s/data_bytes", UBI_SYS_DIR, de->d_name);
        read_sysfs_i64(path, &info->data_bytes);

        closedir(dir);
        return 0;
    }
    closedir(dir);
    return -ENOENT;
}

static int remove_ubiblock_if_present(const struct ubi_vol_info* vol, int retries) {
    char blk_sys[PATH_MAX];
    snprintf(blk_sys, sizeof(blk_sys), "/sys/class/block/ubiblock0_%d", vol->vol_id);
    if (access(blk_sys, F_OK) != 0) return 0;

    for (int attempt = 0; attempt <= retries; attempt++) {
        int fd = open(vol->dev_node, O_RDONLY | O_CLOEXEC);
        if (fd < 0) return fail_msg("cannot open %s: %s", vol->dev_node, strerror(errno));
        int rc = ioctl(fd, UBI_IOCVOLRMBLK, 0);
        int saved = errno;
        close(fd);
        if (rc == 0 || saved == ENODEV || saved == ENOENT) return 0;
        if (attempt < retries && saved == EBUSY) {
            usleep(100000);
            continue;
        }
        return fail_msg("cannot detach ubiblock0_%d: %s", vol->vol_id, strerror(saved));
    }
    return -1;
}

static int do_rmvol(const char* name) {
    if (strcmp(name, "system_b") != 0) {
        return fail_msg("refusing to remove volume %s (only system_b may be removed)", name);
    }
    struct ubi_vol_info vol;
    int rc = find_ubi_volume(name, &vol);
    if (rc == -ENOENT) return 0;
    if (rc < 0) return rc;

    if (remove_ubiblock_if_present(&vol, 10) < 0) return -1;

    int ubi_fd = open(UBI_CTRL_DEV, O_RDWR | O_CLOEXEC);
    if (ubi_fd < 0) return fail_msg("cannot open %s: %s", UBI_CTRL_DEV, strerror(errno));
    int32_t id = vol.vol_id;
    rc = ioctl(ubi_fd, UBI_IOCRMVOL, &id);
    int saved = errno;
    close(ubi_fd);
    if (rc < 0) return fail_msg("UBI_IOCRMVOL(%s) failed: %s", name, strerror(saved));
    log_msg("Removed UBI volume %s (id %d, %" PRId64 " LEBs freed)", name, vol.vol_id,
            vol.reserved_ebs);
    return 0;
}

static int do_rsvol(const char* name, int64_t bytes) {
    if (strcmp(name, "system_a") != 0 && strcmp(name, "boot_a") != 0 &&
        strcmp(name, "userdata") != 0) {
        return fail_msg("refusing to resize volume %s", name);
    }
    struct ubi_vol_info vol;
    if (find_ubi_volume(name, &vol) < 0) return fail_msg("volume %s not found", name);

    int64_t cur = vol.reserved_ebs * vol.usable_eb_size;
    int64_t target_lebs = (bytes + vol.usable_eb_size - 1) / vol.usable_eb_size;
    if (target_lebs == vol.reserved_ebs) return 0;

    int ubi_fd = open(UBI_CTRL_DEV, O_RDWR | O_CLOEXEC);
    if (ubi_fd < 0) return fail_msg("cannot open %s: %s", UBI_CTRL_DEV, strerror(errno));
    struct ubi_rsvol_req req;
    memset(&req, 0, sizeof(req));
    req.vol_id = vol.vol_id;
    req.bytes = target_lebs * vol.usable_eb_size;
    int rc = ioctl(ubi_fd, UBI_IOCRSVOL, &req);
    int saved = errno;
    close(ubi_fd);
    if (rc < 0) {
        return fail_msg("UBI_IOCRSVOL(%s, %" PRId64 " -> %" PRId64 ") failed: %s", name, cur,
                        (int64_t)req.bytes, strerror(saved));
    }
    log_msg("Resized UBI volume %s: %" PRId64 " -> %" PRId64 " LEBs (%" PRId64 " bytes)", name,
            vol.reserved_ebs, target_lebs, (int64_t)req.bytes);
    return 0;
}

static int do_truncate(const char* name) {
    if (strcmp(name, "userdata") != 0 && strcmp(name, "cache") != 0) {
        return fail_msg("refusing to truncate volume %s", name);
    }
    struct ubi_vol_info vol;
    if (find_ubi_volume(name, &vol) < 0) return fail_msg("volume %s not found", name);

    int fd = open(vol.dev_node, O_RDWR | O_CLOEXEC);
    if (fd < 0) return fail_msg("cannot open %s: %s", vol.dev_node, strerror(errno));
    int64_t zero = 0;
    int rc = ioctl(fd, UBI_IOCVOLUP, &zero);
    int saved = errno;
    close(fd);
    if (rc < 0) return fail_msg("UBI_IOCVOLUP(%s, 0) failed: %s", name, strerror(saved));
    log_msg("Cleared UBI volume %s for clean UBIFS auto-format", name);
    return 0;
}

static bool is_mountpoint(const char* path) {
    struct stat st_path, st_root;
    if (stat(path, &st_path) < 0 || stat("/", &st_root) < 0) return false;
    return st_path.st_dev != st_root.st_dev;
}

static int do_ensure_cache(void) {
    if (is_mountpoint("/cache")) return 0;

    bool opened_kmsg = false;
    if (g_kmsg_fd < 0) {
        g_kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
        opened_kmsg = (g_kmsg_fd >= 0);
    }

    int rc = 0;
    if (mount("ubi0:cache", "/cache", "ubifs", MS_NOATIME | MS_NOSUID | MS_NODEV, "") < 0) {
        int first_err = errno;
        log_msg("ubi0:cache mount failed (%s), clearing cache volume for UBIFS auto-format",
                strerror(first_err));
        if (do_truncate("cache") == 0 &&
            mount("ubi0:cache", "/cache", "ubifs", MS_NOATIME | MS_NOSUID | MS_NODEV, "") == 0) {
            log_msg("Formatted and mounted ubi0:cache on /cache");
        } else {
            int ubifs_err = errno;
            if (mount("tmpfs", "/cache", "tmpfs", MS_NOATIME | MS_NOSUID | MS_NODEV,
                      "size=16777216,mode=0770,uid=1000,gid=2001") == 0) {
                log_msg("ubi0:cache unavailable (%s), mounted tmpfs fallback on /cache",
                        strerror(ubifs_err));
            } else {
                rc = fail_msg("cannot mount ubi0:cache (%s) or tmpfs fallback (%s)",
                              strerror(ubifs_err), strerror(errno));
            }
        }
    }

    if (rc == 0) {
        (void)chown("/cache", 1000, 2001); /* system:cache */
        (void)chmod("/cache", 0770);
    }

    if (opened_kmsg) {
        close(g_kmsg_fd);
        g_kmsg_fd = -1;
    }
    return rc;
}

static int do_slot(void) {
    struct ubi_vol_info misc;
    if (find_ubi_volume("misc", &misc) < 0) return fail_msg("misc volume missing");

    int fd = open(misc.dev_node, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail_msg("cannot open %s: %s", misc.dev_node, strerror(errno));
    uint8_t abb[8];
    ssize_t n = pread(fd, abb, sizeof(abb), MISC_ABB_OFFSET);
    int saved = errno;
    close(fd);
    if (n != (ssize_t)sizeof(abb)) {
        return fail_msg("cannot read misc ABB metadata: %s",
                        n < 0 ? strerror(saved) : "short read");
    }
    if (abb[0] != 0x00 || abb[1] != 'A' || abb[2] != 'B' || abb[3] != 'B') {
        return fail_msg("invalid misc ABB magic: %02x %02x %02x %02x", abb[0], abb[1], abb[2],
                        abb[3]);
    }
    unsigned int prio_a = abb[5] & 0x0fU;
    unsigned int tries_a = (abb[5] >> 4) & 0x07U;
    unsigned int ok_a = (abb[5] >> 7) & 0x01U;
    unsigned int prio_b = abb[6] & 0x0fU;
    unsigned int tries_b = (abb[6] >> 4) & 0x07U;
    unsigned int ok_b = (abb[6] >> 7) & 0x01U;
    const char* active = (prio_b > prio_a && (ok_b || tries_b > 0)) ? "b" : "a";
    printf("active=%s slot_a=%u/%u/%u slot_b=%u/%u/%u\n", active, prio_a, tries_a, ok_a, prio_b,
           tries_b, ok_b);
    return 0;
}

static int do_set_slot(const char* slot) {
    bool want_b;
    if (strcmp(slot, "a") == 0 || strcmp(slot, "_a") == 0 || strcmp(slot, "0") == 0) {
        want_b = false;
    } else if (strcmp(slot, "b") == 0 || strcmp(slot, "_b") == 0 || strcmp(slot, "1") == 0) {
        want_b = true;
    } else {
        return fail_msg("unknown slot '%s' (expected a or b)", slot);
    }

    struct ubi_vol_info misc;
    if (find_ubi_volume("misc", &misc) < 0) return fail_msg("misc volume missing");
    if (misc.usable_eb_size < MISC_ABB_OFFSET + 8) {
        return fail_msg("misc LEB size too small: %" PRId64, misc.usable_eb_size);
    }

    size_t leb_len = (size_t)misc.usable_eb_size;
    uint8_t* leb = malloc(leb_len);
    if (!leb) return fail_msg("out of memory");
    memset(leb, 0xff, leb_len);

    int fd = open(misc.dev_node, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        int saved = errno;
        free(leb);
        return fail_msg("cannot open %s: %s", misc.dev_node, strerror(saved));
    }

    size_t total_read = 0;
    while (total_read < leb_len) {
        ssize_t r = read(fd, leb + total_read, leb_len - total_read);
        if (r < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            close(fd);
            free(leb);
            return fail_msg("cannot read %s: %s", misc.dev_node, strerror(saved));
        }
        if (r == 0) break;
        total_read += (size_t)r;
    }

    const uint8_t desired[8] = {
        0x00, 'A', 'B', 'B', 0x01,
        want_b ? 0xfe : 0xff,
        want_b ? 0xff : 0xfe,
        0x00,
    };

    if (memcmp(leb + MISC_ABB_OFFSET, desired, sizeof(desired)) == 0) {
        close(fd);
        free(leb);
        log_msg("Active boot slot in misc is already _%s", want_b ? "b" : "a");
        return 0;
    }

    memcpy(leb + MISC_ABB_OFFSET, desired, sizeof(desired));

    size_t write_len = MISC_ABB_OFFSET + sizeof(desired);
    for (size_t i = leb_len; i > write_len; i--) {
        if (leb[i - 1] != 0xff) {
            write_len = i;
            break;
        }
    }
    write_len = (write_len + 4095U) & ~4095U;
    if (write_len > leb_len) write_len = leb_len;

    struct ubi_leb_change_req req;
    memset(&req, 0, sizeof(req));
    req.lnum = 0;
    req.bytes = (int32_t)write_len;
    req.dtype = 3;

    if (ioctl(fd, UBI_IOCEBCH, &req) < 0) {
        int saved = errno;
        close(fd);
        free(leb);
        return fail_msg("UBI_IOCEBCH(misc) failed: %s", strerror(saved));
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        int saved = errno;
        close(fd);
        free(leb);
        return fail_msg("lseek(misc) failed: %s", strerror(saved));
    }

    size_t written = 0;
    while (written < write_len) {
        ssize_t w = write(fd, leb + written, write_len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            int saved = errno;
            close(fd);
            free(leb);
            return fail_msg("write(misc) failed: %s", strerror(saved));
        }
        written += (size_t)w;
    }
    close(fd);
    free(leb);

    int vfd = open(misc.dev_node, O_RDONLY | O_CLOEXEC);
    if (vfd < 0) return fail_msg("cannot reopen %s: %s", misc.dev_node, strerror(errno));
    uint8_t check[8];
    ssize_t vn = pread(vfd, check, sizeof(check), MISC_ABB_OFFSET);
    close(vfd);
    if (vn != (ssize_t)sizeof(check) || memcmp(check, desired, sizeof(desired)) != 0) {
        return fail_msg("misc ABB readback mismatch after setting slot _%s", want_b ? "b" : "a");
    }

    log_msg("Set active boot slot in misc to _%s", want_b ? "b" : "a");
    return 0;
}

static int do_layout(int64_t min_system_bytes, bool wipe_data) {
    if (min_system_bytes < DEFAULT_MIN_SYSTEM_BYTES) {
        min_system_bytes = DEFAULT_MIN_SYSTEM_BYTES;
    }

    struct ubi_vol_info sys_b;
    bool had_sys_b = (find_ubi_volume("system_b", &sys_b) == 0);
    if (had_sys_b) {
        if (do_rmvol("system_b") < 0) return -1;
    }

    struct ubi_vol_info sys_a, userdata, boot_a;
    if (find_ubi_volume("system_a", &sys_a) < 0) return fail_msg("system_a volume missing");
    if (find_ubi_volume("userdata", &userdata) < 0) return fail_msg("userdata volume missing");

    int64_t leb_size = sys_a.usable_eb_size, avail_ebs = 0;
    if (leb_size <= 0 &&
        (read_sysfs_i64(UBI_SYS_DIR "/ubi0/eraseblock_size", &leb_size) < 0 || leb_size <= 0)) {
        return fail_msg("cannot read ubi0 eraseblock_size");
    }
    if (read_sysfs_i64(UBI_SYS_DIR "/ubi0/avail_eraseblocks", &avail_ebs) < 0) {
        return fail_msg("cannot read ubi0 avail_eraseblocks");
    }

    int64_t need_boot_ebs = 0;
    if (find_ubi_volume("boot_a", &boot_a) == 0 && boot_a.reserved_ebs < REQUIRED_BOOT_A_LEBS) {
        need_boot_ebs = REQUIRED_BOOT_A_LEBS - boot_a.reserved_ebs;
    }

    int64_t want_sys_ebs = (min_system_bytes + leb_size - 1) / leb_size;
    int64_t pool_ebs = sys_a.reserved_ebs + userdata.reserved_ebs + avail_ebs;
    int64_t want_data_ebs = pool_ebs - want_sys_ebs - need_boot_ebs;
    if (want_data_ebs < 300) {
        return fail_msg("insufficient UBI LEBs: pool=%" PRId64 " want_sys=%" PRId64, pool_ebs,
                        want_sys_ebs);
    }

    /* If userdata has to shrink, wipe and shrink userdata first. */
    if (want_data_ebs < userdata.reserved_ebs) {
        if (!wipe_data && !had_sys_b && need_boot_ebs == 0) {
            return fail_msg("shrinking userdata requires --wipe-data");
        }
        if (do_truncate("userdata") < 0) return -1;
        if (do_rsvol("userdata", want_data_ebs * leb_size) < 0) return -1;
    }

    if (need_boot_ebs > 0) {
        if (do_rsvol("boot_a", (int64_t)REQUIRED_BOOT_A_LEBS * leb_size) < 0) return -1;
    }

    if (want_sys_ebs != sys_a.reserved_ebs) {
        if (remove_ubiblock_if_present(&sys_a, 100) < 0) return -1;
        if (do_rsvol("system_a", want_sys_ebs * leb_size) < 0) return -1;
    }

    if (read_sysfs_i64(UBI_SYS_DIR "/ubi0/avail_eraseblocks", &avail_ebs) == 0 && avail_ebs > 0) {
        if (find_ubi_volume("userdata", &userdata) == 0) {
            int64_t expanded_ebs = userdata.reserved_ebs + avail_ebs;
            if (do_rsvol("userdata", expanded_ebs * leb_size) < 0) return -1;
        }
    }

    if (wipe_data) {
        if (do_truncate("userdata") < 0) return -1;
        if (do_truncate("cache") < 0) return -1;
    }
    return 0;
}

static int verify_volume_sha256(const struct ubi_vol_info* vol, int64_t size,
                                const uint8_t expected[32]) {
    int fd = open(vol->dev_node, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fail_msg("cannot reopen %s: %s", vol->dev_node, strerror(errno));

    uint8_t* buf = malloc(262144);
    if (!buf) {
        close(fd);
        return fail_msg("out of memory");
    }

    struct sha256_ctx ctx;
    sha256_init(&ctx);
    int64_t left = size;
    while (left > 0) {
        size_t chunk = left > 262144 ? 262144 : (size_t)left;
        ssize_t n = read(fd, buf, chunk);
        if (n <= 0) {
            int saved = errno;
            free(buf);
            close(fd);
            return fail_msg("readback of %s failed at %" PRId64 " left: %s", vol->dev_node, left,
                            n < 0 ? strerror(saved) : "unexpected EOF");
        }
        sha256_update(&ctx, buf, (size_t)n);
        left -= n;
    }
    free(buf);
    close(fd);

    uint8_t actual[32];
    sha256_final(&ctx, actual);
    if (memcmp(actual, expected, 32) != 0) {
        return fail_msg("SHA-256 readback mismatch on %s", vol->dev_node);
    }
    return 0;
}

static int do_update_fd(const char* name, int in_fd, int64_t bytes) {
    if (!is_allowed_write_volume(name)) {
        return fail_msg("refusing to write protected volume %s", name);
    }
    struct ubi_vol_info vol;
    if (find_ubi_volume(name, &vol) < 0) return fail_msg("volume %s not found", name);

    int64_t cap = vol.reserved_ebs * vol.usable_eb_size;
    if (bytes <= 0 || bytes > cap) {
        return fail_msg("image size %" PRId64 " exceeds %s capacity %" PRId64, bytes, name, cap);
    }
    if (strcmp(name, "system_a") == 0) {
        if (remove_ubiblock_if_present(&vol, 100) < 0) return -1;
    }

    int vol_fd = open(vol.dev_node, O_RDWR | O_CLOEXEC);
    if (vol_fd < 0) return fail_msg("cannot open %s: %s", vol.dev_node, strerror(errno));

    if (ioctl(vol_fd, UBI_IOCVOLUP, &bytes) < 0) {
        int saved = errno;
        close(vol_fd);
        return fail_msg("UBI_IOCVOLUP(%s, %" PRId64 ") failed: %s", name, bytes, strerror(saved));
    }

    uint8_t* buf = malloc(262144);
    if (!buf) {
        close(vol_fd);
        return fail_msg("out of memory");
    }

    struct sha256_ctx ctx;
    sha256_init(&ctx);
    int64_t left = bytes;
    while (left > 0) {
        size_t want = left > 262144 ? 262144 : (size_t)left;
        ssize_t r = read(in_fd, buf, want);
        if (r <= 0) {
            int saved = errno;
            free(buf);
            close(vol_fd);
            return fail_msg("short input for %s (%" PRId64 " left): %s", name, left,
                            r < 0 ? strerror(saved) : "EOF");
        }
        sha256_update(&ctx, buf, (size_t)r);
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(vol_fd, buf + off, (size_t)r - off);
            if (w <= 0) {
                int saved = errno;
                free(buf);
                close(vol_fd);
                return fail_msg("write to %s failed: %s", vol.dev_node, strerror(saved));
            }
            off += (size_t)w;
        }
        left -= r;
    }
    free(buf);
    fsync(vol_fd);
    close(vol_fd);

    uint8_t digest[32];
    sha256_final(&ctx, digest);
    if (verify_volume_sha256(&vol, bytes, digest) < 0) return -1;
    log_msg("Flashed and verified %s (%" PRId64 " bytes)", name, bytes);
    return 0;
}

/* ZIP streaming reader for system.img and boot.img ------------------------ */

struct zip_entry_loc {
    uint16_t method;
    uint64_t comp_size;
    uint64_t uncomp_size;
    uint64_t data_offset;
};

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int pread_full(int fd, void* buf, size_t len, off_t off) {
    uint8_t* p = (uint8_t*)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, off + (off_t)done);
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

static int find_zip_entry(int zip_fd, const char* target, struct zip_entry_loc* out) {
    struct stat st;
    if (fstat(zip_fd, &st) < 0 || st.st_size < 22) {
        return fail_msg("invalid zip file");
    }
    size_t tail_len = st.st_size > 65557 ? 65557 : (size_t)st.st_size;
    uint8_t* tail = malloc(tail_len);
    if (!tail) return fail_msg("out of memory");
    if (pread_full(zip_fd, tail, tail_len, st.st_size - (off_t)tail_len) < 0) {
        free(tail);
        return fail_msg("cannot read zip EOCD");
    }

    ssize_t eocd = -1;
    for (ssize_t i = (ssize_t)tail_len - 22; i >= 0; i--) {
        if (le32(tail + i) == 0x06054b50U) {
            eocd = i;
            break;
        }
    }
    if (eocd < 0) {
        free(tail);
        return fail_msg("zip EOCD signature not found");
    }

    uint16_t cd_entries = le16(tail + eocd + 10);
    uint32_t cd_size = le32(tail + eocd + 12);
    uint32_t cd_offset = le32(tail + eocd + 16);
    free(tail);

    if ((off_t)cd_offset + (off_t)cd_size > st.st_size) {
        return fail_msg("zip central directory out of bounds");
    }

    uint8_t* cd = malloc(cd_size);
    if (!cd) return fail_msg("out of memory");
    if (pread_full(zip_fd, cd, cd_size, (off_t)cd_offset) < 0) {
        free(cd);
        return fail_msg("cannot read zip central directory");
    }

    size_t pos = 0;
    size_t target_len = strlen(target);
    for (uint16_t i = 0; i < cd_entries && pos + 46 <= cd_size; i++) {
        if (le32(cd + pos) != 0x02014b50U) break;
        uint16_t method = le16(cd + pos + 10);
        uint32_t comp = le32(cd + pos + 20);
        uint32_t uncomp = le32(cd + pos + 24);
        uint16_t nlen = le16(cd + pos + 28);
        uint16_t elen = le16(cd + pos + 30);
        uint16_t clen = le16(cd + pos + 32);
        uint32_t lhoff = le32(cd + pos + 42);
        if (pos + 46 + nlen + elen + clen > cd_size) break;

        if (nlen == target_len && memcmp(cd + pos + 46, target, target_len) == 0) {
            free(cd);
            uint8_t lh[30];
            if (pread_full(zip_fd, lh, sizeof(lh), (off_t)lhoff) < 0 ||
                le32(lh) != 0x04034b50U) {
                return fail_msg("invalid zip local header for %s", target);
            }
            uint16_t lnlen = le16(lh + 26);
            uint16_t lelen = le16(lh + 28);
            out->method = method;
            out->comp_size = comp;
            out->uncomp_size = uncomp;
            out->data_offset = (uint64_t)lhoff + 30ULL + lnlen + lelen;
            if ((off_t)(out->data_offset + out->comp_size) > st.st_size) {
                return fail_msg("zip entry %s exceeds archive size", target);
            }
            return 0;
        }
        pos += 46 + nlen + elen + clen;
    }
    free(cd);
    return fail_msg("zip entry %s not found", target);
}

static int peek_zip_entry_magic(int zip_fd, const struct zip_entry_loc* loc, uint32_t* magic_le) {
    if (loc->uncomp_size < 4) return fail_msg("zip entry is shorter than 4 bytes");
    if (loc->method == 0) {
        uint8_t hdr[4];
        if (pread_full(zip_fd, hdr, 4, (off_t)loc->data_offset) < 0) {
            return fail_msg("cannot read stored entry magic");
        }
        *magic_le = le32(hdr);
        return 0;
    }
    if (loc->method != 8) {
        return fail_msg("unsupported zip compression method %u", loc->method);
    }

    uint8_t inbuf[512];
    uint8_t outbuf[16];
    size_t to_read = loc->comp_size < sizeof(inbuf) ? (size_t)loc->comp_size : sizeof(inbuf);
    if (pread_full(zip_fd, inbuf, to_read, (off_t)loc->data_offset) < 0) {
        return fail_msg("cannot read deflated entry header");
    }

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return fail_msg("inflateInit2 failed");
    zs.next_in = inbuf;
    zs.avail_in = (uInt)to_read;
    zs.next_out = outbuf;
    zs.avail_out = sizeof(outbuf);
    int zrc = inflate(&zs, Z_SYNC_FLUSH);
    size_t got = sizeof(outbuf) - zs.avail_out;
    inflateEnd(&zs);
    if ((zrc != Z_OK && zrc != Z_STREAM_END) || got < 4) {
        return fail_msg("cannot inflate entry magic");
    }
    *magic_le = le32(outbuf);
    return 0;
}

static int flash_zip_entry_to_ubi(int zip_fd, const struct zip_entry_loc* loc,
                                  const char* vol_name) {
    if (!is_allowed_write_volume(vol_name)) {
        return fail_msg("refusing to write protected volume %s", vol_name);
    }
    struct ubi_vol_info vol;
    if (find_ubi_volume(vol_name, &vol) < 0) return fail_msg("volume %s not found", vol_name);

    int64_t bytes = (int64_t)loc->uncomp_size;
    int64_t cap = vol.reserved_ebs * vol.usable_eb_size;
    if (bytes <= 0 || bytes > cap) {
        return fail_msg("%s image (%" PRId64 " B) exceeds UBI capacity (%" PRId64 " B)", vol_name,
                        bytes, cap);
    }
    if (strcmp(vol_name, "system_a") == 0) {
        if (remove_ubiblock_if_present(&vol, 100) < 0) return -1;
    }

    int vol_fd = open(vol.dev_node, O_RDWR | O_CLOEXEC);
    if (vol_fd < 0) return fail_msg("cannot open %s: %s", vol.dev_node, strerror(errno));

    if (ioctl(vol_fd, UBI_IOCVOLUP, &bytes) < 0) {
        int saved = errno;
        close(vol_fd);
        return fail_msg("UBI_IOCVOLUP(%s, %" PRId64 ") failed: %s", vol_name, bytes,
                        strerror(saved));
    }

    uint8_t* inbuf = malloc(262144);
    uint8_t* outbuf = malloc(262144);
    if (!inbuf || !outbuf) {
        free(inbuf);
        free(outbuf);
        close(vol_fd);
        return fail_msg("out of memory");
    }

    struct sha256_ctx sha;
    sha256_init(&sha);
    uint64_t comp_left = loc->comp_size;
    uint64_t out_written = 0;
    off_t cur_off = (off_t)loc->data_offset;

    if (loc->method == 0) {
        while (comp_left > 0) {
            size_t chunk = comp_left > 262144 ? 262144 : (size_t)comp_left;
            if (pread_full(zip_fd, inbuf, chunk, cur_off) < 0) {
                free(inbuf);
                free(outbuf);
                close(vol_fd);
                return fail_msg("zip read error while flashing %s", vol_name);
            }
            cur_off += (off_t)chunk;
            comp_left -= chunk;
            sha256_update(&sha, inbuf, chunk);
            size_t off = 0;
            while (off < chunk) {
                ssize_t w = write(vol_fd, inbuf + off, chunk - off);
                if (w <= 0) {
                    int saved = errno;
                    free(inbuf);
                    free(outbuf);
                    close(vol_fd);
                    return fail_msg("UBI write error on %s: %s", vol_name, strerror(saved));
                }
                off += (size_t)w;
            }
            out_written += chunk;
        }
    } else {
        z_stream zs;
        memset(&zs, 0, sizeof(zs));
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
            free(inbuf);
            free(outbuf);
            close(vol_fd);
            return fail_msg("inflateInit2 failed");
        }
        bool stream_end = false;
        while (!stream_end) {
            if (zs.avail_in == 0 && comp_left > 0) {
                size_t chunk = comp_left > 262144 ? 262144 : (size_t)comp_left;
                if (pread_full(zip_fd, inbuf, chunk, cur_off) < 0) {
                    inflateEnd(&zs);
                    free(inbuf);
                    free(outbuf);
                    close(vol_fd);
                    return fail_msg("zip read error while inflating %s", vol_name);
                }
                cur_off += (off_t)chunk;
                comp_left -= chunk;
                zs.next_in = inbuf;
                zs.avail_in = (uInt)chunk;
            }
            zs.next_out = outbuf;
            zs.avail_out = 262144;
            int zrc = inflate(&zs, Z_NO_FLUSH);
            if (zrc != Z_OK && zrc != Z_STREAM_END) {
                inflateEnd(&zs);
                free(inbuf);
                free(outbuf);
                close(vol_fd);
                return fail_msg("inflate failed on %s: %d", vol_name, zrc);
            }
            size_t produced = 262144 - zs.avail_out;
            if (produced > 0) {
                sha256_update(&sha, outbuf, produced);
                size_t off = 0;
                while (off < produced) {
                    ssize_t w = write(vol_fd, outbuf + off, produced - off);
                    if (w <= 0) {
                        int saved = errno;
                        inflateEnd(&zs);
                        free(inbuf);
                        free(outbuf);
                        close(vol_fd);
                        return fail_msg("UBI write error on %s: %s", vol_name, strerror(saved));
                    }
                    off += (size_t)w;
                }
                out_written += produced;
            }
            if (zrc == Z_STREAM_END) stream_end = true;
        }
        inflateEnd(&zs);
    }

    free(inbuf);
    free(outbuf);
    fsync(vol_fd);
    close(vol_fd);

    if (out_written != loc->uncomp_size) {
        return fail_msg("size mismatch on %s: wrote %" PRIu64 " of %" PRIu64, vol_name, out_written,
                        loc->uncomp_size);
    }

    uint8_t digest[32];
    sha256_final(&sha, digest);
    if (verify_volume_sha256(&vol, bytes, digest) < 0) return -1;
    log_msg("Flashed and verified %s (%" PRId64 " bytes)", vol_name, bytes);
    return 0;
}

static int do_flash_zip(const char* zip_path, bool force_wipe_data) {
    int zip_fd = open(zip_path, O_RDONLY | O_CLOEXEC);
    if (zip_fd < 0) return fail_msg("cannot open %s: %s", zip_path, strerror(errno));

    struct zip_entry_loc sys_loc, boot_loc;
    if (find_zip_entry(zip_fd, "system.img", &sys_loc) < 0 ||
        find_zip_entry(zip_fd, "boot.img", &boot_loc) < 0) {
        close(zip_fd);
        return -1;
    }

    uint32_t sys_magic = 0, boot_magic = 0;
    if (peek_zip_entry_magic(zip_fd, &sys_loc, &sys_magic) < 0 ||
        peek_zip_entry_magic(zip_fd, &boot_loc, &boot_magic) < 0) {
        close(zip_fd);
        return -1;
    }
    if (sys_magic != SQUASHFS_MAGIC_LE) {
        close(zip_fd);
        return fail_msg("system.img is not a SquashFS image (magic 0x%08x)", sys_magic);
    }
    if (boot_magic != FIT_MAGIC_LE) {
        close(zip_fd);
        return fail_msg("boot.img is not a FIT boot image (magic 0x%08x)", boot_magic);
    }

    /* When converting from dual-slot Fire OS (system_b still exists or
     * system_a is still at its 508-LEB Fire OS size), wipe Fire OS's userdata
     * and cache as part of the UBI pool conversion. */
    struct ubi_vol_info sys_a, sys_b;
    bool from_fireos = (find_ubi_volume("system_b", &sys_b) == 0) ||
                       (find_ubi_volume("system_a", &sys_a) == 0 && sys_a.reserved_ebs < 600);
    bool wipe = force_wipe_data || from_fireos;
    if (do_layout((int64_t)sys_loc.uncomp_size, wipe) < 0) {
        close(zip_fd);
        return -1;
    }

    log_msg("Writing system_a (%" PRIu64 " bytes)...", sys_loc.uncomp_size);
    if (flash_zip_entry_to_ubi(zip_fd, &sys_loc, "system_a") < 0) {
        close(zip_fd);
        return -1;
    }

    log_msg("Writing boot_a (%" PRIu64 " bytes)...", boot_loc.uncomp_size);
    if (flash_zip_entry_to_ubi(zip_fd, &boot_loc, "boot_a") < 0) {
        close(zip_fd);
        return -1;
    }

    close(zip_fd);

    if (do_set_slot("a") < 0) {
        return -1;
    }

    sync();
    return 0;
}

/* Compact RSA PKCS#1 v1.5 SHA-256 verifier (2048 to 4096-bit keys) -------- */

#define RSA_MAX_BYTES 512

static const uint8_t kRsaOidDer[] = {
    0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01
};

static const uint8_t kSha256DigestInfoPrefix[19] = {
    0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
    0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
};

static int b64_val(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int der_read_tlv(const uint8_t** p, const uint8_t* end, uint8_t want_tag,
                        const uint8_t** val, size_t* len) {
    if (*p >= end || **p != want_tag) return -1;
    (*p)++;
    if (*p >= end) return -1;
    uint8_t b = *(*p)++;
    size_t l = 0;
    if ((b & 0x80) == 0) {
        l = b;
    } else {
        unsigned int nbytes = b & 0x7f;
        if (nbytes == 0 || nbytes > 3 || (size_t)(end - *p) < nbytes) return -1;
        for (unsigned int i = 0; i < nbytes; i++) {
            l = (l << 8) | *(*p)++;
        }
    }
    if ((size_t)(end - *p) < l) return -1;
    *val = *p;
    *len = l;
    *p += l;
    return 0;
}

static int load_rsa_pubkey_pem(const char* key_path, uint8_t mod_be[RSA_MAX_BYTES],
                               size_t* mod_len_out, uint64_t* exp_out) {
    FILE* fp = fopen(key_path, "re");
    if (!fp) return fail_msg("cannot open release key %s", key_path);

    uint8_t der[2048];
    size_t der_len = 0;
    uint32_t acc = 0;
    int bits = 0;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "-----", 5) == 0) continue;
        for (const char* s = line; *s; s++) {
            if (*s == '=') break;
            int v = b64_val((unsigned char)*s);
            if (v < 0) continue;
            acc = (acc << 6) | (uint32_t)v;
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                if (der_len >= sizeof(der)) {
                    fclose(fp);
                    return fail_msg("release key DER too large");
                }
                der[der_len++] = (uint8_t)((acc >> bits) & 0xff);
            }
        }
    }
    fclose(fp);

    const uint8_t* p = der;
    const uint8_t* end = der + der_len;
    const uint8_t *spki, *alg, *bs, *rsaseq, *n_val, *e_val;
    size_t spki_len, alg_len, bs_len, rsaseq_len, n_len, e_len;

    if (der_read_tlv(&p, end, 0x30, &spki, &spki_len) < 0) {
        return fail_msg("invalid SPKI SEQUENCE in %s", key_path);
    }
    const uint8_t* sp = spki;
    const uint8_t* sp_end = spki + spki_len;
    if (der_read_tlv(&sp, sp_end, 0x30, &alg, &alg_len) < 0 ||
        alg_len < sizeof(kRsaOidDer) ||
        memcmp(alg, kRsaOidDer, sizeof(kRsaOidDer)) != 0 ||
        der_read_tlv(&sp, sp_end, 0x03, &bs, &bs_len) < 0 ||
        bs_len < 2 || bs[0] != 0x00) {
        return fail_msg("unsupported public key format in %s", key_path);
    }

    const uint8_t* bp = bs + 1;
    const uint8_t* bp_end = bs + bs_len;
    if (der_read_tlv(&bp, bp_end, 0x30, &rsaseq, &rsaseq_len) < 0) {
        return fail_msg("invalid RSA key SEQUENCE in %s", key_path);
    }
    const uint8_t* rp = rsaseq;
    const uint8_t* rp_end = rsaseq + rsaseq_len;
    if (der_read_tlv(&rp, rp_end, 0x02, &n_val, &n_len) < 0 ||
        der_read_tlv(&rp, rp_end, 0x02, &e_val, &e_len) < 0) {
        return fail_msg("invalid RSA modulus or exponent in %s", key_path);
    }

    while (n_len > 0 && *n_val == 0x00) {
        n_val++;
        n_len--;
    }
    while (e_len > 0 && *e_val == 0x00) {
        e_val++;
        e_len--;
    }
    if (n_len < 256 || n_len > RSA_MAX_BYTES || (n_len % 4) != 0 || e_len == 0 || e_len > 8) {
        return fail_msg("unsupported RSA key size (%zu bytes)", n_len);
    }

    uint64_t e = 0;
    for (size_t i = 0; i < e_len; i++) {
        e = (e << 8) | e_val[i];
    }
    if (e < 3 || (e & 1ULL) == 0) return fail_msg("invalid RSA public exponent");

    memcpy(mod_be, n_val, n_len);
    *mod_len_out = n_len;
    *exp_out = e;
    return 0;
}

static int be_cmp(const uint8_t* a, const uint8_t* b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

static void be_sub_in_place(uint8_t* a, const uint8_t* b, size_t n) {
    uint32_t borrow = 0;
    for (size_t i = n; i > 0; i--) {
        uint32_t ai = a[i - 1];
        uint32_t bi = b[i - 1] + borrow;
        if (ai < bi) {
            a[i - 1] = (uint8_t)(ai + 256U - bi);
            borrow = 1;
        } else {
            a[i - 1] = (uint8_t)(ai - bi);
            borrow = 0;
        }
    }
}

/* Computes out = (a * b) mod m on big-endian integers of len bytes. */
static void rsa_modmul_be(uint8_t* out, const uint8_t* a, const uint8_t* b, const uint8_t* m,
                          size_t len) {
    uint8_t acc[RSA_MAX_BYTES + 1];
    uint8_t m_ext[RSA_MAX_BYTES + 1];
    memset(acc, 0, len + 1);
    m_ext[0] = 0;
    memcpy(m_ext + 1, m, len);

    for (size_t byte_i = 0; byte_i < len; byte_i++) {
        uint8_t bi = b[byte_i];
        for (int bit = 7; bit >= 0; bit--) {
            /* acc = acc * 2 */
            uint32_t carry = 0;
            for (size_t k = len + 1; k > 0; k--) {
                uint32_t v = ((uint32_t)acc[k - 1] << 1) | carry;
                acc[k - 1] = (uint8_t)(v & 0xff);
                carry = v >> 8;
            }
            if (be_cmp(acc, m_ext, len + 1) >= 0) {
                be_sub_in_place(acc, m_ext, len + 1);
            }
            if ((bi >> bit) & 1) {
                /* acc = acc + a */
                uint32_t c2 = 0;
                for (size_t k = len; k > 0; k--) {
                    uint32_t v = (uint32_t)acc[k] + (uint32_t)a[k - 1] + c2;
                    acc[k] = (uint8_t)(v & 0xff);
                    c2 = v >> 8;
                }
                acc[0] = (uint8_t)(acc[0] + c2);
                if (be_cmp(acc, m_ext, len + 1) >= 0) {
                    be_sub_in_place(acc, m_ext, len + 1);
                }
            }
        }
    }
    memcpy(out, acc + 1, len);
}

static int verify_rsa_pkcs1_sha256(const uint8_t* sig, size_t sig_len, const uint8_t* mod_be,
                                   size_t mod_len, uint64_t exp, const uint8_t sha256[32]) {
    if (sig_len != mod_len || be_cmp(sig, mod_be, mod_len) >= 0) return -1;

    uint8_t result[RSA_MAX_BYTES];
    uint8_t base[RSA_MAX_BYTES];
    memset(result, 0, mod_len);
    result[mod_len - 1] = 1;
    memcpy(base, sig, mod_len);

    uint64_t e = exp;
    while (e > 0) {
        if (e & 1ULL) {
            rsa_modmul_be(result, result, base, mod_be, mod_len);
        }
        e >>= 1;
        if (e > 0) {
            rsa_modmul_be(base, base, base, mod_be, mod_len);
        }
    }

    /* RFC 8017 EMSA-PKCS1-v1_5: 0x00 || 0x01 || PS (>= 8 * 0xff) || 0x00 || T */
    size_t t_len = sizeof(kSha256DigestInfoPrefix) + 32;
    if (mod_len < t_len + 11) return -1;
    size_t ps_end = mod_len - t_len - 1;
    uint8_t diff = result[0] ^ 0x00;
    diff |= result[1] ^ 0x01;
    for (size_t i = 2; i < ps_end; i++) {
        diff |= result[i] ^ 0xff;
    }
    diff |= result[ps_end] ^ 0x00;
    for (size_t i = 0; i < sizeof(kSha256DigestInfoPrefix); i++) {
        diff |= result[ps_end + 1 + i] ^ kSha256DigestInfoPrefix[i];
    }
    for (size_t i = 0; i < 32; i++) {
        diff |= result[ps_end + 1 + sizeof(kSha256DigestInfoPrefix) + i] ^ sha256[i];
    }
    return diff == 0 ? 0 : -1;
}

static int read_zip_entry_text(int zip_fd, const char* entry_name, char* out, size_t out_cap) {
    struct zip_entry_loc loc;
    if (find_zip_entry(zip_fd, entry_name, &loc) < 0) return -1;
    if (loc.uncomp_size == 0 || loc.uncomp_size >= out_cap || loc.comp_size > 262144) {
        return fail_msg("zip entry %s has unexpected size %" PRIu64, entry_name, loc.uncomp_size);
    }

    uint8_t* inbuf = malloc((size_t)loc.comp_size);
    if (!inbuf) return fail_msg("out of memory");
    if (pread_full(zip_fd, inbuf, (size_t)loc.comp_size, (off_t)loc.data_offset) < 0) {
        free(inbuf);
        return fail_msg("cannot read zip entry %s", entry_name);
    }

    if (loc.method == 0) {
        memcpy(out, inbuf, (size_t)loc.uncomp_size);
        out[loc.uncomp_size] = '\0';
        free(inbuf);
        return 0;
    }
    if (loc.method != 8) {
        free(inbuf);
        return fail_msg("unsupported compression method %u on %s", loc.method, entry_name);
    }

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
        free(inbuf);
        return fail_msg("inflateInit2 failed for %s", entry_name);
    }
    zs.next_in = inbuf;
    zs.avail_in = (uInt)loc.comp_size;
    zs.next_out = (uint8_t*)out;
    zs.avail_out = (uInt)loc.uncomp_size;
    int zrc = inflate(&zs, Z_FINISH);
    size_t got = (size_t)loc.uncomp_size - zs.avail_out;
    inflateEnd(&zs);
    free(inbuf);
    if (zrc != Z_STREAM_END || got != (size_t)loc.uncomp_size) {
        return fail_msg("cannot inflate zip entry %s", entry_name);
    }
    out[got] = '\0';
    return 0;
}

static int parse_prop_value(const char* text, const char* key, char* out, size_t out_cap) {
    size_t klen = strlen(key);
    const char* p = text;
    while (*p) {
        const char* eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ')) len--;
        if (len > klen + 1 && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t vlen = len - (klen + 1);
            if (vlen >= out_cap) vlen = out_cap - 1;
            memcpy(out, p + klen + 1, vlen);
            out[vlen] = '\0';
            return 0;
        }
        if (!eol) break;
        p = eol + 1;
    }
    return -1;
}

static int do_verify_ota(const char* zip_path, const char* sig_path, const char* key_path,
                         const char* expected_device, const char* expected_version,
                         const char* expected_digest) {
    uint8_t mod_be[RSA_MAX_BYTES];
    size_t mod_len = 0;
    uint64_t pub_exp = 0;
    if (load_rsa_pubkey_pem(key_path, mod_be, &mod_len, &pub_exp) < 0) return -1;

    int sig_fd = open(sig_path, O_RDONLY | O_CLOEXEC);
    if (sig_fd < 0) {
        return fail_msg("cannot open signature %s: %s", sig_path, strerror(errno));
    }
    uint8_t sig_buf[RSA_MAX_BYTES + 1];
    ssize_t sig_len = read(sig_fd, sig_buf, sizeof(sig_buf));
    close(sig_fd);
    if (sig_len <= 0 || (size_t)sig_len != mod_len) {
        return fail_msg("the release signature does not match");
    }

    int zip_fd = open(zip_path, O_RDONLY | O_CLOEXEC);
    if (zip_fd < 0) {
        return fail_msg("cannot open %s: %s", zip_path, strerror(errno));
    }

    uint8_t* buf = malloc(262144);
    if (!buf) {
        close(zip_fd);
        return fail_msg("out of memory");
    }

    struct sha256_ctx sha;
    sha256_init(&sha);
    for (;;) {
        ssize_t r = read(zip_fd, buf, 262144);
        if (r < 0) {
            int saved = errno;
            free(buf);
            close(zip_fd);
            return fail_msg("error reading %s: %s", zip_path, strerror(saved));
        }
        if (r == 0) break;
        sha256_update(&sha, buf, (size_t)r);
    }
    free(buf);

    uint8_t digest_raw[32];
    sha256_final(&sha, digest_raw);
    char digest_hex[65];
    for (int i = 0; i < 32; i++) {
        snprintf(digest_hex + i * 2, 3, "%02x", digest_raw[i]);
    }
    if (expected_digest && expected_digest[0] != '\0') {
        const char* want = expected_digest;
        if (strncasecmp(want, "sha256:", 7) == 0) want += 7;
        if (strcasecmp(want, digest_hex) != 0) {
            close(zip_fd);
            return fail_msg("the download does not match GitHub's checksum");
        }
    }

    if (verify_rsa_pkcs1_sha256(sig_buf, (size_t)sig_len, mod_be, mod_len, pub_exp, digest_raw) <
        0) {
        close(zip_fd);
        return fail_msg("the release signature does not match");
    }

    char meta_text[4096], rel_text[1024], got_dev[64], got_ver[64];
    if (read_zip_entry_text(zip_fd, "META-INF/com/android/metadata", meta_text,
                            sizeof(meta_text)) < 0 ||
        parse_prop_value(meta_text, "pre-device", got_dev, sizeof(got_dev)) < 0 ||
        strcmp(got_dev, expected_device) != 0) {
        close(zip_fd);
        return fail_msg("the zip is not for the Echo Dot");
    }
    if (read_zip_entry_text(zip_fd, "META-INF/com/amazon/biscuit/release.prop", rel_text,
                            sizeof(rel_text)) < 0 ||
        parse_prop_value(rel_text, "ro.biscuit.release", got_ver, sizeof(got_ver)) < 0) {
        close(zip_fd);
        return fail_msg("the zip has no release.prop");
    }
    if (strcmp(got_ver, expected_version) != 0) {
        close(zip_fd);
        return fail_msg("the zip says it is %s, not %s", got_ver, expected_version);
    }

    struct zip_entry_loc sys_loc, boot_loc;
    uint32_t sys_magic = 0, boot_magic = 0;
    if (find_zip_entry(zip_fd, "system.img", &sys_loc) < 0 ||
        find_zip_entry(zip_fd, "boot.img", &boot_loc) < 0 ||
        peek_zip_entry_magic(zip_fd, &sys_loc, &sys_magic) < 0 ||
        peek_zip_entry_magic(zip_fd, &boot_loc, &boot_magic) < 0) {
        close(zip_fd);
        return -1;
    }
    close(zip_fd);
    if (sys_magic != SQUASHFS_MAGIC_LE || boot_magic != FIT_MAGIC_LE) {
        return fail_msg("the zip is missing a valid system.img or boot.img");
    }
    return 0;
}

/* PID 1 tmpfs OTA execution (invoked by init on reboot,ota) --------------- */

static void write_result_file(const char* path, const char* text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write(fd, text, strlen(text));
        fsync(fd);
        close(fd);
    }
}

static int do_apply_ota_pid1(const char* zip_path) {
    const char* stage_root = "/mnt/vendor/biscuit-ota";
    const char* local_zip = "/update.zip";

    if (strncmp(zip_path, "/mnt/vendor/biscuit-ota/", 24) == 0) {
        local_zip = zip_path + 23; /* "/update.zip" after pivot_root */
    }

    /* Synchronously kill and reap every other userspace process across all CPU
     * cores so no dying process still holds VMAs or open files on
     * /dev/ubiblock0_9 when /oldroot is detached. */
    if (getpid() == 1) {
        kill(-1, SIGKILL);
        for (;;) {
            pid_t reaped = waitpid(-1, NULL, 0);
            if (reaped < 0 && errno != EINTR) break;
        }
    }

    /* Drop any file descriptors inherited from init (including bootstrap
     * mount-namespace and inotify descriptors) so nothing pins /oldroot. */
    for (int fd = 3; fd < 1024; fd++) {
        close(fd);
    }

    sync();
    (void)umount2("/apex", MNT_DETACH);
    (void)umount2("/data", 0);
    (void)umount2("/cache", 0);
    (void)umount2("/persist", 0);
    for (int i = 0; i < 32; i++) {
        char ldev[32];
        snprintf(ldev, sizeof(ldev), "/dev/block/loop%d", i);
        int lfd = open(ldev, O_RDONLY | O_CLOEXEC);
        if (lfd >= 0) {
            (void)ioctl(lfd, LOOP_CLR_FD, 0);
            close(lfd);
        }
    }
    sync();

    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
    mkdir("/mnt/vendor/biscuit-ota/dev", 0755);
    mkdir("/mnt/vendor/biscuit-ota/proc", 0755);
    mkdir("/mnt/vendor/biscuit-ota/sys", 0755);
    mkdir("/mnt/vendor/biscuit-ota/cache", 0755);
    mkdir("/mnt/vendor/biscuit-ota/oldroot", 0755);

    mount("/dev", "/mnt/vendor/biscuit-ota/dev", NULL, MS_MOVE, NULL);
    mount("/proc", "/mnt/vendor/biscuit-ota/proc", NULL, MS_MOVE, NULL);
    mount("/sys", "/mnt/vendor/biscuit-ota/sys", NULL, MS_MOVE, NULL);

    int null_fd = open("/mnt/vendor/biscuit-ota/dev/null", O_RDWR);
    if (null_fd >= 0) {
        dup2(null_fd, STDIN_FILENO);
        dup2(null_fd, STDOUT_FILENO);
        dup2(null_fd, STDERR_FILENO);
        if (null_fd > STDERR_FILENO) close(null_fd);
    }
    g_kmsg_fd = open("/mnt/vendor/biscuit-ota/dev/kmsg", O_WRONLY | O_CLOEXEC);

    bool pivoted = false;
    int pivot_err = 0;
    if (chdir(stage_root) == 0) {
        if (syscall(SYS_pivot_root, ".", "oldroot") == 0) {
            (void)chdir("/");
            umount2("/oldroot", MNT_DETACH);
            pivoted = true;
        } else {
            pivot_err = errno;
        }
    } else {
        pivot_err = errno;
    }

    const char* use_zip = pivoted ? local_zip : zip_path;
    bool cache_mounted =
            (mount("ubi0:cache", "/cache", "ubifs", MS_NOATIME | MS_NOSUID | MS_NODEV, "") == 0);
    mkdir("/cache/biscuit-ota", 0770);
    bool force_wipe = (access("/cache/biscuit-ota/wipe_data", F_OK) == 0);
    if (force_wipe) unlink("/cache/biscuit-ota/wipe_data");
    g_log = fopen("/cache/biscuit-ota/twrp.log", "ae");
    log_msg("=== cannoli RAM OTA started (pid=%d, pivoted=%d, wipe=%d) ===", (int)getpid(),
            pivoted ? 1 : 0, force_wipe ? 1 : 0);

    bool flash_ok = false;
    if (!pivoted) {
        fail_msg("pivot_root into tmpfs failed: %s", strerror(pivot_err));
        write_result_file("/cache/biscuit-ota/result", "failed a pivot_root failed\n");
    } else if (do_flash_zip(use_zip, force_wipe) == 0) {
        flash_ok = true;
        log_msg("OTA update succeeded");
        write_result_file("/cache/biscuit-ota/result", "ok a\n");
    } else {
        char res[320];
        snprintf(res, sizeof(res), "failed a %s\n",
                 g_last_err[0] ? g_last_err : "flash-zip failed");
        write_result_file("/cache/biscuit-ota/result", res);
    }

    if (g_log) {
        fclose(g_log);
        g_log = NULL;
    }
    if (cache_mounted) {
        sync();
        umount2("/cache", 0);
    } else if (flash_ok) {
        /* Clear a malformed cache volume (such as the 1-level LPT written on
         * first boot of 2026.12.1 to 2026.12.3) after unmounting everything
         * else so the incoming kernel formats ubi0:cache cleanly on boot. */
        (void)do_truncate("cache");
    }
    if (g_kmsg_fd >= 0) {
        close(g_kmsg_fd);
        g_kmsg_fd = -1;
    }
    sync();

    if (getpid() == 1) {
        reboot(RB_AUTOBOOT);
        for (;;) sleep(1);
    }
    return 0;
}

static void usage(void) {
    fprintf(stderr,
            "usage:\n"
            "  cannoli-ubi find <vol_name>\n"
            "  cannoli-ubi size <vol_name>\n"
            "  cannoli-ubi slot\n"
            "  cannoli-ubi set-slot <a|b>\n"
            "  cannoli-ubi rmvol system_b\n"
            "  cannoli-ubi rsvol <system_a|userdata> <bytes>\n"
            "  cannoli-ubi truncate <userdata|cache>\n"
            "  cannoli-ubi ensure-cache\n"
            "  cannoli-ubi layout [<min_system_bytes>] [--wipe-data]\n"
            "  cannoli-ubi update <vol_name> <file|-> [<bytes>]\n"
            "  cannoli-ubi flash-zip <update.zip> [--wipe-data]\n"
            "  cannoli-ubi verify-ota <zip> <sig> <pubkey.pem> <device> <version> [<digest>]\n"
            "  cannoli-ubi apply-ota <update.zip>\n");
}

int main(int argc, char** argv) {
    if (argc < 2) {
        usage();
        return 2;
    }
    const char* cmd = argv[1];

    if (strcmp(cmd, "find") == 0 && argc == 3) {
        struct ubi_vol_info vol;
        if (find_ubi_volume(argv[2], &vol) < 0) return 1;
        printf("%s\n", vol.dev_node);
        return 0;
    }
    if (strcmp(cmd, "size") == 0 && argc == 3) {
        struct ubi_vol_info vol;
        if (find_ubi_volume(argv[2], &vol) < 0) return 1;
        printf("%" PRId64 "\n", vol.reserved_ebs * vol.usable_eb_size);
        return 0;
    }
    if (strcmp(cmd, "slot") == 0 && argc == 2) {
        return do_slot() == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "set-slot") == 0 && argc == 3) {
        return do_set_slot(argv[2]) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "rmvol") == 0 && argc == 3) {
        return do_rmvol(argv[2]) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "rsvol") == 0 && argc == 4) {
        int64_t bytes = strtoll(argv[3], NULL, 10);
        return do_rsvol(argv[2], bytes) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "truncate") == 0 && argc == 3) {
        return do_truncate(argv[2]) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "ensure-cache") == 0 && argc == 2) {
        return do_ensure_cache() == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "layout") == 0) {
        int64_t min_bytes = DEFAULT_MIN_SYSTEM_BYTES;
        bool wipe = false;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--wipe-data") == 0) {
                wipe = true;
            } else {
                min_bytes = strtoll(argv[i], NULL, 10);
            }
        }
        return do_layout(min_bytes, wipe) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "update") == 0 && (argc == 4 || argc == 5)) {
        const char* vol = argv[2];
        const char* path = argv[3];
        if (strcmp(path, "-") == 0) {
            if (argc != 5) {
                fprintf(stderr, "cannoli-ubi: stdin update requires <bytes>\n");
                return 2;
            }
            int64_t bytes = strtoll(argv[4], NULL, 10);
            return do_update_fd(vol, STDIN_FILENO, bytes) == 0 ? 0 : 1;
        }
        struct stat st;
        if (stat(path, &st) < 0) {
            fprintf(stderr, "cannoli-ubi: cannot stat %s: %s\n", path, strerror(errno));
            return 1;
        }
        int64_t bytes = argc == 5 ? strtoll(argv[4], NULL, 10) : (int64_t)st.st_size;
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            fprintf(stderr, "cannoli-ubi: cannot open %s: %s\n", path, strerror(errno));
            return 1;
        }
        int rc = do_update_fd(vol, fd, bytes);
        close(fd);
        return rc == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "flash-zip") == 0 && (argc == 3 || argc == 4)) {
        bool wipe = (argc == 4 && strcmp(argv[3], "--wipe-data") == 0);
        return do_flash_zip(argv[2], wipe) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "verify-ota") == 0 && (argc == 7 || argc == 8)) {
        const char* digest = argc == 8 ? argv[7] : "";
        return do_verify_ota(argv[2], argv[3], argv[4], argv[5], argv[6], digest) == 0 ? 0 : 1;
    }
    if (strcmp(cmd, "apply-ota") == 0 && argc == 3) {
        return do_apply_ota_pid1(argv[2]) == 0 ? 0 : 1;
    }

    usage();
    return 2;
}
