
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#include <stb/stb_image.h>

#define WHITE "\033[38;2;255;255;255m"
#define END "\033[0m"
#define BOX_W 24
#define BOX_H 16
#define MAXL 32

#ifndef DATADIR
#define DATADIR "/usr/share/femfetch"
#endif

typedef struct { char *p; size_t n, cap; } buf_t;

static void bgrow(buf_t *b, size_t need) {
    if (b->n + need + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 8192;
    while (c < b->n + need + 1) c *= 2;
    b->p = realloc(b->p, c);
    if (!b->p) _exit(1);
    b->cap = c;
}
static void bput(buf_t *b, const char *s, size_t l) { bgrow(b, l); memcpy(b->p + b->n, s, l); b->n += l; }
static void bstr(buf_t *b, const char *s) { bput(b, s, strlen(s)); }
static void bfmt(buf_t *b, const char *fmt, ...) {
    char t[512]; va_list ap; va_start(ap, fmt);
    int n = vsnprintf(t, sizeof t, fmt, ap); va_end(ap);
    if (n > 0) bput(b, t, (size_t)n < sizeof t ? (size_t)n : sizeof t - 1);
}

static ssize_t slurp(const char *path, char *buf, size_t max) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, max - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = 0;
    return n;
}

static uint8_t *read_file(const char *p, size_t *len) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0) { close(fd); return NULL; }
    size_t sz = (size_t)st.st_size, o = 0;
    uint8_t *b = malloc(sz ? sz : 1);
    while (b && o < sz) {
        ssize_t r = read(fd, b + o, sz - o);
        if (r <= 0) break;
        o += (size_t)r;
    }
    close(fd);
    *len = o;
    return b;
}

static int is_png(const char *p) {
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    unsigned char m[4];
    ssize_t n = read(fd, m, 4);
    close(fd);
    return n == 4 && m[0] == 0x89 && m[1] == 'P' && m[2] == 'N' && m[3] == 'G';
}

static size_t b64enc(const uint8_t *s, size_t n, char *d) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t i = 0, o = 0;
    for (; i + 2 < n; i += 3) {
        uint32_t v = (uint32_t)s[i] << 16 | (uint32_t)s[i + 1] << 8 | s[i + 2];
        d[o++] = T[v >> 18]; d[o++] = T[(v >> 12) & 63]; d[o++] = T[(v >> 6) & 63]; d[o++] = T[v & 63];
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)s[i] << 16;
        d[o++] = T[v >> 18]; d[o++] = T[(v >> 12) & 63]; d[o++] = '='; d[o++] = '=';
    } else if (n - i == 2) {
        uint32_t v = (uint32_t)s[i] << 16 | (uint32_t)s[i + 1] << 8;
        d[o++] = T[v >> 18]; d[o++] = T[(v >> 12) & 63]; d[o++] = T[(v >> 6) & 63]; d[o++] = '=';
    }
    return o;
}

static uint32_t rng_state;
static uint32_t rnd(void) {
    rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
    return rng_state;
}

static char cfgdir[512];

static void init_paths(void) {
    const char *x = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    if (x && *x) { snprintf(cfgdir, sizeof cfgdir, "%s/femfetch", x); return; }
    if (!h || !*h) { struct passwd *pw = getpwuid(getuid()); h = pw ? pw->pw_dir : "/tmp"; }
    snprintf(cfgdir, sizeof cfgdir, "%s/.config/femfetch", h);
}

enum { I_ART, I_USERHOST, I_OS, I_KERNEL, I_DEWMDS, I_UPTIME, I_PACKAGES, I_SHELL, I_TERMINAL, I_CPU, I_GPU,
       I_MEMORY, I_DISK, I_RESOLUTION, I_SWAP, I_BATTERY, I_LOCALIP, I_COUNT };
static const char *item_names[I_COUNT] = { "art", "userhost", "os", "kernel", "dewmds", "uptime", "packages",
                                           "shell", "terminal", "cpu", "gpu", "memory", "disk", "resolution",
                                           "swap", "battery", "localip" };
#define DEFAULT_CFG "art-shell userhost os dewmds shell terminal cpu gpu memory disk\n"
#define DEFAULT_ASCII \
    "⠀⠀⠀⠀⠀⠀⢀⡴⢲⡄⠀⠀⠀⢀⣀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⠀⠀⢀⡞⠀⠀⡇⠀⢀⡴⠋⠁⢸⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⠀⠀⣸⠁⠀⠀⡇⣠⠟⠀⠀⠀⣼⣠⣤⣤⣀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⠀⠀⣿⠀⢠⢤⡿⠃⣀⠀⢀⡞⠉⠁⠀⠀⠈⠙⠶⡄⠀⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⠀⠀⣻⣰⡏⣼⢁⡴⠋⣰⠋⠀⠀⠀⠀⠀⠀⠀⠀⠹⡄⣀⡀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⢀⡾⠋⠉⠁⠀⠙⠁⠞⠁⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⢹⡈⢷⠀⠀⠀⠀\n" \
    "⠀⠀⠀⣼⠁⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠄⠀⠀⠀⠀⠀⠀⠀⢀⣧⡾⠁⠀⠀⠀\n" \
    "⠀⠀⠀⡏⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠄⠀⠀⠀⠀⠀⠀⠀⣾⠃⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⣹⡄⠀⠀⠀⠀⠀⠀⠀⠀⠀⠘⠁⠀⠀⡀⠀⠀⢰⡾⠋⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⢻⡇⣀⡀⠀⠺⣿⠇⠀⣀⣤⣄⣀⣠⣬⣥⣤⠾⠛⠁⠀⠀⠀⠀⠀⠀⠀\n" \
    "⠀⠀⠀⠀⠉⠛⠓⠂⠤⠤⠖⠊⠉⠉⠉⠉⠁⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀⠀\n"

static int order[I_COUNT], n_order, want_art, mode;

static void parse_cfg(char *s) {
    for (char *c = s; *c; c++)
        if (*c == '#') while (*c && *c != '\n') *c++ = ' ';
    unsigned seen = 0;
    char *sv, *t = strtok_r(s, " \t\r\n,", &sv);
    for (; t; t = strtok_r(NULL, " \t\r\n,", &sv)) {
        for (char *c = t; *c; c++) *c = (char)tolower((unsigned char)*c);
        if (!strcmp(t, "art-photo")) { want_art = 2; continue; }
        if (!strcmp(t, "art-shell")) { want_art = 3; continue; }
        if (!strcmp(t, "compact") || !strcmp(t, "minimal")) { mode = 1; continue; }
        if (!strcmp(t, "info") || !strcmp(t, "informal")) { mode = 2; continue; }
        for (int i = 0; i < I_COUNT; i++) {
            if (strcmp(t, item_names[i]) || (seen >> i & 1)) continue;
            seen |= 1u << i;
            if (i == I_ART) want_art = 1; else order[n_order++] = i;
        }
    }
}

static void mkdir_p(const char *path) {
    char t[600];
    snprintf(t, sizeof t, "%s", path);
    for (char *p = t + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(t, 0755); *p = '/'; }
    mkdir(t, 0755);
}

static void write_default(const char *path, const char *str) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) return;
    if (write(fd, str, strlen(str)) < 0) {}
    close(fd);
}

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) return 0;
    int out = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (out >= 0) {
        char b[65536];
        ssize_t n;
        int ok = 1;
        while (ok && (n = read(in, b, sizeof b)) > 0) {
            for (ssize_t o = 0; o < n;) {
                ssize_t w = write(out, b + o, (size_t)(n - o));
                if (w <= 0) { ok = 0; break; }
                o += w;
            }
        }
        close(out);
    }
    close(in);
    return 1;
}

