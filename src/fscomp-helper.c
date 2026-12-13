/* xplora-fscomp: how much space files really take on a btrfs drive that
 * compresses them (zstd, lzo, zlib), the numbers compsize gives.
 *
 * btrfs only tells the compressed size through BTRFS_IOC_TREE_SEARCH, and the
 * kernel allows that to root only (CAP_SYS_ADMIN). Xplora runs this small
 * program through pkexec. It never sees more than the user could: before
 * touching any path it takes the caller's file system identity (setfsuid,
 * setfsgid and the caller's groups), so every open and stat is checked against
 * the user's own rights, and only the search itself uses root. A file's extents
 * are only looked up through a descriptor the user could open for reading, so
 * nobody learns how well a file they may not read compresses. It reads, never
 * writes, takes no input but its arguments and needs no environment.
 *
 *   xplora-fscomp sum PATH...       totals per compression method, like compsize
 *   xplora-fscomp tree [-x] PATH    the whole tree for Disk usage (binary records)
 *
 * sum prints lines:  algo <none|zlib|lzo|zstd> <disk> <uncompressed> <referenced>
 *                    files <files> <compressed files>, denied <n>, then ok
 * Extents shared by several files (reflinks, snapshots) count once, as in compsize.
 *
 * tree writes records, numbers in host order:
 *   'D' u16 len, name, u64 bytes on disk of the folder itself, u64 dev     enter a folder
 *   'F' u16 len, name, u64 size, u64 on disk, u32 mode, u32 links, u64 dev, u64 inode
 *   'U'                                                                    leave the folder
 *   'E'                                                                    a folder not readable
 *   'S' then for none, zlib, lzo, zstd: u64 disk, u64 uncompressed, u64 referenced
 * The root is the first 'D', with an empty name. A file's on disk size is its
 * share of every extent it uses (a compressed extent counts disk * used / full). */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <grp.h>
#include <pwd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/fsuid.h>
#include <linux/btrfs.h>

#define BTRFS_MAGIC 0x9123683EUL
#define EXTENT_DATA_KEY 108
#define NALGO 4
static const char *algo_name[NALGO] = {"none", "zlib", "lzo", "zstd"};

typedef struct { uint64_t disk, uncomp, refd; } Acc;
static Acc acc[NALGO];
static uint64_t n_files, n_comp, n_denied;
static int one_fs;

/* ------------------------------------------------------------ extents seen (sum mode) */
static uint64_t *seen;
static size_t seen_cap, seen_len;
static int dedupe;

/* open addressing on the extent's disk address; 0 is never a real extent */
static int seen_add(uint64_t k) {
  if (seen_len * 2 >= seen_cap) {
    size_t nc = seen_cap ? seen_cap * 2 : 4096;
    uint64_t *n = calloc(nc, sizeof *n);
    if (!n) return 1;   /* out of memory: count it, numbers get a bit high */
    for (size_t i = 0; i < seen_cap; i++)
      if (seen[i]) {
        size_t h = (seen[i] * 0x9E3779B97F4A7C15ULL) & (nc - 1);
        while (n[h]) h = (h + 1) & (nc - 1);
        n[h] = seen[i];
      }
    free(seen); seen = n; seen_cap = nc;
  }
  size_t h = (k * 0x9E3779B97F4A7C15ULL) & (seen_cap - 1);
  while (seen[h]) { if (seen[h] == k) return 0; h = (h + 1) & (seen_cap - 1); }
  seen[h] = k; seen_len++;
  return 1;
}

static uint64_t le64(const unsigned char *p) { uint64_t v; memcpy(&v, p, 8); return le64toh(v); }

/* the extents of one inode, through an fd of the file itself (its subvolume).
 * *disk gets the file's share on disk; returns 1 when some of it is compressed,
 * 0 when not, -1 when btrfs would not answer */
