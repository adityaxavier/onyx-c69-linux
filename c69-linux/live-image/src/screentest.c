/*
 * One-go e-ink test for the C69HD: records the state of the display chain and
 * tries several start-up orders, asking after each one whether the screen
 * changed.
 *
 * High voltage only goes through /dev/tps6518x (kernel driver with a 5 s
 * limit). VCOM is never written. Each try is 15 black and 15 white frames.
 */
#define main dashboard_main
#include "eink_dashboard.c"
#undef main

#include <glob.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdarg.h>

#define FRAMES 15
#define DSI_BASE 0x5e94000
#define INTF1_PAGE 0x5e6b000
#define INTF1_FRAMES 0x8ac
#define TLMM_BASE 0x500000

static FILE *g_log;
static int g_drm = -1;
static uint32_t g_conn, g_crtc;
static struct drm_mode_modeinfo g_mode;
static struct dumb_buf g_idle, g_black, g_white, g_page, g_black_old, g_white_old;
static volatile uint32_t *g_dsi, *g_intf, *g_tlmm;
static char g_resync_path[256];

static void out(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt); vprintf(fmt, a); va_end(a);
    fflush(stdout);
    if (g_log) { va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a); fflush(g_log); }
}

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* The display registers may only be read while the link is on; reading them
 * with their clocks off can hang the chip. */
static int link_on(int *resyncs) {
    int on = 0, n = 0;
    FILE *f = fopen(g_resync_path, "r");
    if (!f) return 0;
    if (fscanf(f, "%d %d", &on, &n) != 2) on = 0;
    fclose(f);
    if (resyncs) *resyncs = n;
    return on;
}

static int resync(void) {
    int fd = open(g_resync_path, O_WRONLY), ok = 0;
    if (fd >= 0) { ok = write(fd, "1", 1) == 1; close(fd); }
    if (!ok) out("  extra resync refused\n");
    return ok ? 0 : -1;
}

static volatile uint32_t *map_page(int fd, off_t base, size_t len) {
    void *p = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, base);
    return p == MAP_FAILED ? NULL : p;
}

static void fpga_read(const char *name, uint8_t op) {
    uint8_t cmd[4] = { op, 0, 0, 0 }, v[4] = { 0 };
    struct i2c_msg m[2] = { { 0x40, 0, 4, cmd }, { 0x40, I2C_M_RD, 4, v } };
    struct i2c_rdwr_ioctl_data d = { m, 2 };
    int fd = open("/dev/i2c-0", O_RDWR);
    if (fd >= 0 && ioctl(fd, I2C_RDWR, &d) >= 0)
        out(" %s=%02x%02x%02x%02x", name, v[0], v[1], v[2], v[3]);
    else
        out(" %s=error(%s)", name, strerror(errno));
    if (fd >= 0) close(fd);
}

static void readings(void) {
    static const int pins[] = { 28, 37, 39, 46, 47, 48, 81, 82, 98, 99 };
    int n = 0;
    if (!link_on(&n)) { out("  link off\n"); return; }
    out("  link on, resyncs=%d\n  fpga", n);
    fpga_read("id", 0xE0); fpga_read("usercode", 0xC0); fpga_read("status", 0x3C);
    out("\n  pins");
    if (g_tlmm)
        for (unsigned i = 0; i < sizeof(pins) / sizeof(*pins); i++) {
            uint32_t v = g_tlmm[(pins[i] * 0x1000 + 4) / 4];
            out(" %d=%u%u", pins[i], v & 1, (v >> 1) & 1);
        }
    if (!g_dsi || !g_intf) { out("\n  registers not readable\n"); return; }
    out("\n  dsi ctrl=%08x fifo=%08x cfg=%08x/%08x err=%08x tmo=%08x clkout=%08x hs=%08x\n",
        g_dsi[0x004 / 4], g_dsi[0x00c / 4], g_dsi[0x010 / 4], g_dsi[0x020 / 4],
        g_dsi[0x0b4 / 4], g_dsi[0x0c0 / 4], g_dsi[0x0c4 / 4], g_dsi[0x0bc / 4]);
    unsigned hs = 0, polls = 100000;
    for (unsigned i = 0; i < polls; i++) hs += !(g_dsi[0x0a8 / 4] & 1);
    uint32_t f0 = g_intf[INTF1_FRAMES / 4];
    double t0 = now();
    usleep(500000);
    uint32_t f1 = g_intf[INTF1_FRAMES / 4];
    out("  lane0 sending %.1f%%, %.1f frames/s, misr=%08x\n",
        100.0 * hs / polls, (f1 - f0) / (now() - t0), g_dsi[0x140 / 4]);
}