static void install_default(const char *name, const char *builtin) {
    char src[600], dst[600];
    snprintf(src, sizeof src, "%s/preinstall/%s", DATADIR, name);
    snprintf(dst, sizeof dst, "%s/%s", cfgdir, name);
    if (!copy_file(src, dst)) write_default(dst, builtin);
}

static void first_run(void) {
    char p[600], q[900];
    snprintf(p, sizeof p, "%s/arts", cfgdir);
    mkdir_p(p);
    install_default("config.txt", DEFAULT_CFG);
    install_default("art.txt", DEFAULT_ASCII);
    snprintf(q, sizeof q, "%s/preinstall/arts", DATADIR);
    DIR *d = opendir(q);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || e->d_type == DT_DIR) continue;
        char src[1200], dst[1200];
        snprintf(src, sizeof src, "%s/%s", q, e->d_name);
        snprintf(dst, sizeof dst, "%s/%s", p, e->d_name);
        copy_file(src, dst);
    }
    closedir(d);
}

static char lines[MAXL][384];
static int nl;
static void addl(const char *fmt, ...) {
    if (nl >= MAXL) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(lines[nl++], sizeof lines[0], fmt, ap);
    va_end(ap);
}

enum { L_OS, L_KERNEL, L_DE, L_WM, L_DS, L_UPTIME, L_PKGS, L_SHELL, L_TERM, L_CPU, L_GPU, L_MEM, L_DISK, L_RES,
       L_SWAP, L_BAT, L_IP, L_N };
static const char *LABELS[3][L_N] = {
    { "OS", "Kernel", "DE", "WM", "DS", "Uptime", "Packages", "Shell", "Terminal", "CPU", "GPU", "Memory", "Disk",
      "Resolution", "Swap", "Battery", "Local IP" },
    { "os", "krnl", "de", "wm", "ds", "up", "pkgs", "sh", "term", "cpu", "gpu", "mem", "disk", "res",
      "swap", "bat", "ip" },
    { "Operating System", "Kernel", "Desktop Environment", "Window Manager", "Desktop Shell", "Uptime", "Packages",
      "Shell", "Terminal", "Processor", "Graphics Card", "Memory", "Disk (/)", "Display",
      "Swap", "Battery", "Local IP" },
};
static void kv(int l, const char *fmt, ...) {
    if (nl >= MAXL) return;
    char *d = lines[nl];
    int n = snprintf(d, sizeof lines[0], "%s: ", LABELS[mode][l]);
    if (n < 0 || n >= (int)sizeof lines[0]) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(d + n, sizeof lines[0] - (size_t)n, fmt, ap);
    va_end(ap);
    nl++;
}

static int proc_info(int pid, char *comm, size_t cs) {
    char path[48], b[512];
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    if (slurp(path, b, sizeof b) <= 0) return -1;
    char *l = strchr(b, '('), *r = strrchr(b, ')');
    if (!l || !r || r < l) return -1;
    size_t len = (size_t)(r - l - 1);
    if (len >= cs) len = cs - 1;
    memcpy(comm, l + 1, len); comm[len] = 0;
    int ppid = 0;
    if (sscanf(r + 2, "%*c %d", &ppid) != 1) return -1;
    return ppid;
}

static const char *SHELLS[] = { "bash", "zsh", "fish", "sh", "dash", "ksh", "tcsh", "csh", "nu", "xonsh",
                                "elvish", "pwsh", "ash", "oil", "murex", NULL };
static const char *WRAPPERS[] = { "sudo", "su", "doas", "login", "env", "script", "tmux: server", "tmux",
                                  "screen", "nvim", "vim", "ranger", "yazi", "mc", "zellij", NULL };
static int in_list(const char **l, const char *s) {
    for (; *l; l++) if (!strcmp(*l, s)) return 1;
    return 0;
}

enum { P_NONE, P_KITTY, P_ITERM, P_SIXEL };

static int read_long(const char *path, long *v) {
    char b[64];
    if (slurp(path, b, sizeof b) <= 0) return 0;
    *v = strtol(b, NULL, 10);
    return 1;
}

static void apf(char *o, size_t cap, const char *fmt, ...) {
    size_t l = strlen(o);
    if (l >= cap - 1) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(o + l, cap - l, fmt, ap);
    va_end(ap);
}

static void addp(char *o, size_t cap, const char *fmt, ...) {
    size_t l = strlen(o);
    if (l && l + 2 < cap) { memcpy(o + l, ", ", 3); l += 2; }
    if (l >= cap - 1) return;
    va_list ap; va_start(ap, fmt);
    vsnprintf(o + l, cap - l, fmt, ap);
    va_end(ap);
}

static long count_files(const char *path) {
    DIR *d = opendir(path);
    if (!d) return -1;
    long n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.' && e->d_type != DT_DIR) n++;
    closedir(d);
    return n;
}

static int first_hwmon_temp(const char *base, const char **names) {
    DIR *d = opendir(base);
    if (!d) return -1000;
    int res = -1000;
    struct dirent *e;
    while (res == -1000 && (e = readdir(d))) {
        if (strncmp(e->d_name, "hwmon", 5)) continue;
        char p[400], nm[64];
        if (names) {
            snprintf(p, sizeof p, "%s/%s/name", base, e->d_name);
            if (slurp(p, nm, sizeof nm) <= 0) continue;
            nm[strcspn(nm, "\n")] = 0;
            if (!in_list(names, nm)) continue;
        }
        long v;
        snprintf(p, sizeof p, "%s/%s/temp1_input", base, e->d_name);
        if (read_long(p, &v)) res = (int)(v / 1000);
    }
    closedir(d);
    return res;
}

static unsigned long mi(const char *b, const char *key) {
    const char *p = strstr(b, key);
    return p ? strtoul(p + strlen(key), NULL, 10) : 0;
}

static int root_fs(char *fs, size_t fsz, char *src, size_t ssz) {
    static char b[65536];
    if (slurp("/proc/self/mountinfo", b, sizeof b) <= 0) return 0;
    int found = 0;
    char *sv, *line = strtok_r(b, "\n", &sv);
    for (; line; line = strtok_r(NULL, "\n", &sv)) {
        char mp[256];
        if (sscanf(line, "%*s %*s %*s %*s %255s", mp) != 1 || strcmp(mp, "/")) continue;
        char *dash = strstr(line, " - ");
        if (!dash) continue;
        char f[64], s2[256];
        if (sscanf(dash + 3, "%63s %255s", f, s2) != 2) continue;
        snprintf(fs, fsz, "%s", f);
        snprintf(src, ssz, "%s", s2);
        found = 1;
    }
    return found;
}

static int isqrt(unsigned long n) {
    if (!n) return 0;
    unsigned long x = n, y = (x + 1) / 2;
    while (y < x) { x = y; y = (x + n / x) / 2; }
    return (int)x;
}

static void parse_dtd(const unsigned char *q, int w, int h, double *best) {
    unsigned clk = (unsigned)q[0] | ((unsigned)q[1] << 8);
    if (!clk) return;
    unsigned ha = (unsigned)q[2] | ((unsigned)(q[4] >> 4) << 8), hb = (unsigned)q[3] | ((unsigned)(q[4] & 15) << 8);
    unsigned va = (unsigned)q[5] | ((unsigned)(q[7] >> 4) << 8), vb = (unsigned)q[6] | ((unsigned)(q[7] & 15) << 8);
    if ((int)ha != w || (int)va != h || !(ha + hb) || !(va + vb)) return;
    double hz = clk * 10000.0 / ((double)(ha + hb) * (double)(va + vb));
    if (hz > *best) *best = hz;
}

