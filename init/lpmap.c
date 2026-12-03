#include <errno.h>
#include <fcntl.h>
#include <linux/dm-ioctl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define LP_GEOMETRY_OFFSET 4096
#define LP_METADATA_OFFSET (4096 * 3)
#define LP_GEOMETRY_MAGIC 0x616c4467u
#define LP_HEADER_MAGIC 0x414c5030u
#define MAPPER_DIR "/dev/block/mapper"

struct lp_geometry {
    uint32_t magic, struct_size;
    uint8_t checksum[32];
    uint32_t metadata_max_size, metadata_slot_count, logical_block_size;
} __attribute__((packed));

struct lp_header {
    uint32_t magic;
    uint16_t major, minor;
    uint32_t header_size;
    uint8_t header_checksum[32];
    uint32_t tables_size;
    uint8_t tables_checksum[32];
    uint32_t part_off, part_num, part_size;
    uint32_t ext_off, ext_num, ext_size;
    uint32_t grp_off, grp_num, grp_size;
    uint32_t bdev_off, bdev_num, bdev_size;
} __attribute__((packed));

struct lp_partition {
    char name[36];
    uint32_t attributes, first_extent, num_extents, group;
} __attribute__((packed));

struct lp_extent {
    uint64_t num_sectors;
    uint32_t target_type;
    uint64_t target_data;
    uint32_t target_source;
} __attribute__((packed));

struct lp_bdev {
    uint64_t first_logical_sector;
    uint32_t alignment, alignment_offset;
    uint64_t size;
    char name[36];
    uint32_t flags;
} __attribute__((packed));

struct sha {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t len;
    size_t fill;
};

static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void sha_block(struct sha *s, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void sha_init(struct sha *s) {
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, iv, sizeof(iv));
    s->len = 0;
    s->fill = 0;
}

static void sha_update(struct sha *s, const void *data, size_t n) {
    const uint8_t *p = data;
    s->len += n;
    while (n) {
        size_t k = 64 - s->fill < n ? 64 - s->fill : n;
        memcpy(s->buf + s->fill, p, k);
        s->fill += k; p += k; n -= k;
        if (s->fill == 64) { sha_block(s, s->buf); s->fill = 0; }
    }
}

static void sha_final(struct sha *s, uint8_t out[32]) {
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, zero = 0;
    sha_update(s, &pad, 1);
    while (s->fill != 56) sha_update(s, &zero, 1);
    uint8_t lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = bits >> (56 - 8 * i);
    sha_update(s, lenb, 8);
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) out[i * 4 + j] = s->h[i] >> (24 - 8 * j);
}

static void sha256(const void *data, size_t n, uint8_t out[32]) {
    struct sha s;
    sha_init(&s);
    sha_update(&s, data, n);
    sha_final(&s, out);
}

static uint8_t meta[1 << 20];
static char buf[1 << 15];

static int dm_open(void) {
    int fd = open("/dev/mapper/control", O_RDWR);
    if (fd >= 0) return fd;
    fd = open("/dev/device-mapper", O_RDWR);
    if (fd >= 0) return fd;
    mkdir("/dev/mapper", 0755);
    if (mknod("/dev/mapper/control", S_IFCHR | 0600, makedev(10, 236)) && errno != EEXIST) return -1;
    return open("/dev/mapper/control", O_RDWR);
}

static void dm_init(struct dm_ioctl *d, const char *name, size_t size) {
    memset(d, 0, sizeof(*d));
    d->version[0] = DM_VERSION_MAJOR;
    d->version[1] = 0;
    d->version[2] = 0;
    d->data_size = size;
    d->data_start = sizeof(*d);
    if (name) strncpy(d->name, name, DM_NAME_LEN - 1);
}

static int dm_remove(int dc, const char *name) {
    struct dm_ioctl d;
    dm_init(&d, name, sizeof(d));
    return ioctl(dc, DM_DEV_REMOVE, &d);
}

