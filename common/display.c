#include "display.h"
#include "font8x16.h"
#include "string.h"
#include <stdarg.h>

#define MAX_GRID_COLS 160
#define MAX_GRID_ROWS 64

typedef struct {
    char    ch;
    uint8_t fg;
    uint8_t bg;
} disp_cell_t;

static mb_fb_info_t g_fb;
static bool         g_use_lfb = false;
static int          g_cols = 80;
static int          g_rows = 25;
static uint32_t     g_palette[16];
static disp_cell_t  g_shadow[MAX_GRID_ROWS][MAX_GRID_COLS];

static const uint8_t vga_rgb[16][3] = {
    { 12,  14,  20}, /* 0  BLACK (deep slate) */
    { 20,  55, 135}, /* 1  BLUE */
    { 22, 130,  70}, /* 2  GREEN */
    { 20, 135, 155}, /* 3  CYAN */
    {175,  28,  28}, /* 4  RED */
    {140,  40, 140}, /* 5  MAGENTA */
    {160, 100,  20}, /* 6  BROWN */
    {185, 192, 204}, /* 7  LIGHT_GRAY */
    { 64,  72,  88}, /* 8  DARK_GRAY */
    { 75, 150, 245}, /* 9  LIGHT_BLUE */
    { 60, 220, 120}, /* 10 LIGHT_GREEN */
    { 75, 225, 240}, /* 11 LIGHT_CYAN */
    {245,  75,  75}, /* 12 LIGHT_RED */
    {240, 100, 240}, /* 13 LIGHT_MAGENTA */
    {250, 210,  55}, /* 14 YELLOW */
    {245, 248, 255}  /* 15 WHITE */
};

static uint32_t pack_color(uint8_t r, uint8_t g, uint8_t b) {
    uint32_t rv = (g_fb.red_size < 8)   ? (r >> (8 - g_fb.red_size))   : r;
    uint32_t gv = (g_fb.green_size < 8) ? (g >> (8 - g_fb.green_size)) : g;
    uint32_t bv = (g_fb.blue_size < 8)  ? (b >> (8 - g_fb.blue_size))  : b;
    return (rv << g_fb.red_pos) | (gv << g_fb.green_pos) | (bv << g_fb.blue_pos);
}

static void render_cell_lfb(int col, int row, char ch, uint8_t fg, uint8_t bg) {
    if (ch < 0x20 || ch > 0x7E) {
        ch = ' ';
    }
    const uint8_t *glyph = font8x16[(uint8_t)(ch - 0x20)];
    uint32_t fg_px = g_palette[fg & 0x0F];
    uint32_t bg_px = g_palette[bg & 0x0F];
    uint32_t bytes_pp = (uint32_t)g_fb.bpp / 8U;
    uint32_t base_x = (uint32_t)col * 8U;
    uint32_t base_y = (uint32_t)row * 16U;

    for (uint32_t gy = 0; gy < 16U; gy++) {
        uint8_t bits = glyph[gy];
        uint8_t *row_ptr = (uint8_t *)(uintptr_t)(g_fb.phys_addr +
                           (base_y + gy) * g_fb.pitch + base_x * bytes_pp);
        if (bytes_pp == 4U) {
            volatile uint32_t *p32 = (volatile uint32_t *)row_ptr;
            for (uint32_t gx = 0; gx < 8U; gx++) {
                p32[gx] = (bits & (0x80U >> gx)) ? fg_px : bg_px;
            }
        } else if (bytes_pp == 3U) {
            volatile uint8_t *p8 = (volatile uint8_t *)row_ptr;
            for (uint32_t gx = 0; gx < 8U; gx++) {
                uint32_t c = (bits & (0x80U >> gx)) ? fg_px : bg_px;
                p8[gx * 3U + 0U] = (uint8_t)(c & 0xFFU);
                p8[gx * 3U + 1U] = (uint8_t)((c >> 8) & 0xFFU);
                p8[gx * 3U + 2U] = (uint8_t)((c >> 16) & 0xFFU);
            }
        } else if (bytes_pp == 2U) {
            volatile uint16_t *p16 = (volatile uint16_t *)row_ptr;
            for (uint32_t gx = 0; gx < 8U; gx++) {
                p16[gx] = (uint16_t)((bits & (0x80U >> gx)) ? fg_px : bg_px);
            }
        }
    }
}

static void render_cell_vga(int col, int row, char ch, uint8_t fg, uint8_t bg) {
    volatile uint16_t *vga = (volatile uint16_t *)(uintptr_t)0x000B8000U;
    uint16_t attr = (uint16_t)(((bg & 0x0FU) << 4) | (fg & 0x0FU));
    vga[row * 80 + col] = (attr << 8) | (uint8_t)ch;
}

static void put_cell(int col, int row, char ch, uint8_t fg, uint8_t bg) {
    if (col < 0 || col >= g_cols || row < 0 || row >= g_rows) {
        return;
    }
    disp_cell_t *cell = &g_shadow[row][col];
    if (cell->ch == ch && cell->fg == fg && cell->bg == bg) {
        return;
    }
    cell->ch = ch;
    cell->fg = fg;
    cell->bg = bg;
    if (g_use_lfb) {
        render_cell_lfb(col, row, ch, fg, bg);
    } else {
        render_cell_vga(col, row, ch, fg, bg);
    }
}