static int edid_probe(const char *conn, int w, int h, double *hz, char *name, int *inch10) {
    char p[320];
    unsigned char e[512];
    snprintf(p, sizeof p, "/sys/class/drm/%s/edid", conn);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    ssize_t n = read(fd, e, sizeof e);
    close(fd);
    if (n < 128 || e[0] || e[1] != 0xFF) return 0;
    *hz = 0; name[0] = 0; *inch10 = 0;
    for (int i = 54; i <= 108; i += 18) {
        const unsigned char *q = e + i;
        if (q[0] | q[1]) parse_dtd(q, w, h, hz);
        else if (!q[2] && q[3] == 0xFC) {
            int j = 0;
            while (j < 13 && q[5 + j] && q[5 + j] != '\n') { name[j] = (char)q[5 + j]; j++; }
            while (j && name[j - 1] == ' ') j--;
            name[j] = 0;
        }
    }
    for (int blk = 1; blk < 4 && (ssize_t)(blk * 128 + 128) <= n; blk++) {
        const unsigned char *x = e + blk * 128;
        if (x[0] != 0x02 || x[2] < 4) continue;
        for (int i = x[2]; i + 18 <= 127; i += 18) {
            if (!(x[i] | x[i + 1])) break;
            parse_dtd(x + i, w, h, hz);
        }
    }
    if (e[21] && e[22]) *inch10 = isqrt((unsigned long)(e[21] * e[21] + e[22] * e[22]) * 10000) * 10 / 254;
    return 1;
}

static void norm_ver(char *v) {
    char t[96];
    size_t o = 0;
    for (const char *p = v; *p && o < sizeof t - 1;) {
        if (isdigit((unsigned char)*p)) {
            while (*p == '0' && isdigit((unsigned char)p[1])) p++;
            while (isdigit((unsigned char)*p) && o < sizeof t - 1) t[o++] = *p++;
        } else t[o++] = *p++;
    }
    t[o] = 0;
    memcpy(v, t, o + 1);
}

static int pkg_version(const char *name, char *out, size_t os) {
    char key[96];
    size_t kl = 0;
    for (const char *p = name; *p && kl < sizeof key - 2; p++) key[kl++] = *p == ' ' ? '-' : (char)tolower((unsigned char)*p);
    key[kl++] = '-';
    key[kl] = 0;
    DIR *d = opendir("/var/lib/pacman/local");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncasecmp(e->d_name, key, kl) || !isdigit((unsigned char)e->d_name[kl])) continue;
            char v[96];
            snprintf(v, sizeof v, "%s", e->d_name + kl);
            char *dash = strrchr(v, '-');
            if (dash) *dash = 0;
            char *colon = strchr(v, ':');
            snprintf(out, os, "%s", colon ? colon + 1 : v);
            norm_ver(out);
            closedir(d);
            return 1;
        }
        closedir(d);
    }
    int fd = open("/var/lib/dpkg/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    int ok = 0;
    if (fstat(fd, &st) == 0 && st.st_size > 0) {
        const char *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (m != MAP_FAILED) {
            const char *end = m + st.st_size;
            char k2[120];
            snprintf(k2, sizeof k2, "\nPackage: %.*s\n", (int)(kl - 1), key);
            const char *p = memmem(m, (size_t)st.st_size, k2, strlen(k2));
            if (p) {
                const char *be = memmem(p + 1, (size_t)(end - p - 1), "\n\n", 2);
                if (!be) be = end;
                const char *v = memmem(p, (size_t)(be - p), "\nVersion: ", 10);
                if (v) {
                    v += 10;
                    char t[96];
                    size_t n = strcspn(v, "\n");
                    if (n >= sizeof t) n = sizeof t - 1;
                    memcpy(t, v, n);
                    t[n] = 0;
                    char *c = strchr(t, ':');
                    char *w = c ? c + 1 : t;
                    w[strcspn(w, "-+~")] = 0;
                    snprintf(out, os, "%s", w);
                    ok = out[0] != 0;
                }
            }
            munmap((void *)m, (size_t)st.st_size);
        }
    }
    close(fd);
    return ok;
}

static const char *de_pkg(const char *de) {
    static const struct { const char *de, *pkg; } M[] = {
        { "KDE Plasma", "plasma-desktop" }, { "GNOME", "gnome-shell" }, { "Xfce", "xfce4-session" },
        { "Cinnamon", "cinnamon" }, { "MATE", "mate-desktop" }, { "LXQt", "lxqt-session" },
        { "Budgie", "budgie-desktop" }, { "COSMIC", "cosmic-session" }, { "Pantheon", "gala" },
        { "LXDE", "lxsession" }, { NULL, NULL }
    };
    for (int i = 0; M[i].de; i++) if (!strcmp(de, M[i].de)) return M[i].pkg;
    return NULL;
}

static void term_emit(const char *name) {
    if (mode != 2) { kv(L_TERM, "%s", name); return; }
    char ver[96] = "";
    const char *tp = getenv("TERM_PROGRAM"), *tv = getenv("TERM_PROGRAM_VERSION");
    if (tp && tv && *tv && !strcasecmp(tp, name)) snprintf(ver, sizeof ver, "%s", tv);
    else pkg_version(name, ver, sizeof ver);
    if (ver[0]) kv(L_TERM, "%s %s", name, ver);
    else kv(L_TERM, "%s", name);
}

static void it_userhost(void) {
    const char *u = getenv("USER");
    if (!u || !*u) { struct passwd *pw = getpwuid(getuid()); u = pw ? pw->pw_name : "user"; }
    char h[128] = "host";
    gethostname(h, sizeof h - 1);
    addl("%s@%s", u, h);
}

static void it_uptime(void) {
    char b[64];
    if (slurp("/proc/uptime", b, sizeof b) <= 0) return;
    long s = (long)atof(b), d = s / 86400, h = s % 86400 / 3600, m = s % 3600 / 60;
    char o[160];
    int n = 0;
    if (d) n += snprintf(o + n, sizeof o - (size_t)n, "%ld day%s, ", d, d == 1 ? "" : "s");
    if (h || d) n += snprintf(o + n, sizeof o - (size_t)n, "%ld hour%s, ", h, h == 1 ? "" : "s");
    snprintf(o + n, sizeof o - (size_t)n, "%ld min%s", m, m == 1 ? "" : "s");
    if (mode == 2) {
        time_t t = time(NULL) - s;
        struct tm tm;
        char ts[40];
        localtime_r(&t, &tm);
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M", &tm);
        kv(L_UPTIME, "%s (since %s)", o, ts);
    } else kv(L_UPTIME, "%s", o);
}

static void it_os(const struct utsname *u) {
    char b[4096], name[128] = "Linux";
    ssize_t n = slurp("/etc/os-release", b, sizeof b);
    if (n <= 0) n = slurp("/usr/lib/os-release", b, sizeof b);
    if (n > 0) {
        char *p = strstr(b, "PRETTY_NAME=");
        if (p && (p == b || p[-1] == '\n')) {
            p += 12;
            char q = 0;
            if (*p == '"' || *p == '\'') q = *p++;
            size_t i = 0;
            while (*p && *p != '\n' && *p != q && i < sizeof name - 1) name[i++] = *p++;
            name[i] = 0;
        }
    }
    if (mode == 2) kv(L_OS, "%s %s", name, u->machine);
    else kv(L_OS, "%s", name);
}

static const struct { const char *key, *name; } DES[] = {
    { "kde", "KDE Plasma" }, { "gnome", "GNOME" }, { "xfce", "Xfce" }, { "cinnamon", "Cinnamon" },
    { "mate", "MATE" }, { "lxqt", "LXQt" }, { "lxde", "LXDE" }, { "budgie", "Budgie" },
    { "pantheon", "Pantheon" }, { "cosmic", "COSMIC" }, { "deepin", "Deepin" }, { "unity", "Unity" },
    { "ukui", "UKUI" }, { "cutefish", "Cutefish" }, { "enlightenment", "Enlightenment" },
    { "gnome-classic", "GNOME Classic" }, { "plasma", "KDE Plasma" }, { NULL, NULL }
};
static const char *WMS[] = { "i3", "bspwm", "dwm", "awesome", "openbox", "sway", "Hyprland", "river", "niri",
                             "labwc", "qtile", "herbstluftwm", "xmonad", "wayfire", "mango", "mangowc", "dwl",
                             "leftwm", "fluxbox", "icewm", "jwm", "spectrwm", "hikari", "cage", "scroll",
                             "miracle-wm", "sowm", "ratpoison", "stumpwm", "berry", "cwm", NULL };