static int show(const char *name, struct dumb_buf *b) {
    if (g_stop_sig) return -1;
    if (tps_set(1) < 0) { out("  %s: high voltage refused (%s)\n", name, strerror(errno)); return -1; }
    char st[128] = "";
    ssize_t r = pread(g_tps_fd, st, sizeof(st) - 1, 0);
    st[r > 0 ? r - 1 : 0] = 0;
    double t = now();
    int rc = 0;
    uint32_t misr = 0;
    for (int i = 0; i < FRAMES && !rc; i++) {
        rc = flip_and_wait(g_drm, g_crtc, b->fb_id);
        if (i == FRAMES - 2 && g_dsi && link_on(NULL)) misr = g_dsi[0x140 / 4];
    }
    t = now() - t;
    if (!rc) { flip_and_wait(g_drm, g_crtc, g_idle.fb_id); flip_and_wait(g_drm, g_crtc, g_idle.fb_id); }
    tps_set(0);
    out("  %s: %s %.0f ms misr=%08x %s\n", name, rc ? "FAILED" : "ok", t * 1000, misr, st);
    return rc;
}

static int set_mode(void) {
    struct drm_mode_crtc c = {
        .crtc_id = g_crtc, .fb_id = g_idle.fb_id, .mode = g_mode,
        .mode_valid = 1, .set_connectors_ptr = (uint64_t)&g_conn, .count_connectors = 1,
    };
    int rc = ioctl(g_drm, DRM_IOCTL_MODE_SETCRTC, &c);
    if (rc < 0) out("  SETCRTC failed: %s\n", strerror(errno));
    return rc;
}

static void display_off(void) {
    struct drm_mode_crtc c = { .crtc_id = g_crtc };
    if (ioctl(g_drm, DRM_IOCTL_MODE_SETCRTC, &c) < 0) out("  display off failed: %s\n", strerror(errno));
    usleep(1000000);
    if (link_on(NULL)) out("  link did not switch off\n");
}

enum { COLD = 1, EXTRA = 2, LOGIC_FIRST = 4, OLD_ORDER = 8 };

static const struct { char id; int flags; const char *what; } tries[] = {
    { 'A', 0, "display left on since boot" },
    { 'B', COLD, "fresh display start" },
    { 'C', COLD | EXTRA, "fresh start, second link reset" },
    { 'D', COLD | LOGIC_FIRST, "panel logic supply before the display chip" },
    { 'E', COLD | LOGIC_FIRST | EXTRA, "panel logic supply first, second link reset" },
    { 'F', COLD | OLD_ORDER, "older colour byte order" },
};

static int start(int flags) {
    if (flags & COLD) {
        display_off();
        if ((flags & LOGIC_FIRST) && write(g_tps_fd, "p", 1) != 1) {
            out("  panel logic supply refused: %s\n", strerror(errno));
            return -1;
        }
    }
    if (set_mode() < 0) return -1;
    if (flags & COLD) usleep(1200000);
    if (flags & EXTRA) { if (resync() < 0) return -1; usleep(300000); }
    return 0;
}

static int run(int flags, int page) {
    struct dumb_buf *b = flags & OLD_ORDER ? &g_black_old : &g_black;
    struct dumb_buf *w = flags & OLD_ORDER ? &g_white_old : &g_white;
    if (start(flags) < 0 || show("black", b) < 0) return -1;
    usleep(1500000);
    /* The logic supply goes off with the high voltage, so start over for it. */
    if ((flags & LOGIC_FIRST) && start(flags) < 0) return -1;
    if (show("white", w) < 0) return -1;
    if (page) {
        if ((flags & LOGIC_FIRST) && start(flags) < 0) return -1;
        return show("page", &g_page);
    }
    return 0;
}

