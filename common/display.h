#ifndef COMMON_DISPLAY_H
#define COMMON_DISPLAY_H

#include "types.h"
#include "multiboot2.h"

/* Standard 16-color VGA palette indices */
enum {
    DISP_BLACK         = 0,
    DISP_BLUE          = 1,
    DISP_GREEN         = 2,
    DISP_CYAN          = 3,
    DISP_RED           = 4,
    DISP_MAGENTA       = 5,
    DISP_BROWN         = 6,
    DISP_LIGHT_GRAY    = 7,
    DISP_DARK_GRAY     = 8,
    DISP_LIGHT_BLUE    = 9,
    DISP_LIGHT_GREEN   = 10,
    DISP_LIGHT_CYAN    = 11,
    DISP_LIGHT_RED     = 12,
    DISP_YELLOW        = 14,
    DISP_WHITE         = 15
};

void display_init(const mb_fb_info_t *fb);
int  display_cols(void);
int  display_rows(void);
void display_clear(uint8_t bg);
void display_fill_row(int row, char ch, uint8_t fg, uint8_t bg);
void display_hline(int row, uint8_t fg, uint8_t bg);
void display_puts_at(int col, int row, const char *s, uint8_t fg, uint8_t bg);
void display_printf_at(int col, int row, uint8_t fg, uint8_t bg, const char *fmt, ...);
void display_bar(int col, int row, int width, uint32_t pct, uint8_t fill_fg, uint8_t empty_bg);

#endif /* COMMON_DISPLAY_H */