static const char *DSS[] = { "waybar", "eww", "ags", "quickshell", "qs", "noctalia-shell", "dms", "hyprpanel",
                             "polybar", "tint2", "yambar", "lemonbar", "fabric", "caelestia", "i3bar",
                             "swaybar", "ironbar", "sfwbar", "nwg-panel", "xfce4-panel", "lxpanel", NULL };

static const char *match_de(const char *s) {
    if (!s) return NULL;
    char t[64];
    while (*s) {
        size_t n = strcspn(s, ":");
        if (n >= sizeof t) n = sizeof t - 1;
        memcpy(t, s, n); t[n] = 0;
        const char *k = t;
        if (!strncasecmp(k, "X-", 2)) k += 2;
        for (int i = 0; DES[i].key; i++)
            if (!strcasecmp(k, DES[i].key)) return DES[i].name;
        s += n;
        if (*s == ':') s++;
    }
    return NULL;
}

static void scan_procs(char *wm, size_t ws, char *ds, size_t dss) {
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *e;
    char path[320], c[64];
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/comm", e->d_name);
        ssize_t n = slurp(path, c, sizeof c);
        if (n <= 0) continue;
        if (c[n - 1] == '\n') c[n - 1] = 0;
        if (wm && !wm[0] && in_list(WMS, c)) snprintf(wm, ws, "%s", c);
        if (!ds[0] && in_list(DSS, c)) snprintf(ds, dss, "%s", c);
        if ((!wm || wm[0]) && ds[0]) break;
    }
    closedir(d);
}

static void it_dewmds(void) {
    const char *xcd = getenv("XDG_CURRENT_DESKTOP"), *xsd = getenv("XDG_SESSION_DESKTOP"),
               *dsk = getenv("DESKTOP_SESSION");
    const char *st = getenv("XDG_SESSION_TYPE");
    char sess[32] = "";
    if (mode == 2 && st && *st)
        snprintf(sess, sizeof sess, " (%s)", !strcmp(st, "wayland") ? "Wayland" : !strcmp(st, "x11") ? "X11" : st);

    const char *de = match_de(xcd);
    if (!de) de = match_de(xsd);
    if (!de) de = match_de(dsk);
    if (de) {
        char dv[96] = "";
        const char *pk = mode == 2 ? de_pkg(de) : NULL;
        if (pk) pkg_version(pk, dv, sizeof dv);
        kv(L_DE, "%s%s%s%s", de, dv[0] ? " " : "", dv, sess);
        return;
    }

    char wm[64] = "", ds[64] = "";
    const char *src = (xcd && *xcd) ? xcd : (xsd && *xsd) ? xsd : (dsk && *dsk) ? dsk : NULL;
    if (src) {
        size_t n = strcspn(src, ":");
        if (n >= sizeof wm) n = sizeof wm - 1;
        memcpy(wm, src, n); wm[n] = 0;
    }
    scan_procs(wm, sizeof wm, ds, sizeof ds);
    if (!wm[0] && !ds[0]) return;
    char wv[96] = "", dv[96] = "";
    if (mode == 2) {
        if (wm[0]) pkg_version(wm, wv, sizeof wv);
        if (ds[0]) pkg_version(ds, dv, sizeof dv);
    }
    if (wm[0]) kv(L_WM, "%s%s%s%s", wm, wv[0] ? " " : "", wv, sess);
    kv(L_DS, "%s%s%s", ds[0] ? ds : "none", dv[0] ? " " : "", dv);
}

static const char *kernel_date(const char *v) {
    const char *p = v;
    for (;;) {
        while (*p == ' ') p++;
        if (!*p) return p;
        const char *t = p;
        int up = 1;
        for (; *t && *t != ' '; t++)
            if (!(isupper((unsigned char)*t) || isdigit((unsigned char)*t) || *t == '_' || *t == '#' || *t == '-')) up = 0;
        if (!up && *p != '#') return p;
        p = t;
    }
}

static void it_kernel(const struct utsname *u) {
    const char *dt = mode == 2 ? kernel_date(u->version) : "";
    if (*dt) kv(L_KERNEL, "%s (%.80s)", u->release, dt);
    else kv(L_KERNEL, "%s", u->release);
}

static void it_shell(void) {
    char comm[64] = "";
    proc_info(getppid(), comm, sizeof comm);
    const char *name = NULL;
    if (comm[0] && in_list(SHELLS, comm)) name = comm;
    else {
        const char *sh = getenv("SHELL");
        if (sh && *sh) { const char *b = strrchr(sh, '/'); name = b ? b + 1 : sh; }
    }
    if (!name) return;
    char ver[96];
    if (mode == 2 && pkg_version(name, ver, sizeof ver)) kv(L_SHELL, "%s %s", name, ver);
    else kv(L_SHELL, "%s", name);
}

static void it_terminal(void) {
    const char *tp = getenv("TERM_PROGRAM"), *term = getenv("TERM");
    const char *name = NULL;
    if (getenv("KITTY_WINDOW_ID")) name = "kitty";
    else if (getenv("WEZTERM_PANE")) name = "WezTerm";
    else if (getenv("ALACRITTY_SOCKET") || getenv("ALACRITTY_LOG")) name = "Alacritty";
    else if (getenv("KONSOLE_VERSION")) name = "Konsole";
    else if (getenv("GNOME_TERMINAL_SCREEN")) name = "GNOME Terminal";
    else if (getenv("GHOSTTY_RESOURCES_DIR")) name = "Ghostty";
    else if (tp && *tp && strcmp(tp, "tmux")) {
        if (!strcmp(tp, "iTerm.app")) name = "iTerm2";
        else if (!strcmp(tp, "vscode")) name = "VS Code";
        else if (!strcmp(tp, "Apple_Terminal")) name = "Terminal.app";
        else name = tp;
    } else if (term && !strncmp(term, "foot", 4)) name = "foot";
    if (name) { term_emit(name); return; }

    char comm[64];
    int pid = getppid();
    for (int i = 0; i < 12 && pid > 1; i++) {
        int pp = proc_info(pid, comm, sizeof comm);
        if (pp < 0) break;
        if (!in_list(SHELLS, comm) && !in_list(WRAPPERS, comm)) {
            if (!strcmp(comm, "sshd") || !strncmp(comm, "sshd", 4)) break;
            size_t l = strlen(comm);
            while (l && comm[l - 1] == '-') comm[--l] = 0;
            term_emit(comm);
            return;
        }
        pid = pp;
    }
    if (term && *term) term_emit(term);
}

static void squeeze(char *s, const char *needle) {
    size_t nl_ = strlen(needle);
    char *p;
    while ((p = strstr(s, needle))) memmove(p, p + nl_, strlen(p + nl_) + 1);
}

static const char *CPU_HWMON[] = { "coretemp", "k10temp", "zenpower", "cpu_thermal", "cpu-thermal", "soc_thermal", NULL };

static void cpu_emit(const char *name) {
    if (mode != 2) { kv(L_CPU, "%s", name); return; }
    long n = sysconf(_SC_NPROCESSORS_ONLN), mx = 0;
    char o[300];
    snprintf(o, sizeof o, "%s (%ld thread%s)", name, n, n == 1 ? "" : "s");
    if (read_long("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq", &mx) && mx > 0)
        apf(o, sizeof o, " @ %.2f GHz", (double)mx / 1e6);
    else {
        char b[1024];
        if (slurp("/proc/cpuinfo", b, sizeof b) > 0) {
            const char *q = strstr(b, "cpu MHz");
            if (q && (q = strchr(q, ':'))) apf(o, sizeof o, " @ %.2f GHz", atof(q + 1) / 1000.0);
        }
    }
    int t = first_hwmon_temp("/sys/class/hwmon", CPU_HWMON);
    if (t > -500) apf(o, sizeof o, ", %d°C", t);
    kv(L_CPU, "%s", o);
}