static int inode_extents(int ffd, uint64_t ino, uint64_t *disk, int count) {
  struct btrfs_ioctl_search_args sa;
  int compressed = 0;
  double share = 0;
  memset(&sa.key, 0, sizeof sa.key);
  sa.key.tree_id = 0;   /* the subvolume of dirfd */
  sa.key.min_objectid = sa.key.max_objectid = ino;
  sa.key.min_type = sa.key.max_type = EXTENT_DATA_KEY;
  sa.key.max_offset = UINT64_MAX;
  sa.key.max_transid = UINT64_MAX;
  for (;;) {
    sa.key.nr_items = 512;
    if (ioctl(ffd, BTRFS_IOC_TREE_SEARCH, &sa) != 0) return -1;
    if (!sa.key.nr_items) break;
    size_t off = 0;
    uint64_t last = 0;
    for (uint32_t i = 0; i < sa.key.nr_items; i++) {
      if (off + sizeof(struct btrfs_ioctl_search_header) > sizeof sa.buf) break;
      struct btrfs_ioctl_search_header h;
      memcpy(&h, sa.buf + off, sizeof h);
      off += sizeof h;
      const unsigned char *it = (const unsigned char *)sa.buf + off;
      off += h.len;
      last = h.offset;
      if (h.type != EXTENT_DATA_KEY || h.objectid != ino || h.len < 21) continue;
      /* btrfs_file_extent_item: generation 8, ram_bytes 8, compression 1,
       * encryption 1, other_encoding 2, type 1, then disk_bytenr, disk_num_bytes,
       * offset, num_bytes (8 each) unless the data is inline */
      uint64_t ram = le64(it + 8);
      unsigned comp = it[16], type = it[20];
      if (comp >= NALGO) comp = 0;
      if (comp) compressed = 1;
      if (type == 0) {   /* inline: the data sits in the item */
        uint64_t len = h.len - 21;
        if (count) { acc[comp].disk += len; acc[comp].uncomp += ram; acc[comp].refd += ram; }
        share += len;
        continue;
      }
      if (h.len < 53) continue;
      uint64_t bytenr = le64(it + 21), dnum = le64(it + 29), num = le64(it + 45);
      if (!bytenr) continue;   /* hole */
      if (count) {
        acc[comp].refd += num;
        if (!dedupe || seen_add(bytenr)) { acc[comp].disk += dnum; acc[comp].uncomp += ram; }
      }
      share += comp && ram ? (double)dnum * num / ram : (double)num;
    }
    if (last == UINT64_MAX) break;
    sa.key.min_offset = last + 1;
  }
  *disk = (uint64_t)(share + 0.5);
  return compressed;
}

static int is_btrfs(int fd) {
  struct statfs sf;
  return fstatfs(fd, &sf) == 0 && (unsigned long)sf.f_type == BTRFS_MAGIC;
}

/* the same pseudo file systems Xplora's own scan skips */
static int pseudo(int fd) {
  struct statfs sf;
  if (fstatfs(fd, &sf) != 0) return 0;
  switch ((unsigned long)sf.f_type) {
  case 0x9fa0: case 0x62656572: case 0x1cd1: case 0x63677270: case 0x27e0eb: case 0x64626720:
  case 0x74726163: case 0x73636673: case 0xcafe4a11: case 0x6165676C: case 0x62656570: case 0x65735543:
  case 0x19800202: case 0xde5e81e4: case 0x42494e4d: case 0x0187: case 0x958458f6: case 0x1373:
    return 1;
  }
  return 0;
}

/* ------------------------------------------------------------ output */
static void put(const void *p, size_t n) { if (fwrite(p, 1, n, stdout) != n) exit(3); }
static void put8(uint8_t v) { put(&v, 1); }
static void put32(uint32_t v) { put(&v, 4); }
static void put64(uint64_t v) { put(&v, 8); }
static void put_name(const char *n) { size_t l = strlen(n); uint16_t s = l > 4096 ? 4096 : l; put(&s, 2); put(n, s); }

/* ------------------------------------------------------------ walking */
static int tree_mode;

