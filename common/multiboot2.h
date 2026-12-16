#ifndef COMMON_MULTIBOOT2_H
#define COMMON_MULTIBOOT2_H

#include "types.h"

#define MULTIBOOT2_HEADER_MAGIC     0xE85250D6U
#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289U

#define MULTIBOOT_TAG_TYPE_END          0
#define MULTIBOOT_TAG_TYPE_MMAP         6
#define MULTIBOOT_TAG_TYPE_FRAMEBUFFER  8

#define MULTIBOOT_FRAMEBUFFER_TYPE_INDEXED  0
#define MULTIBOOT_FRAMEBUFFER_TYPE_RGB      1
#define MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT 2

typedef struct PACKED {
    uint32_t total_size;
    uint32_t reserved;
} mb2_info_header_t;

typedef struct PACKED {
    uint32_t type;
    uint32_t size;
} mb2_tag_t;

typedef struct PACKED {
    uint32_t type;
    uint32_t size;
    uint64_t addr;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t  bpp;
    uint8_t  fb_type;
    uint16_t reserved;
    uint8_t  red_field_position;
    uint8_t  red_mask_size;
    uint8_t  green_field_position;
    uint8_t  green_mask_size;
    uint8_t  blue_field_position;
    uint8_t  blue_mask_size;
} mb2_tag_framebuffer_t;

typedef struct {
    bool     present;
    uint32_t phys_addr;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t  bpp;
    uint8_t  fb_type;
    uint8_t  red_pos;
    uint8_t  red_size;
    uint8_t  green_pos;
    uint8_t  green_size;
    uint8_t  blue_pos;
    uint8_t  blue_size;
} mb_fb_info_t;

static inline void mb2_parse_framebuffer(uint32_t magic, uint32_t mb_info_addr, mb_fb_info_t *out) {
    out->present = false;
    out->phys_addr = 0x000B8000U;
    out->pitch = 160;
    out->width = 80;
    out->height = 25;
    out->bpp = 16;
    out->fb_type = MULTIBOOT_FRAMEBUFFER_TYPE_EGA_TEXT;
    out->red_pos = 16;
    out->red_size = 8;
    out->green_pos = 8;
    out->green_size = 8;
    out->blue_pos = 0;
    out->blue_size = 8;

    if (magic != MULTIBOOT2_BOOTLOADER_MAGIC || mb_info_addr == 0) {
        return;
    }

    const mb2_info_header_t *hdr = (const mb2_info_header_t *)(uintptr_t)mb_info_addr;
    uint32_t end = mb_info_addr + hdr->total_size;
    uint32_t ptr = mb_info_addr + 8;

    while (ptr + sizeof(mb2_tag_t) <= end) {
        const mb2_tag_t *tag = (const mb2_tag_t *)(uintptr_t)ptr;
        if (tag->type == MULTIBOOT_TAG_TYPE_END || tag->size < 8) {
            break;
        }
        if (tag->type == MULTIBOOT_TAG_TYPE_FRAMEBUFFER && tag->size >= 32) {
            const mb2_tag_framebuffer_t *fb = (const mb2_tag_framebuffer_t *)tag;
            /* Only accept 32-bit physical addresses in 32-bit protected mode */
            if ((uint32_t)(fb->addr >> 32) == 0 && fb->addr != 0) {
                out->present = true;
                out->phys_addr = (uint32_t)fb->addr;
                out->pitch = fb->pitch;
                out->width = fb->width;
                out->height = fb->height;
                out->bpp = fb->bpp;
                out->fb_type = fb->fb_type;
                if (fb->fb_type == MULTIBOOT_FRAMEBUFFER_TYPE_RGB && fb->size >= sizeof(mb2_tag_framebuffer_t)) {
                    out->red_pos = fb->red_field_position;
                    out->red_size = fb->red_mask_size;
                    out->green_pos = fb->green_field_position;
                    out->green_size = fb->green_mask_size;
                    out->blue_pos = fb->blue_field_position;
                    out->blue_size = fb->blue_mask_size;
                }
            }
            break;
        }
        ptr += (tag->size + 7U) & ~7U;
    }
}

#endif /* COMMON_MULTIBOOT2_H */