static void it_cpu(void) {
    char b[1024], name[128] = "";
    ssize_t n = slurp("/proc/cpuinfo", b, sizeof b);
    if (n > 0) {
        static const char *keys[] = { "model name", "Model Name", "Hardware", "cpu model", "Processor", NULL };
        for (int k = 0; keys[k] && !name[0]; k++) {
            char *p = b;
            while ((p = strstr(p, keys[k]))) {
                if (p == b || p[-1] == '\n') {
                    char *c = strchr(p, ':');
                    if (c) {
                        c++; while (*c == ' ' || *c == '\t') c++;
                        size_t i = 0;
                        while (*c && *c != '\n' && i < sizeof name - 1) name[i++] = *c++;
                        name[i] = 0;
                    }
                    break;
                }
                p++;
            }
        }
    }
    if (!name[0]) {
        ssize_t m = slurp("/proc/device-tree/model", name, sizeof name);
        if (m <= 0) snprintf(name, sizeof name, "Unknown");
    }
    char *at = strstr(name, " @ ");
    if (at) *at = 0;
    squeeze(name, "(R)"); squeeze(name, "(TM)"); squeeze(name, "(tm)");
    squeeze(name, " CPU"); squeeze(name, " Processor"); squeeze(name, "  ");
    size_t l = strlen(name);
    while (l && name[l - 1] == ' ') name[--l] = 0;
    cpu_emit(name);
}

static int pci_lookup(unsigned vid, unsigned did, char *out, size_t os) {
    static const char *files[] = { "/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/usr/share/pci.ids", NULL };
    int fd = -1;
    for (int i = 0; files[i] && fd < 0; i++) fd = open(files[i], O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) { close(fd); return 0; }
    const char *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return 0;
    const char *end = m + st.st_size;
    int found = 0;
    char vk[16], dk[16];
    snprintf(vk, sizeof vk, "\n%04x  ", vid);
    snprintf(dk, sizeof dk, "%04x  ", did);
    const char *p = memmem(m, (size_t)st.st_size, vk, strlen(vk));
    if (p) {
        p += 1;
        p = memchr(p, '\n', (size_t)(end - p));
        while (p && p + 1 < end) {
            p++;
            if (*p == '#') { p = memchr(p, '\n', (size_t)(end - p)); continue; }
            if (*p != '\t') break;
            if (p[1] != '\t' && p + 7 < end && !memcmp(p + 1, dk, 6)) {
                const char *s = p + 7, *e = memchr(s, '\n', (size_t)(end - s));
                if (!e) e = end;
                const char *lb = memchr(s, '[', (size_t)(e - s)), *rb = NULL;
                for (const char *q = e; q > s; q--) if (q[-1] == ']') { rb = q - 1; break; }
                if (lb && rb && rb > lb) { s = lb + 1; e = rb; }
                size_t n = (size_t)(e - s);
                if (n >= os) n = os - 1;
                memcpy(out, s, n); out[n] = 0;
                found = 1;
                break;
            }
            p = memchr(p, '\n', (size_t)(end - p));
        }
    }
    munmap((void *)m, (size_t)st.st_size);
    return found;
}

static void gpu_emit(const char *full, const char *card) {
    if (mode != 2) { kv(L_GPU, "%s", full); return; }
    char dev[320], p[400], b[128], c[64], det[300] = "", dr[200] = "";
    snprintf(dev, sizeof dev, "/sys/class/drm/%s/device", card);
    snprintf(p, sizeof p, "%s/driver", dev);
    ssize_t r = readlink(p, b, sizeof b - 1);
    if (r > 0) {
        b[r] = 0;
        const char *drv = strrchr(b, '/');
        drv = drv ? drv + 1 : b;
        char vp[200], ver[64] = "";
        snprintf(vp, sizeof vp, "/sys/module/%s/version", drv);
        if (slurp(vp, ver, sizeof ver) > 0) ver[strcspn(ver, "\n")] = 0;
        snprintf(dr, sizeof dr, "%s%s%s", drv, ver[0] ? " " : "", ver);
    }
    char sp[32];
    snprintf(p, sizeof p, "%s/current_link_speed", dev);
    if (slurp(p, c, sizeof c) > 0 && sscanf(c, "%31s", sp) == 1 && isdigit((unsigned char)sp[0])) {
        if (dr[0]) apf(dr, sizeof dr, " @ %s GT/s", sp);
        else snprintf(dr, sizeof dr, "%s GT/s", sp);
    }
    if (dr[0]) addp(det, sizeof det, "%s", dr);
    long v, v2;
    snprintf(p, sizeof p, "%s/mem_info_vram_total", dev);
    if (read_long(p, &v) && v > 0) {
        snprintf(p, sizeof p, "%s/mem_info_vram_used", dev);
        if (read_long(p, &v2)) addp(det, sizeof det, "VRAM %.2f / %.2f GiB", (double)v2 / 1073741824.0, (double)v / 1073741824.0);
        else addp(det, sizeof det, "VRAM %.2f GiB", (double)v / 1073741824.0);
    }
    snprintf(p, sizeof p, "%s/hwmon", dev);
    int t = first_hwmon_temp(p, NULL);
    if (t > -500) addp(det, sizeof det, "%d°C", t);
    if (det[0]) kv(L_GPU, "%s (%s)", full, det);
    else kv(L_GPU, "%s", full);
}

static void it_gpu(void) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return;
    struct dirent *e;
    unsigned seen[8][2]; int ns = 0;
    while ((e = readdir(d)) && ns < 4) {
        if (strncmp(e->d_name, "card", 4)) continue;
        const char *q = e->d_name + 4;
        if (!*q) continue;
        int ok = 1;
        for (; *q; q++) if (!isdigit((unsigned char)*q)) { ok = 0; break; }
        if (!ok) continue;
        char path[320], b[32];
        snprintf(path, sizeof path, "/sys/class/drm/%s/device/class", e->d_name);
        if (slurp(path, b, sizeof b) <= 0) continue;
        if ((strtoul(b, NULL, 16) >> 16) != 3) continue;
        snprintf(path, sizeof path, "/sys/class/drm/%s/device/vendor", e->d_name);
        if (slurp(path, b, sizeof b) <= 0) continue;
        unsigned vid = (unsigned)strtoul(b, NULL, 16);
        snprintf(path, sizeof path, "/sys/class/drm/%s/device/device", e->d_name);
        if (slurp(path, b, sizeof b) <= 0) continue;
        unsigned did = (unsigned)strtoul(b, NULL, 16);
        int dup = 0;
        for (int i = 0; i < ns; i++) if (seen[i][0] == vid && seen[i][1] == did) dup = 1;
        if (dup) continue;
        seen[ns][0] = vid; seen[ns][1] = did; ns++;
        char name[160];
        const char *pre = vid == 0x10de ? "NVIDIA " : (vid == 0x1002 || vid == 0x1022) ? "AMD " : vid == 0x8086 ? "Intel " : "";
        char full[220];
        if (pci_lookup(vid, did, name, sizeof name)) snprintf(full, sizeof full, "%s%s", pre, name);
        else snprintf(full, sizeof full, "%s%04x:%04x", pre, vid, did);
        gpu_emit(full, e->d_name);
    }
    closedir(d);
}

