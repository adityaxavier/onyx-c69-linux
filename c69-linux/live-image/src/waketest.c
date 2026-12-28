/*
 * Wakes the e-ink display 50 times, 10 times in each of 5 ways, and draws one
 * black block per wake. A wake that the display chip missed leaves a gap, so
 * the finished page shows how reliable each way is. Needs the kernel of
 * c69-live3.img. High voltage only goes through /dev/tps6518x.
 */
#define SCREENTEST_MAIN screentest_main
#include "screentest.c"

#define WAYS 5
#define ROWS 10

static const struct { int flags, wait_ms; const char *what; } ways[WAYS] = {
    { 0, 350, "as draw does" },
    { 0, 1200, "longer wait" },
    { EXTRA, 600, "second link reset" },
    { LOGIC_FIRST, 1200, "panel logic supply first" },
    { LOGIC_FIRST | EXTRA, 600, "logic supply first, second link reset" },
};

static int wake(int flags, int wait_ms) {
    struct drm_mode_crtc c = { .crtc_id = g_crtc };
    if (g_stop_sig || ioctl(g_drm, DRM_IOCTL_MODE_SETCRTC, &c) < 0) return -1;
    usleep(400000);
    if ((flags & LOGIC_FIRST) && write(g_tps_fd, "p", 1) != 1) return -1;
    if (set_mode() < 0) return -1;
    usleep(wait_ms * 1000);
    if (flags & EXTRA) { if (resync() < 0) return -1; usleep(200000); }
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

int main(void) {
    static uint8_t none[W * H], px[W * H];
    int errors = 0;
    atexit(done);
    struct sigaction sa = { .sa_handler = on_sig };
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGHUP, &sa, NULL);
    glob_t g;
    if (glob("/sys/bus/mipi-dsi/devices/*/resync", 0, NULL, &g)) { puts("This needs c69-live3.img."); return 1; }
    snprintf(g_resync_path, sizeof(g_resync_path), "%s", g.gl_pathv[0]);
    g_tps_fd = open("/dev/tps6518x", O_RDWR | O_CLOEXEC);
    g_drm = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
    if (g_tps_fd < 0 || g_drm < 0 || find_drm(g_drm, &g_conn, &g_crtc, &g_mode) < 0) { puts("The display is in use."); return 1; }
    struct dumb_buf *all[] = { &g_idle, &g_black, &g_white, &g_page };
    for (int i = 0; i < 4; i++)
        if (create_dumb(g_drm, 301, 769, all[i]) < 0) { puts("no display memory"); return 1; }
    memset(g_idle.map, 0, g_idle.size);
    encode_diff(&g_black, none, px, 1);
    encode_diff(&g_white, none, px, 2);

    puts("Clearing the screen a few times...");
    for (int i = 0; i < 3; i++)
        if (wake(EXTRA, 600) < 0 || flash(&g_black) < 0 || flash(&g_white) < 0) errors++;
    for (int c = 0; c < WAYS; c++) {
        char s[2] = { (char)('1' + c), 0 };
        draw_text(px, 80 + c * 140, 20, s, 8, 1);
    }
    encode_diff(&g_page, none, px, 0);
    for (int i = 0; i < 3; i++)
        if (wake(EXTRA, 600) < 0 || flash(&g_page) < 0) errors++;

    puts("Drawing 50 blocks, about 90 seconds...");
    for (int r = 0; r < ROWS && !g_stop_sig; r++) {
        for (int c = 0; c < WAYS && !g_stop_sig; c++) {
            memset(px, 0, sizeof(px));
            fill_rect(px, 40 + c * 140, 104 + r * 90, 116, 70, 1);
            encode_diff(&g_page, none, px, 0);
            if (wake(ways[c].flags, ways[c].wait_ms) < 0 || flash(&g_page) < 0) {
                printf("row %d column %d: error %s\n", r + 1, c + 1, strerror(errno));
                errors++;
            }
        }
        printf("row %d of %d\n", r + 1, ROWS);
        fflush(stdout);
    }
    printf("Done, %d errors. Each column should have %d blocks. Count the gaps in each:\n", errors, ROWS);
    for (int c = 0; c < WAYS; c++) printf("  column %d: %s\n", c + 1, ways[c].what);
    return 0;
}