static int load_metadata(const char *dev, struct lp_header **hp, uint8_t **tabp) {
    int fd = open(dev, O_RDONLY);
    if (fd < 0) { fprintf(stderr, "lpmap: cannot open %s\n", dev); return 1; }
    uint8_t g[4096];
    if (pread(fd, g, sizeof(g), LP_GEOMETRY_OFFSET) != (ssize_t)sizeof(g)) { close(fd); return 2; }
    struct lp_geometry *geo = (struct lp_geometry *)g;
    if (geo->magic != LP_GEOMETRY_MAGIC) { close(fd); return 2; }
    if (geo->struct_size < sizeof(*geo) || geo->struct_size > sizeof(g)) { close(fd); return 2; }
    uint8_t want[32], got[32];
    memcpy(want, geo->checksum, 32);
    memset(geo->checksum, 0, 32);
    sha256(g, geo->struct_size, got);
    if (memcmp(want, got, 32)) { fprintf(stderr, "lpmap: geometry checksum mismatch\n"); close(fd); return 2; }
    if (geo->metadata_max_size > sizeof(meta) || geo->metadata_max_size < sizeof(struct lp_header)) {
        fprintf(stderr, "lpmap: bad metadata size\n"); close(fd); return 1;
    }
    ssize_t n = pread(fd, meta, geo->metadata_max_size, LP_METADATA_OFFSET);
    close(fd);
    if (n != (ssize_t)geo->metadata_max_size) { fprintf(stderr, "lpmap: short metadata read\n"); return 1; }
    struct lp_header *h = (struct lp_header *)meta;
    if (h->magic != LP_HEADER_MAGIC || h->major != 10) { fprintf(stderr, "lpmap: bad metadata header\n"); return 1; }
    if (h->header_size < sizeof(*h) || h->header_size + (uint64_t)h->tables_size > geo->metadata_max_size) {
        fprintf(stderr, "lpmap: bad metadata layout\n"); return 1;
    }
    memcpy(want, h->header_checksum, 32);
    memset(h->header_checksum, 0, 32);
    sha256(h, h->header_size, got);
    if (memcmp(want, got, 32)) { fprintf(stderr, "lpmap: header checksum mismatch\n"); return 1; }
    memcpy(h->header_checksum, want, 32);
    sha256(meta + h->header_size, h->tables_size, got);
    if (memcmp(h->tables_checksum, got, 32)) { fprintf(stderr, "lpmap: tables checksum mismatch\n"); return 1; }
    if (h->part_size < sizeof(struct lp_partition) || h->ext_size < sizeof(struct lp_extent) ||
        h->bdev_size < sizeof(struct lp_bdev)) { fprintf(stderr, "lpmap: bad entry sizes\n"); return 1; }
    uint64_t t = h->tables_size;
    if (h->part_off + (uint64_t)h->part_num * h->part_size > t ||
        h->ext_off + (uint64_t)h->ext_num * h->ext_size > t ||
        h->bdev_off + (uint64_t)h->bdev_num * h->bdev_size > t) { fprintf(stderr, "lpmap: table overflow\n"); return 1; }
    *hp = h;
    *tabp = meta + h->header_size;
    return 0;
}

static int build_table(struct lp_header *h, uint8_t *tab, struct lp_partition *p, const char *byname,
                       char *out, size_t cap, uint32_t *count, int check) {
    char *w = out + sizeof(struct dm_ioctl);
    uint64_t start = 0;
    *count = 0;
    for (uint32_t k = 0; k < p->num_extents; k++) {
        if ((uint64_t)p->first_extent + k >= h->ext_num) return 1;
        struct lp_extent *e = (struct lp_extent *)(tab + h->ext_off + (uint64_t)(p->first_extent + k) * h->ext_size);
        if (e->target_type != 0) return 1;
        if (e->target_source >= h->bdev_num) return 1;
        struct lp_bdev *b = (struct lp_bdev *)(tab + h->bdev_off + (uint64_t)e->target_source * h->bdev_size);
        char bname[40] = {0}, path[160];
        memcpy(bname, b->name, 36);
        snprintf(path, sizeof(path), "%s/%s", byname, bname);
        if (check && access(path, F_OK)) { fprintf(stderr, "lpmap: missing %s\n", path); return 1; }
        char args[200];
        int al = snprintf(args, sizeof(args), "%s %llu", path, (unsigned long long)e->target_data) + 1;
        size_t rec = (sizeof(struct dm_target_spec) + al + 7) & ~(size_t)7;
        if ((size_t)(w - out) + rec > cap) return 1;
        struct dm_target_spec *t = (struct dm_target_spec *)w;
        memset(t, 0, rec);
        t->sector_start = start;
        t->length = e->num_sectors;
        strcpy(t->target_type, "linear");
        memcpy(w + sizeof(*t), args, al);
        t->next = rec;
        w += rec;
        start += e->num_sectors;
        (*count)++;
    }
    return *count ? 0 : 1;
}