static void it_memory(void) {
    char b[2048];
    if (slurp("/proc/meminfo", b, sizeof b) <= 0) return;
    unsigned long tot = mi(b, "MemTotal:"), av = mi(b, "MemAvailable:");
    if (!tot || av > tot) return;
    double g = 1048576.0, used = (double)(tot - av);
    if (mode == 2)
        kv(L_MEM, "%.2f GiB / %.2f GiB (%.0f%%), cached %.2f GiB, buffers %.2f GiB, shared %.2f GiB", used / g,
           (double)tot / g, used * 100.0 / (double)tot, (double)mi(b, "\nCached:") / g, (double)mi(b, "Buffers:") / g,
           (double)mi(b, "Shmem:") / g);
    else kv(L_MEM, "%.2f GiB / %.2f GiB", used / g, (double)tot / g);
}

static void it_swap(void) {
    char b[2048];
    if (slurp("/proc/meminfo", b, sizeof b) <= 0) return;
    unsigned long tot = mi(b, "SwapTotal:"), fr = mi(b, "SwapFree:");
    if (!tot || fr > tot) return;
    double g = 1048576.0, used = (double)(tot - fr);
    if (mode == 2) kv(L_SWAP, "%.2f GiB / %.2f GiB (%.0f%%)", used / g, (double)tot / g, used * 100.0 / (double)tot);
    else kv(L_SWAP, "%.2f GiB / %.2f GiB", used / g, (double)tot / g);
}

static long count_dirs(const char *path) {
    DIR *d = opendir(path);
    if (!d) return -1;
    long n = 0;
    struct dirent *e;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.' && (e->d_type == DT_DIR || e->d_type == DT_UNKNOWN)) n++;
    closedir(d);
    return n;
}

static long dpkg_count(void) {
    int fd = open("/var/lib/dpkg/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_size <= 0) { close(fd); return -1; }
    const char *m = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return -1;
    static const char k[] = "\nStatus: install ok installed";
    const char *p = m, *e = m + st.st_size;
    long n = 0;
    while ((p = memmem(p, (size_t)(e - p), k, sizeof k - 1))) { n++; p += sizeof k - 1; }
    munmap((void *)m, (size_t)st.st_size);
    return n;
}

static int addpk(char *o, int n, size_t cap, long c, const char *nm) {
    if (c <= 0 || n > (int)cap - 40) return n;
    return n + snprintf(o + n, cap - (size_t)n, "%s%ld (%s)", n ? ", " : "", c, nm);
}

static void it_packages(void) {
    char o[160];
    int n = 0;
    long c = count_dirs("/var/lib/pacman/local");
    n = addpk(o, n, sizeof o, c, "pacman");
    if (c <= 0) n = addpk(o, n, sizeof o, dpkg_count(), "dpkg");
    long fp = count_dirs("/var/lib/flatpak/app");
    const char *h = getenv("HOME");
    if (h && *h) {
        char p[600];
        snprintf(p, sizeof p, "%s/.local/share/flatpak/app", h);
        long u = count_dirs(p);
        if (u > 0) fp = (fp > 0 ? fp : 0) + u;
    }
    n = addpk(o, n, sizeof o, fp, "flatpak");
    if (mode == 2 && h && *h) {
        char cp[600];
        snprintf(cp, sizeof cp, "%s/.cargo/bin", h);
        n = addpk(o, n, sizeof o, count_files(cp), "cargo");
    }
    if (n) kv(L_PKGS, "%s", o);
}

static void it_disk(void) {
    struct statvfs s;
    if (statvfs("/", &s) != 0 || !s.f_blocks) return;
    double fr = (double)s.f_frsize, g = 1073741824.0;
    double tot = (double)s.f_blocks * fr, used = (double)(s.f_blocks - s.f_bfree) * fr, avail = (double)s.f_bavail * fr;
    if (mode != 2) { kv(L_DISK, "%.2f GiB / %.2f GiB", used / g, tot / g); return; }
    char fs[64] = "", src[256] = "", o[400];
    double base = used + avail > 0 ? used + avail : 1;
    snprintf(o, sizeof o, "%.2f GiB / %.2f GiB (%.0f%%)", used / g, tot / g, used * 100.0 / base);
    if (root_fs(fs, sizeof fs, src, sizeof src)) apf(o, sizeof o, ", %s on %s", fs, src);
    kv(L_DISK, "%s", o);
}

static void it_resolution(void) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return;
    char o[512] = "";
    int cnt = 0;
    struct dirent *e;
    while ((e = readdir(d)) && cnt < 4) {
        if (strncmp(e->d_name, "card", 4)) continue;
        const char *dash = strchr(e->d_name, '-');
        if (!dash) continue;
        char path[320], b[256];
        snprintf(path, sizeof path, "/sys/class/drm/%s/status", e->d_name);
        if (slurp(path, b, sizeof b) <= 0 || strncmp(b, "connected", 9)) continue;
        snprintf(path, sizeof path, "/sys/class/drm/%s/enabled", e->d_name);
        if (slurp(path, b, sizeof b) > 0 && strncmp(b, "enabled", 7)) continue;
        snprintf(path, sizeof path, "/sys/class/drm/%s/modes", e->d_name);
        if (slurp(path, b, sizeof b) <= 0) continue;
        char *x = strchr(b, '\n');
        if (x) *x = 0;
        if (!b[0]) continue;
        char one[300];
        if (mode == 2) {
            int w = 0, h = 0, inch10 = 0;
            double hz = 0;
            char name[16] = "", det[120] = "";
            if (sscanf(b, "%dx%d", &w, &h) != 2) { w = 0; h = 0; }
            int ok = edid_probe(e->d_name, w, h, &hz, name, &inch10);
            snprintf(one, sizeof one, "%s", b);
            if (ok && hz > 0) apf(one, sizeof one, " @ %.0f Hz", hz);
            if (ok && inch10) addp(det, sizeof det, "%d.%d\"", inch10 / 10, inch10 % 10);
            addp(det, sizeof det, "%s", dash + 1);
            apf(one, sizeof one, " (%s)", det);
        } else snprintf(one, sizeof one, "%s", b);
        addp(o, sizeof o, "%s", one);
        cnt++;
    }
    closedir(d);
    if (o[0]) kv(L_RES, "%s", o);
}

static void it_localip(void) {
    struct ifaddrs *ifa, *i;
    if (getifaddrs(&ifa) != 0) return;
    static const char *skip[] = { "docker", "veth", "br-", "virbr", "lxcbr", NULL };
    char o[300] = "";
    for (i = ifa; i; i = i->ifa_next) {
        if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
        if (!(i->ifa_flags & IFF_UP) || (i->ifa_flags & IFF_LOOPBACK)) continue;
        int bad = 0;
        for (int k = 0; skip[k]; k++) if (!strncmp(i->ifa_name, skip[k], strlen(skip[k]))) bad = 1;
        if (bad) continue;
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &((struct sockaddr_in *)(void *)i->ifa_addr)->sin_addr, ip, sizeof ip);
        if (mode == 2) addp(o, sizeof o, "%s (%s)", ip, i->ifa_name);
        else addp(o, sizeof o, "%s", ip);
    }
    freeifaddrs(ifa);
    if (o[0]) kv(L_IP, "%s", o);
}

static void it_battery(void) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "BAT", 3)) continue;
        char p[320], st[32] = "Unknown", det[160] = "";
        long cap, full, design, cyc;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/capacity", e->d_name);
        if (!read_long(p, &cap)) continue;
        snprintf(p, sizeof p, "/sys/class/power_supply/%s/status", e->d_name);
        if (slurp(p, st, sizeof st) > 0) st[strcspn(st, "\n")] = 0;
        addp(det, sizeof det, "%s", st);
        if (mode == 2) {
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_full", e->d_name);
            int ok = read_long(p, &full);
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/energy_full_design", e->d_name);
            ok = ok && read_long(p, &design);
            if (!ok) {
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_full", e->d_name);
                ok = read_long(p, &full);
                snprintf(p, sizeof p, "/sys/class/power_supply/%s/charge_full_design", e->d_name);
                ok = ok && read_long(p, &design);
            }
            if (ok && design > 0) addp(det, sizeof det, "health %ld%%", full * 100 / design);
            snprintf(p, sizeof p, "/sys/class/power_supply/%s/cycle_count", e->d_name);
            if (read_long(p, &cyc) && cyc > 0) addp(det, sizeof det, "%ld cycles", cyc);
        }
        kv(L_BAT, "%ld%% (%s)", cap, det);
    }
    closedir(d);
}