void display_init(const mb_fb_info_t *fb) {
    memset(g_shadow, 0, sizeof(g_shadow));
    if (fb && fb->present && fb->fb_type == MULTIBOOT_FRAMEBUFFER_TYPE_RGB &&
        (fb->bpp == 32 || fb->bpp == 24 || fb->bpp == 16)) {
        g_fb = *fb;
        if (g_fb.red_size == 0 || g_fb.green_size == 0 || g_fb.blue_size == 0) {
            g_fb.red_pos    = 16;
            g_fb.red_size   = 8;
            g_fb.green_pos  = 8;
            g_fb.green_size = 8;
            g_fb.blue_pos   = 0;
            g_fb.blue_size  = 8;
        }
        g_use_lfb = true;
        g_cols = (int)(fb->width / 8U);
        g_rows = (int)(fb->height / 16U);
        if (g_cols > MAX_GRID_COLS) g_cols = MAX_GRID_COLS;
        if (g_rows > MAX_GRID_ROWS) g_rows = MAX_GRID_ROWS;
        for (int i = 0; i < 16; i++) {
            g_palette[i] = pack_color(vga_rgb[i][0], vga_rgb[i][1], vga_rgb[i][2]);
        }
    } else {
        g_use_lfb = false;
        g_cols = 80;
        g_rows = 25;
    }
    display_clear(DISP_BLACK);
}

int display_cols(void) {
    return g_cols;
}

int display_rows(void) {
    return g_rows;
}

void display_clear(uint8_t bg) {
    if (g_use_lfb) {
        uint32_t bg_px = g_palette[bg & 0x0F];
        uint32_t bytes_pp = (uint32_t)g_fb.bpp / 8U;
        for (uint32_t y = 0; y < g_fb.height; y++) {
            uint8_t *row_ptr = (uint8_t *)(uintptr_t)(g_fb.phys_addr + y * g_fb.pitch);
            if (bytes_pp == 4U) {
                volatile uint32_t *p32 = (volatile uint32_t *)row_ptr;
                for (uint32_t x = 0; x < g_fb.width; x++) p32[x] = bg_px;
            } else if (bytes_pp == 3U) {
                volatile uint8_t *p8 = (volatile uint8_t *)row_ptr;
                for (uint32_t x = 0; x < g_fb.width; x++) {
                    p8[x * 3U + 0U] = (uint8_t)(bg_px & 0xFFU);
                    p8[x * 3U + 1U] = (uint8_t)((bg_px >> 8) & 0xFFU);
                    p8[x * 3U + 2U] = (uint8_t)((bg_px >> 16) & 0xFFU);
                }
            } else if (bytes_pp == 2U) {
                volatile uint16_t *p16 = (volatile uint16_t *)row_ptr;
                for (uint32_t x = 0; x < g_fb.width; x++) p16[x] = (uint16_t)bg_px;
            }
        }
    }
    for (int r = 0; r < g_rows; r++) {
        for (int c = 0; c < g_cols; c++) {
            g_shadow[r][c].ch = ' ';
            g_shadow[r][c].fg = DISP_LIGHT_GRAY;
            g_shadow[r][c].bg = bg;
            if (!g_use_lfb) {
                render_cell_vga(c, r, ' ', DISP_LIGHT_GRAY, bg);
            }
        }
    }
}

void display_fill_row(int row, char ch, uint8_t fg, uint8_t bg) {
    if (row < 0 || row >= g_rows) return;
    for (int c = 0; c < g_cols; c++) {
        put_cell(c, row, ch, fg, bg);
    }
}

void display_hline(int row, uint8_t fg, uint8_t bg) {
    display_fill_row(row, '-', fg, bg);
}

void display_puts_at(int col, int row, const char *s, uint8_t fg, uint8_t bg) {
    if (!s || row < 0 || row >= g_rows) return;
    int c = col;
    while (*s && c < g_cols) {
        if (c >= 0) {
            put_cell(c, row, *s, fg, bg);
        }
        c++;
        s++;
    }
}

void display_printf_at(int col, int row, uint8_t fg, uint8_t bg, const char *fmt, ...) {
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    display_puts_at(col, row, buf, fg, bg);
}

void display_bar(int col, int row, int width, uint32_t pct, uint8_t fill_fg, uint8_t empty_bg) {
    if (pct > 100U) pct = 100U;
    int filled = (int)((pct * (uint32_t)width) / 100U);
    put_cell(col, row, '[', DISP_WHITE, empty_bg);
    for (int i = 0; i < width; i++) {
        if (i < filled) {
            put_cell(col + 1 + i, row, '#', fill_fg, empty_bg);
        } else {
            put_cell(col + 1 + i, row, '.', DISP_DARK_GRAY, empty_bg);
        }
    }
    put_cell(col + 1 + width, row, ']', DISP_WHITE, empty_bg);
}