/* tree mode: a file with several hard links goes into the totals once */
static uint64_t *links;
static size_t links_cap, links_len;
static int first_link(const struct stat *st) {
  if (st->st_nlink < 2) return 1;
  uint64_t k = (((uint64_t)st->st_dev << 40) ^ st->st_ino) | 1;
  if (links_len * 2 >= links_cap) {
    size_t nc = links_cap ? links_cap * 2 : 256;
    uint64_t *n = calloc(nc, sizeof *n);
    if (!n) return 1;
    for (size_t i = 0; i < links_cap; i++)
      if (links[i]) { size_t h = (links[i] * 0x9E3779B97F4A7C15ULL) & (nc - 1); while (n[h]) h = (h + 1) & (nc - 1); n[h] = links[i]; }
    free(links); links = n; links_cap = nc;
  }
  size_t h = (k * 0x9E3779B97F4A7C15ULL) & (links_cap - 1);
  while (links[h]) { if (links[h] == k) return 0; h = (h + 1) & (links_cap - 1); }
  links[h] = k; links_len++;
  return 1;
}

/* *measured: btrfs gave the extents (and counted them in the totals) */
static uint64_t file_disk(int dirfd, const char *name, int btr, const struct stat *st, int *measured) {
  uint64_t d = (uint64_t)st->st_blocks * 512;
  *measured = 0;
  if (!btr || !S_ISREG(st->st_mode)) return d;
  /* with the user's rights: a file they cannot read keeps the plain size */
  int ffd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
  if (ffd < 0) { n_denied++; return d; }
  struct stat fs;
  uint64_t x = 0;
  int r = -1;
  if (fstat(ffd, &fs) == 0 && fs.st_ino == st->st_ino && fs.st_dev == st->st_dev && S_ISREG(fs.st_mode))
    r = inode_extents(ffd, st->st_ino, &x, dedupe || first_link(st));
  close(ffd);
  if (r >= 0) *measured = 1;
  if (r > 0) { n_comp++; return x; }
  return d;
}

/* sum mode: what btrfs did not tell goes in as stored plainly, the size du shows */
static void sum_plain(const struct stat *st, uint64_t d) {
  if (!S_ISREG(st->st_mode)) return;
  acc[0].disk += d; acc[0].uncomp += st->st_size; acc[0].refd += st->st_size;
}

