/*
 * Second wake test: does resetting the display chip (FPGA) while the video
 * link already runs make it pick up the picture? One black block per attempt;
 * a missed attempt leaves a gap. Needs the kernel of c69-live3.img.
 *
 * The FPGA's reset pins are switched through the pin registers, only while the
 * link is on and the high voltage is off.
 */
#define SCREENTEST_MAIN screentest_main
#include "screentest.c"

#define WAYS 6
#define ROWS 10
#define PIN_FPGA_RESET 39
#define PIN_LINK_RESET 82

enum { FPGA = 1, LINKPIN = 2, V3P3 = 4, RESYNC = 8, STAY_ON = 16 };

static const struct { int flags; const char *what; } ways[WAYS] = {
    { 0, "as draw does" },
    { FPGA, "chip reset after the link runs" },
    { FPGA | V3P3, "panel logic supply on, then chip reset" },
    { LINKPIN, "link pin reset after the link runs" },
    { STAY_ON | RESYNC, "display kept on, link reset before each block" },
    { STAY_ON | FPGA | V3P3, "display kept on, supply and chip reset before each block" },
};

static volatile uint32_t *g_pins;

static int pulse(int pin) {
    volatile uint32_t *r = &g_pins[(pin * 0x1000 + 4) / 4];
    if (!link_on(NULL) || (*r & 3) != 3) { printf("pin %d is not high, left alone\n", pin); return -1; }
    *r &= ~2u; __sync_synchronize();
    usleep(20000);
    int low = !(*r & 1);
    *r |= 2u; __sync_synchronize();
    usleep(100000);
    if (!low || (*r & 3) != 3) { printf("pin %d did not switch\n", pin); return -1; }
    return 0;
}

static int display(int on) {
    struct drm_mode_crtc c = { .crtc_id = g_crtc };
    if (on) { if (set_mode() < 0) return -1; usleep(500000); return 0; }
    if (ioctl(g_drm, DRM_IOCTL_MODE_SETCRTC, &c) < 0) return -1;
    usleep(400000);
    return 0;
}

static int prepare(int flags) {
    if (g_stop_sig) return -1;
    if (!(flags & STAY_ON) && (display(0) < 0 || display(1) < 0)) return -1;
    if ((flags & V3P3) && write(g_tps_fd, "p", 1) != 1) return -1;
    if (flags & V3P3) usleep(20000);
    if ((flags & RESYNC) && resync() < 0) return -1;
    if ((flags & FPGA) && pulse(PIN_FPGA_RESET) < 0) return -1;
    if ((flags & LINKPIN) && pulse(PIN_LINK_RESET) < 0) return -1;
    return 0;
}

static int flash(struct dumb_buf *b) {
    if (tps_set(1) < 0) return -1;
    int rc = 0;
    for (int i = 0; i < FRAMES && !rc; i++) rc = flip_and_wait(g_drm, g_crtc, b->fb_id);
    if (!rc) { flip_and_wait(g_drm, g_crtc, g_idle.fb_id); flip_and_wait(g_drm, g_crtc, g_idle.fb_id); }
    tps_set(0);
    return rc;
}

static uint8_t none[W * H], px[W * H];

static int block(int col, int row) {
    memset(px, 0, sizeof(px));
    fill_rect(px, 30 + col * 120, 104 + row * 90, 100, 70, 1);
    encode_diff(&g_page, none, px, 0);
    if (prepare(ways[col].flags) == 0 && flash(&g_page) == 0) return 0;
    printf("column %d row %d: error %s\n", col + 1, row + 1, strerror(errno));
    tps_set(0);
    return 1;
}

int main(void) {
    int errors = 0;
    atexit(done);
    setvbuf(stdout, NULL, _IOLBF, 0);
    struct sigaction sa = { .sa_handler = on_sig };
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    glob_t g;
    if (glob("/sys/bus/mipi-dsi/devices/*/resync", 0, NULL, &g)) { puts("This needs c69-live3.img."); return 1; }
    snprintf(g_resync_path, sizeof(g_resync_path), "%s", g.gl_pathv[0]);
    int mem = open("/dev/mem", O_RDWR | O_SYNC);
    void *m = mmap(NULL, 0x80000, PROT_READ | PROT_WRITE, MAP_SHARED, mem, TLMM_BASE);
    if (mem < 0 || m == MAP_FAILED) { puts("cannot reach the pin registers"); return 1; }
    g_pins = m;
    g_tps_fd = open("/dev/tps6518x", O_RDWR | O_CLOEXEC);
    g_drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (g_tps_fd < 0 || g_drm < 0 || find_drm(g_drm, &g_conn, &g_crtc, &g_mode) < 0) { puts("The display is in use."); return 1; }
    struct dumb_buf *all[] = { &g_idle, &g_black, &g_white, &g_page, &g_black_old };
    for (int i = 0; i < 5; i++)
        if (create_dumb(g_drm, 301, 769, all[i]) < 0) { puts("no display memory"); return 1; }
    memset(g_idle.map, 0, g_idle.size);
    encode_diff(&g_black, none, px, 1);
    encode_diff(&g_white, none, px, 2);
    for (int c = 0; c < WAYS; c++) {
        char s[2] = { (char)('1' + c), 0 };
        draw_text(px, 60 + c * 120, 20, s, 8, 1);
    }
    encode_diff(&g_black_old, none, px, 0); /* the column numbers */

    puts("Clearing the screen, about 30 seconds...");
    for (int i = 0; i < 12 && !g_stop_sig; i++)
        if (prepare(i & 1 ? FPGA | V3P3 : 0) < 0 || flash(&g_black) < 0 || flash(&g_white) < 0 || flash(&g_black_old) < 0) errors++;

    puts("Drawing 60 blocks, about 90 seconds...");
    for (int r = 0; r < ROWS && !g_stop_sig; r++) {
        for (int c = 0; c < 4 && !g_stop_sig; c++) errors += block(c, r);
        printf("row %d of %d\n", r + 1, ROWS);
    }
    for (int c = 4; c < WAYS && !g_stop_sig; c++) {
        if (display(0) < 0 || display(1) < 0) errors++;
        for (int r = 0; r < ROWS && !g_stop_sig; r++) errors += block(c, r);
        printf("column %d done\n", c + 1);
    }
    printf("Done, %d errors.\n", errors);
    for (int c = 0; c < WAYS; c++) printf("  column %d: %s\n", c + 1, ways[c].what);
    return 0;
}