static int detect_proto(void) {
    const char *ov = getenv("FEMFETCH_IMAGE");
    if (ov) return !strcmp(ov, "kitty") ? P_KITTY : !strcmp(ov, "iterm") ? P_ITERM : !strcmp(ov, "sixel") ? P_SIXEL : P_NONE;
    if (!isatty(1) || getenv("TMUX") || getenv("STY")) return P_NONE;
    const char *term = getenv("TERM"), *tp = getenv("TERM_PROGRAM");
    if (getenv("WEZTERM_PANE") || (tp && (!strcmp(tp, "WezTerm") || !strcmp(tp, "iTerm.app")))) return P_ITERM;
    if (getenv("KITTY_WINDOW_ID") || getenv("GHOSTTY_RESOURCES_DIR") || (tp && !strcmp(tp, "ghostty")) ||
        (term && (!strcmp(term, "xterm-kitty") || !strcmp(term, "xterm-ghostty"))))
        return P_KITTY;
    if (term && (!strncmp(term, "foot", 4) || !strncmp(term, "mlterm", 6))) return P_SIXEL;
    return P_NONE;
}

static int pick_art(char *out, size_t os) {
    char dir[600];
    snprintf(dir, sizeof dir, "%s/arts", cfgdir);
    DIR *d = opendir(dir);
    if (!d) return 0;
    uint32_t seed = 0;
    if (getrandom(&seed, sizeof seed, 0) != (ssize_t)sizeof seed) seed = (uint32_t)getpid() * 2654435761u;
    rng_state = seed ? seed : 0x9e3779b9u;
    int cnt = 0;
    char name[256] = "";
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || e->d_type == DT_DIR) continue;
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || (strcasecmp(dot, ".png") && strcasecmp(dot, ".jpg") && strcasecmp(dot, ".jpeg"))) continue;
        cnt++;
        if (rnd() % (uint32_t)cnt == 0) snprintf(name, sizeof name, "%s", e->d_name);
    }
    closedir(d);
    if (!cnt) return 0;
    snprintf(out, os, "%s/%s", dir, name);
    return 1;
}

static uint8_t *load_scaled(const char *path, int tw, int th) {
    int w, h, c;
    uint8_t *src = stbi_load(path, &w, &h, &c, 3);
    if (!src) return NULL;
    uint8_t *dst = malloc((size_t)tw * th * 3);
    if (!dst) { stbi_image_free(src); return NULL; }
    for (int y = 0; y < th; y++) {
        int y0 = (int)((int64_t)y * h / th), y1 = (int)((int64_t)(y + 1) * h / th);
        if (y1 <= y0) y1 = y0 + 1;
        for (int x = 0; x < tw; x++) {
            int x0 = (int)((int64_t)x * w / tw), x1 = (int)((int64_t)(x + 1) * w / tw);
            if (x1 <= x0) x1 = x0 + 1;
            uint32_t r = 0, g = 0, b = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t *px = src + ((size_t)yy * w + x0) * 3;
                for (int xx = x0; xx < x1; xx++, px += 3) { r += px[0]; g += px[1]; b += px[2]; }
            }
            uint32_t n = (uint32_t)(x1 - x0) * (uint32_t)(y1 - y0);
            uint8_t *o = dst + ((size_t)y * tw + x) * 3;
            o[0] = (uint8_t)(r / n); o[1] = (uint8_t)(g / n); o[2] = (uint8_t)(b / n);
        }
    }
    stbi_image_free(src);
    return dst;
}

static void kitty_send(buf_t *o, const char *ctrl, const uint8_t *data, size_t len) {
    size_t bl = ((len + 2) / 3) * 4;
    char *b = malloc(bl + 4);
    if (!b) return;
    bl = b64enc(data, len, b);
    size_t off = 0; int first = 1;
    while (off < bl) {
        size_t c = bl - off > 4096 ? 4096 : bl - off;
        int more = off + c < bl;
        if (first) { bfmt(o, "\033_G%s,m=%d;", ctrl, more); first = 0; }
        else bfmt(o, "\033_Gm=%d,q=2;", more);
        bput(o, b + off, c);
        bstr(o, "\033\\");
        off += c;
    }
    free(b);
}

static void sixel_encode(buf_t *o, const uint8_t *rgb, int tw, int th) {
    uint8_t *idx = malloc((size_t)tw * th), *bits = calloc(256, (size_t)tw);
    if (!idx || !bits) { free(idx); free(bits); return; }
    for (size_t i = 0, n = (size_t)tw * th; i < n; i++) {
        const uint8_t *p = rgb + i * 3;
        idx[i] = (uint8_t)((p[0] & 0xE0) | ((p[1] & 0xE0) >> 3) | (p[2] >> 6));
    }
    bfmt(o, "\033Pq\"1;1;%d;%d", tw, th);
    for (int i = 0; i < 256; i++)
        bfmt(o, "#%d;2;%d;%d;%d", i, (i >> 5) * 100 / 7, ((i >> 2) & 7) * 100 / 7, (i & 3) * 100 / 3);
    for (int y0 = 0; y0 < th; y0 += 6) {
        uint8_t used[256] = { 0 };
        for (int dy = 0; dy < 6 && y0 + dy < th; dy++) {
            const uint8_t *row = idx + (size_t)(y0 + dy) * tw;
            for (int x = 0; x < tw; x++) { bits[(size_t)row[x] * tw + x] |= (uint8_t)(1 << dy); used[row[x]] = 1; }
        }
        int first = 1;
        for (int c = 0; c < 256; c++) {
            if (!used[c]) continue;
            if (!first) bput(o, "$", 1);
            first = 0;
            bfmt(o, "#%d", c);
            uint8_t *row = bits + (size_t)c * tw;
            for (int x = 0; x < tw;) {
                uint8_t v = row[x]; int run = 1;
                while (x + run < tw && row[x + run] == v) run++;
                char ch = (char)(63 + v);
                if (run > 3) bfmt(o, "!%d%c", run, ch);
                else for (int k = 0; k < run; k++) bput(o, &ch, 1);
                x += run;
            }
            memset(row, 0, (size_t)tw);
        }
        bput(o, "-", 1);
    }
    bstr(o, "\033\\");
    free(idx); free(bits);
}