static int ask(const char *q) {
    char line[64];
    for (;;) {
        out("%s [y/n] ", q);
        if (!fgets(line, sizeof(line), stdin)) return -1;
        if (g_log) fputs(line, g_log);
        if (line[0] == 'y' || line[0] == 'Y') return 1;
        if (line[0] == 'n' || line[0] == 'N') return 0;
    }
}

static void done(void) {
    if (g_tps_fd >= 0) { (void)!write(g_tps_fd, "0", 1); close(g_tps_fd); g_tps_fd = -1; }
}

static void old_order(struct dumb_buf *dst, const struct dumb_buf *src) {
    for (uint32_t i = 0; i < src->size / 4; i++) {
        uint32_t v = src->map[i];
        dst->map[i] = 0xff000000U | (v & 0xff0000) | ((v & 0xff) << 8) | ((v >> 8) & 0xff);
    }
}

#ifndef SCREENTEST_MAIN
#define SCREENTEST_MAIN main
#endif
int SCREENTEST_MAIN(int argc, char **argv) {
    const char *name = strrchr(argv[0], '/');
    if (!strcmp(name ? name + 1 : argv[0], "eink_dashboard")) return dashboard_main(argc, argv);

    g_log = fopen("/run/screentest.log", "w");
    atexit(done);
    struct sigaction sa = { .sa_handler = on_sig };
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    glob_t g;
    if (glob("/sys/bus/mipi-dsi/devices/*/resync", 0, NULL, &g) == 0)
        snprintf(g_resync_path, sizeof(g_resync_path), "%s", g.gl_pathv[0]);
    int mem = open("/dev/mem", O_RDONLY | O_SYNC);
    if (mem >= 0 && g_resync_path[0]) {
        g_dsi = map_page(mem, DSI_BASE, 0x1000);
        g_intf = map_page(mem, INTF1_PAGE, 0x1000);
        g_tlmm = map_page(mem, TLMM_BASE, 0x80000);
    }
    g_tps_fd = open("/dev/tps6518x", O_RDWR | O_CLOEXEC);
    if (g_tps_fd < 0) { out("/dev/tps6518x: %s\n", strerror(errno)); return 1; }
    g_drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (g_drm < 0 || find_drm(g_drm, &g_conn, &g_crtc, &g_mode) < 0) { out("no display found\n"); return 1; }
    struct dumb_buf *all[] = { &g_idle, &g_black, &g_white, &g_page, &g_black_old, &g_white_old };
    for (int i = 0; i < 6; i++)
        if (create_dumb(g_drm, 301, 769, all[i]) < 0) { out("no display memory\n"); return 1; }
    uint8_t *white = calloc(W * H, 1), *page = calloc(W * H, 1);
    if (!white || !page) return 1;
    memset(g_idle.map, 0, g_idle.size);
    encode_diff(&g_black, white, page, 1);
    encode_diff(&g_white, white, page, 2);
    render_dashboard(page);
    encode_diff(&g_page, white, page, 0);
    old_order(&g_black_old, &g_black);
    old_order(&g_white_old, &g_white);

    int n = sizeof(tries) / sizeof(*tries), hit = -1;
    out("C69HD screen test 1. Watch the screen: each try should turn it black, then white.\n");
    out("at start:\n"); readings();
    for (int i = 0; i < n && hit < 0 && !g_stop_sig; i++) {
        out("\nTry %c of A-F: %s\n", tries[i].id, tries[i].what);
        int rc = run(tries[i].flags, 0);
        readings();
        if (g_stop_sig) break;
        int a = ask(rc < 0 ? "This try had an error. Did the screen change at all?" : "Did the screen change at all?");
        if (a < 0) break;
        if (a) hit = i;
    }
    if (hit >= 0 && !g_stop_sig) {
        out("\nTry %c changed the screen. Drawing a page the same way.\n", tries[hit].id);
        run(tries[hit].flags, 1);
        ask("Is there a readable page on the screen?");
    }
    out("\nresult: %c\n", hit >= 0 ? tries[hit].id : '-');
    return 0;
}