static int map_all(struct lp_header *h, uint8_t *tab, const char *byname, int dry) {
    int dc = -1;
    if (!dry) {
        dc = dm_open();
        if (dc < 0) { fprintf(stderr, "lpmap: no dm control\n"); return 1; }
        mkdir("/dev/block", 0755);
        mkdir(MAPPER_DIR, 0755);
    }
    for (uint32_t i = 0; i < h->part_num; i++) {
        struct lp_partition *p = (struct lp_partition *)(tab + h->part_off + (uint64_t)i * h->part_size);
        char name[40] = {0};
        memcpy(name, p->name, 36);
        if (!p->num_extents) continue;
        uint32_t count;
        struct dm_ioctl *d = (struct dm_ioctl *)buf;
        memset(buf, 0, sizeof(buf));
        if (build_table(h, tab, p, byname, buf, sizeof(buf), &count, !dry)) {
            fprintf(stderr, "lpmap: cannot build table for %s\n", name);
            return 1;
        }
        if (dry) {
            printf("%s\n", name);
            char *w = buf + sizeof(*d);
            for (uint32_t k = 0; k < count; k++) {
                struct dm_target_spec *t = (struct dm_target_spec *)w;
                printf("  %llu %llu %s %s\n", (unsigned long long)t->sector_start,
                       (unsigned long long)t->length, t->target_type, w + sizeof(*t));
                w += t->next;
            }
            continue;
        }
        size_t total = 0;
        char *w = buf + sizeof(*d);
        for (uint32_t k = 0; k < count; k++) w += ((struct dm_target_spec *)w)->next;
        total = w - buf;
        dm_init(d, name, total);
        d->target_count = count;
        struct dm_ioctl c;
        dm_init(&c, name, sizeof(c));
        if (ioctl(dc, DM_DEV_CREATE, &c) < 0 && errno == EBUSY) {
            dm_remove(dc, name);
            dm_init(&c, name, sizeof(c));
            ioctl(dc, DM_DEV_CREATE, &c);
        }
        if (c.dev == 0) { fprintf(stderr, "lpmap: create failed for %s\n", name); return 1; }
        if (ioctl(dc, DM_TABLE_LOAD, d) < 0) {
            fprintf(stderr, "lpmap: table load failed for %s: %s\n", name, strerror(errno));
            dm_remove(dc, name);
            return 1;
        }
        struct dm_ioctl r;
        dm_init(&r, name, sizeof(r));
        if (ioctl(dc, DM_DEV_SUSPEND, &r) < 0) {
            fprintf(stderr, "lpmap: resume failed for %s: %s\n", name, strerror(errno));
            dm_remove(dc, name);
            return 1;
        }
        char path[96];
        snprintf(path, sizeof(path), "%s/%s", MAPPER_DIR, name);
        unlink(path);
        if (mknod(path, S_IFBLK | 0600, (dev_t)r.dev)) { fprintf(stderr, "lpmap: mknod %s failed\n", path); return 1; }
        fprintf(stderr, "lpmap: mapped %s\n", name);
    }
    return 0;
}

static int unmap_all(struct lp_header *h, uint8_t *tab) {
    int dc = dm_open();
    if (dc < 0) { fprintf(stderr, "lpmap: no dm control\n"); return 1; }
    int rc = 0;
    for (uint32_t i = 0; i < h->part_num; i++) {
        struct lp_partition *p = (struct lp_partition *)(tab + h->part_off + (uint64_t)i * h->part_size);
        char name[40] = {0}, path[96];
        memcpy(name, p->name, 36);
        if (!p->num_extents) continue;
        if (dm_remove(dc, name) < 0 && errno != ENXIO) { fprintf(stderr, "lpmap: cannot unmap %s\n", name); rc = 1; continue; }
        snprintf(path, sizeof(path), "%s/%s", MAPPER_DIR, name);
        unlink(path);
        fprintf(stderr, "lpmap: unmapped %s\n", name);
    }
    return rc;
}

int main(int argc, char **argv) {
    int dry = 0, unmap = 0, ai = 1;
    while (ai < argc && argv[ai][0] == '-') {
        if (!strcmp(argv[ai], "-n")) dry = 1;
        else if (!strcmp(argv[ai], "-u")) unmap = 1;
        else break;
        ai++;
    }
    if (argc - ai < 2) {
        fprintf(stderr, "usage: lpmap [-n|-u] <metadata-device> <by-name-dir>\n");
        return 1;
    }
    struct lp_header *h;
    uint8_t *tab;
    int rc = load_metadata(argv[ai], &h, &tab);
    if (rc) return rc;
    return unmap ? unmap_all(h, tab) : map_all(h, tab, argv[ai + 1], dry);
}