static int render_image(buf_t *o, int proto, const char *path) {
    int iw, ih, comp;
    if (!stbi_info(path, &iw, &ih, &comp) || iw <= 0 || ih <= 0) return 0;

    struct winsize ws = { 0 };
    ioctl(1, TIOCGWINSZ, &ws);
    int cw = (ws.ws_xpixel && ws.ws_col) ? ws.ws_xpixel / ws.ws_col : 10;
    int ch = (ws.ws_ypixel && ws.ws_row) ? ws.ws_ypixel / ws.ws_row : 20;
    if (cw < 1) cw = 10;
    if (ch < 1) ch = 20;

    double sw = (double)(BOX_W * cw) / iw, sh = (double)(BOX_H * ch) / ih;
    double sc = sw < sh ? sw : sh;
    int tw = (int)(iw * sc + 0.5), th = (int)(ih * sc + 0.5);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    int rows = (th + ch - 1) / ch;

    if (proto == P_KITTY) {
        char ctrl[96];
        if (is_png(path)) {
            int via_file = !getenv("SSH_CONNECTION");
            snprintf(ctrl, sizeof ctrl, "a=T,f=100,t=%c,%s,C=1,q=2", via_file ? 'f' : 'd', sw <= sh ? "c=24" : "r=16");
            if (via_file) kitty_send(o, ctrl, (const uint8_t *)path, strlen(path));
            else {
                size_t len; uint8_t *d = read_file(path, &len);
                if (!d) return 0;
                kitty_send(o, ctrl, d, len);
                free(d);
            }
        } else {
            uint8_t *rgb = load_scaled(path, tw, th);
            if (!rgb) return 0;
            snprintf(ctrl, sizeof ctrl, "a=T,f=24,s=%d,v=%d,C=1,q=2", tw, th);
            kitty_send(o, ctrl, rgb, (size_t)tw * th * 3);
            free(rgb);
        }
    } else if (proto == P_ITERM) {
        size_t len; uint8_t *d = read_file(path, &len);
        if (!d || !len) { free(d); return 0; }
        char *b = malloc(((len + 2) / 3) * 4 + 4);
        if (!b) { free(d); return 0; }
        size_t bl = b64enc(d, len, b);
        bfmt(o, "\033]1337;File=inline=1;size=%zu;width=%dpx;height=%dpx;preserveAspectRatio=1:", len, tw, th);
        bput(o, b, bl);
        bstr(o, "\a");
        free(b); free(d);
    } else if (proto == P_SIXEL) {
        uint8_t *rgb = load_scaled(path, tw, th);
        if (!rgb) return 0;
        sixel_encode(o, rgb, tw, th);
        free(rgb);
    } else return 0;
    return rows;
}

static char asc_buf[16384];
static char *asc_line[64];
static int asc_n, asc_w;

static int width_of(const char *s) {
    int w = 0;
    for (; *s; s++) {
        if (*s == '\033' && s[1] == '[') {
            s += 2;
            while (*s && !(*s >= '@' && *s <= '~')) s++;
            if (!*s) break;
            continue;
        }
        if (((unsigned char)*s & 0xC0) != 0x80) w++;
    }
    return w;
}

static int blank_line(const char *s) {
    while (*s) {
        if (*s == ' ') s++;
        else if ((unsigned char)s[0] == 0xE2 && (unsigned char)s[1] == 0xA0 && (unsigned char)s[2] == 0x80) s += 3;
        else return 0;
    }
    return 1;
}

static void split_ascii(void) {
    asc_n = 0; asc_w = 0;
    char *p = asc_buf;
    while (*p && asc_n < 64) {
        char *e = strchr(p, '\n');
        if (e) *e = 0;
        for (char *c = p; *c; c++) { if (*c == '\r') *c = 0; else if (*c == '\t') *c = ' '; }
        asc_line[asc_n++] = p;
        if (!e) break;
        p = e + 1;
    }
    while (asc_n && blank_line(asc_line[asc_n - 1])) asc_n--;
    for (int i = 0; i < asc_n; i++) { int w = width_of(asc_line[i]); if (w > asc_w) asc_w = w; }
}

static void load_ascii(void) {
    char p[600];
    snprintf(p, sizeof p, "%s/art.txt", cfgdir);
    ssize_t n = slurp(p, asc_buf, sizeof asc_buf);
    if (n < 0) {
        mkdir_p(cfgdir);
        install_default("art.txt", DEFAULT_ASCII);
        n = slurp(p, asc_buf, sizeof asc_buf);
    }
    if (n > 0) split_ascii();
    if (n <= 0 || asc_n == 0) {
        snprintf(asc_buf, sizeof asc_buf, "%s", DEFAULT_ASCII);
        split_ascii();
    }
}

static void write_all(const char *p, size_t n) {
    while (n) {
        ssize_t w = write(1, p, n);
        if (w <= 0) return;
        p += w; n -= (size_t)w;
    }
}

int main(void) {
    init_paths();

    char cp[600], cb[2048];
    snprintf(cp, sizeof cp, "%s/config.txt", cfgdir);
    ssize_t cn = slurp(cp, cb, sizeof cb);
    if (cn < 0) {
        first_run();
        snprintf(cb, sizeof cb, "%s", DEFAULT_CFG);
    }
    parse_cfg(cb);
    if (n_order == 0) {
        char dflt[] = DEFAULT_CFG;
        int am = want_art;
        parse_cfg(dflt);
        if (am) want_art = am;
    }

    struct utsname u;
    uname(&u);

    int need_sep = 0;
    for (int i = 0; i < n_order; i++) {
        int it = order[i], before = nl;
        switch (it) {
        case I_USERHOST: it_userhost(); break;
        case I_UPTIME:   it_uptime();   break;
        case I_OS:       it_os(&u);     break;
        case I_KERNEL:   it_kernel(&u); break;
        case I_DEWMDS:   it_dewmds();   break;
        case I_SHELL:    it_shell();    break;
        case I_TERMINAL: it_terminal(); break;
        case I_CPU:      it_cpu();      break;
        case I_GPU:      it_gpu();      break;
        case I_MEMORY:   it_memory();   break;
        case I_PACKAGES: it_packages(); break;
        case I_DISK:     it_disk();     break;
        case I_RESOLUTION: it_resolution(); break;
        case I_SWAP:     it_swap();     break;
        case I_BATTERY:  it_battery();  break;
        case I_LOCALIP:  it_localip();  break;
        }
        if (nl == before) continue;
        int hdr = (it == I_USERHOST);
        if (need_sep && !hdr && nl < MAXL) {
            memmove(lines[before + 1], lines[before], (size_t)(nl - before) * sizeof lines[0]);
            int w = width_of(lines[before - 1]);
            if (w < 1) w = 10;
            if (w > 100) w = 100;
            memset(lines[before], '-', (size_t)w);
            lines[before][w] = 0;
            nl++;
        }
        need_sep = hdr;
    }

    buf_t o = { 0 };

    if (want_art) {
        int proto = want_art == 3 ? P_NONE : detect_proto(), rows = 0;
        char art[900];
        if (proto != P_NONE && pick_art(art, sizeof art)) {
            buf_t img = { 0 };
            rows = render_image(&img, proto, art);
            if (rows > 0) {
                int total = rows > nl ? rows : nl;
                for (int i = 0; i < total; i++) bput(&o, "\n", 1);
                bfmt(&o, "\033[%dA\0337", total);
                bput(&o, img.p, img.n);
                bstr(&o, "\0338");
                for (int i = 0; i < nl; i++) bfmt(&o, "\r\033[%dC" WHITE "%s" END "\n", BOX_W + 2, lines[i]);
                if (total > nl) bfmt(&o, "\033[%dB", total - nl);
                write_all(o.p, o.n);
                return 0;
            }
            free(img.p);
        }
        if (want_art == 2) {
            for (int i = 0; i < nl; i++) { bstr(&o, WHITE); bstr(&o, lines[i]); bstr(&o, END "\n"); }
            write_all(o.p, o.n);
            return 0;
        }

        load_ascii();
        int total = asc_n > nl ? asc_n : nl;
        for (int i = 0; i < total; i++) {
            if (i < asc_n) {
                bstr(&o, WHITE); bstr(&o, asc_line[i]);
                bfmt(&o, "%*s", asc_w - width_of(asc_line[i]), "");
                bstr(&o, END);
            } else bfmt(&o, "%*s", asc_w, "");
            bstr(&o, "  ");
            if (i < nl) { bstr(&o, WHITE); bstr(&o, lines[i]); bstr(&o, END); }
            bput(&o, "\n", 1);
        }
    } else {
        for (int i = 0; i < nl; i++) { bstr(&o, WHITE); bstr(&o, lines[i]); bstr(&o, END "\n"); }
    }
    write_all(o.p, o.n);
    return 0;
}