static void walk(int fd, dev_t dev) {
  DIR *dir = fdopendir(fd);
  if (!dir) { close(fd); return; }
  int btr = is_btrfs(fd);
  struct dirent *e;
  while ((e = readdir(dir))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    struct stat st;
    if (fstatat(fd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
    if (S_ISDIR(st.st_mode)) {
      int cross = st.st_dev != dev;
      if (cross && one_fs) {
        if (tree_mode) { put8('D'); put_name(e->d_name); put64((uint64_t)st.st_blocks * 512); put64(st.st_dev); put8('U'); }
        continue;
      }
      int cfd = openat(fd, e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
      if (cfd >= 0 && cross && pseudo(cfd)) { close(cfd); cfd = -1; if (tree_mode) { put8('D'); put_name(e->d_name); put64((uint64_t)st.st_blocks * 512); put64(st.st_dev); put8('U'); } continue; }
      if (tree_mode) { put8('D'); put_name(e->d_name); put64((uint64_t)st.st_blocks * 512); put64(st.st_dev); }
      if (cfd >= 0) walk(cfd, st.st_dev);
      else { n_denied++; if (tree_mode) put8('E'); }
      if (tree_mode) put8('U');
    } else {
      if (S_ISREG(st.st_mode)) n_files++;
      int m;
      uint64_t d = file_disk(fd, e->d_name, btr, &st, &m);
      if (!tree_mode && !m) sum_plain(&st, d);
      if (tree_mode) {
        put8('F'); put_name(e->d_name); put64(st.st_size); put64(d); put32(st.st_mode); put32((uint32_t)st.st_nlink);
        put64(st.st_dev); put64(st.st_ino);
      }
    }
  }
  closedir(dir);
}

/* the caller's identity for every path; root stays only for the search ioctl */
static int become_caller(void) {
  const char *pu = getenv("PKEXEC_UID");
  uid_t uid = pu ? (uid_t)strtoul(pu, NULL, 10) : getuid();
  if (geteuid() != 0) return 0;   /* run by the user directly: the search will just fail */
  if (uid == 0) return 0;
  struct passwd *pw = getpwuid(uid);
  if (!pw) return -1;
  int ng = 64;
  gid_t *gs = malloc(ng * sizeof *gs);
  if (!gs) return -1;
  if (getgrouplist(pw->pw_name, pw->pw_gid, gs, &ng) < 0) {
    gid_t *g2 = realloc(gs, ng * sizeof *gs);
    if (!g2) { free(gs); return -1; }
    gs = g2;
    if (getgrouplist(pw->pw_name, pw->pw_gid, gs, &ng) < 0) { free(gs); return -1; }
  }
  if (setgroups(ng, gs) != 0) { free(gs); return -1; }
  free(gs);
  setfsgid(pw->pw_gid);
  setfsuid(uid);
  /* both calls return the previous value: asking again tells if it worked */
  if ((uid_t)setfsuid(uid) != uid || (gid_t)setfsgid(pw->pw_gid) != pw->pw_gid) return -1;
  return 0;
}

static int usage(void) {
  fprintf(stderr, "usage: xplora-fscomp sum PATH... | tree [-x] PATH\n");
  return 2;
}

int main(int argc, char **argv) {
  if (argc < 3) return usage();
  {
    const char *pu = getenv("PKEXEC_UID");
    char keep[32] = "";
    if (pu) snprintf(keep, sizeof keep, "%s", pu);
    clearenv();
    if (*keep) setenv("PKEXEC_UID", keep, 1);
  }
  umask(077);
  if (chdir("/") != 0) return 1;
  if (become_caller() != 0) { fprintf(stderr, "xplora-fscomp: could not take the caller's identity\n"); return 1; }
  static char obuf[1 << 16];
  setvbuf(stdout, obuf, _IOFBF, sizeof obuf);
  if (!strcmp(argv[1], "sum")) {
    dedupe = 1;
    for (int i = 2; i < argc; i++) {
      if (argv[i][0] != '/') return usage();
      struct stat st;
      if (lstat(argv[i], &st) != 0) { n_denied++; continue; }
      if (S_ISDIR(st.st_mode)) {
        int fd = open(argv[i], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) { n_denied++; continue; }
        walk(fd, st.st_dev);
      } else {
        /* a single file: its folder gives the subvolume */
        char *dn = strdup(argv[i]);
        if (!dn) return 1;
        char *sl = strrchr(dn, '/');   /* there is one: the path starts with / */
        const char *base = argv[i] + (sl - dn) + 1;
        if (sl == dn) sl[1] = 0; else *sl = 0;
        int dfd = open(dn, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        free(dn);
        n_files++;
        if (dfd < 0) { n_denied++; continue; }
        int m;
        uint64_t d = file_disk(dfd, base, is_btrfs(dfd), &st, &m);
        if (!m) sum_plain(&st, d);
        close(dfd);
      }
    }
    for (int a = 0; a < NALGO; a++)
      if (acc[a].disk || acc[a].uncomp || acc[a].refd)
        printf("algo %s %llu %llu %llu\n", algo_name[a], (unsigned long long)acc[a].disk,
               (unsigned long long)acc[a].uncomp, (unsigned long long)acc[a].refd);
    printf("files %llu %llu\ndenied %llu\nok\n", (unsigned long long)n_files, (unsigned long long)n_comp,
           (unsigned long long)n_denied);
    return fflush(stdout) == 0 ? 0 : 3;
  }
  if (!strcmp(argv[1], "tree")) {
    int i = 2;
    if (!strcmp(argv[i], "-x")) { one_fs = 1; i++; }
    if (i != argc - 1 || argv[i][0] != '/') return usage();
    tree_mode = 1;
    int fd = open(argv[i], O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) { fprintf(stderr, "xplora-fscomp: %s: %s\n", argv[i], strerror(errno)); return 1; }
    put8('D'); put_name(""); put64((uint64_t)st.st_blocks * 512); put64(st.st_dev);
    walk(fd, st.st_dev);
    put8('U');
    put8('S');
    for (int a = 0; a < NALGO; a++) { put64(acc[a].disk); put64(acc[a].uncomp); put64(acc[a].refd); }
    return fflush(stdout) == 0 ? 0 : 3;
  }
  return usage();
}
