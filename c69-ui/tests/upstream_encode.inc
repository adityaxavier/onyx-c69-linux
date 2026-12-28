/* Copied from scripts/eink_dashboard.c, AkzXrated/onyx-c69-linux 0834f1f, GPL-2.0 */
#define W 758
#define H 1024
#define LINE_TIME     301
#define FRAME_LINES   769
#define GDCLK_LOW     37
#define H_ACTIVE_PIX  256
#define V_SYNC        2
#define V_UP          5
#define V_ACTIVE      758

#define BIT_DATA_MASK 0x0000FFFFU
#define BIT_GDCLK     0x00020000U
#define BIT_GDSP      0x00040000U
#define BIT_SDSP      0x00080000U
#define BIT_SDOE      0x00100000U
#define BIT_GDOE      0x00200000U
#define BIT_SDLE      0x00400000U
#define CTL_ALL       0x007E0000U
struct dumb_buf {
    uint32_t handle, fb_id, pitch, size;
    uint32_t *map;
};
static inline uint32_t abgr_word(uint32_t v) { return (v & 0x00FFFFFFU) | 0xFF000000U; }
static void encode_diff(struct dumb_buf *b, const uint8_t *old_px, const uint8_t *new_px, uint32_t force_code) {
    uint32_t st = b->pitch / 4;
    const uint32_t sdle_s = 9, sdle_e = 20, d_s = 37, d_e = 293;
    const uint32_t g_s = 169 + V_SYNC * LINE_TIME, g_e = g_s + V_SYNC * LINE_TIME;

    for (uint32_t y = 0; y < FRAME_LINES; y++) {
        uint32_t *row = b->map + y * st;
        int in_oe = (y >= V_SYNC && y < V_SYNC + V_UP + V_ACTIVE);
        int in_va = (y >= V_SYNC + V_UP && y < V_SYNC + V_UP + V_ACTIVE);
        uint8_t bytes[H_ACTIVE_PIX] = { 0 };

        if (in_va) {
            if (force_code) {
                uint8_t pat = (uint8_t)((force_code << 6) | (force_code << 4) | (force_code << 2) | force_code);
                memset(bytes, pat, sizeof(bytes));
            } else {
                int sx = (W - 1) - (int)(y - (V_SYNC + V_UP));
                for (int sy = 0; sy < H; sy++) {
                    uint8_t o = old_px[sy * W + sx];
                    uint8_t n = new_px[sy * W + sx];
                    if (o != n) {
                        uint32_t code = n ? 1U : 2U;
                        bytes[sy / 4] |= (uint8_t)(code << (6 - 2 * (sy % 4)));
                    }
                }
            }
        }
        for (uint32_t x = 0; x < LINE_TIME; x++) {
            uint32_t v = 0, lin = y * LINE_TIME + x;
            if (y < V_SYNC + V_UP + V_ACTIVE && x >= GDCLK_LOW) v |= BIT_GDCLK;
            if (!(lin >= g_s && lin < g_e)) v |= BIT_GDSP;
            if (in_oe) v |= BIT_GDOE | BIT_SDOE;
            if (in_va && x >= sdle_s && x < sdle_e) v |= BIT_SDLE;
            if (in_va && x >= d_s && x < d_e) v |= (uint32_t)bytes[x - d_s];
            else v |= BIT_SDSP;
            row[x] = abgr_word(v & (BIT_DATA_MASK | CTL_ALL));
        }
    }
}
