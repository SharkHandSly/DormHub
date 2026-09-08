#include "lvgl.h"

LV_FONT_DECLARE(dormhub_zh_16);

/* Keep uncommon imported CJK at the title's 24 px em without storing a second
 * full CJK bitmap set in each 4 MiB OTA slot. Common characters are native 24 px.
 * The source is the generated, tightly packed, uncompressed 1 bpp face. */
static int scale_metric(int value) {
    return value < 0 ? -((-value * 3 + 1) / 2) : (value * 3 + 1) / 2;
}

static bool title_glyph(const lv_font_t *font, lv_font_glyph_dsc_t *out,
                        uint32_t letter, uint32_t next) {
    (void)font;
    if (!dormhub_zh_16.get_glyph_dsc(&dormhub_zh_16, out, letter, next)) return false;
    out->adv_w = scale_metric(out->adv_w);
    out->box_w = scale_metric(out->box_w);
    out->box_h = scale_metric(out->box_h);
    out->ofs_x = scale_metric(out->ofs_x);
    out->ofs_y = scale_metric(out->ofs_y);
    out->format = LV_FONT_GLYPH_FORMAT_A8;
    out->stride = 0;
    return true;
}

static const void *title_bitmap(lv_font_glyph_dsc_t *glyph, lv_draw_buf_t *buffer) {
    const lv_font_fmt_txt_dsc_t *source = dormhub_zh_16.dsc;
    if (!buffer || !glyph->gid.index || source->bpp != 1 || source->bitmap_format != 0) return NULL;
    const lv_font_fmt_txt_glyph_dsc_t *dsc = &source->glyph_dsc[glyph->gid.index];
    if (!dsc->box_w || !dsc->box_h) return NULL;
    const uint8_t *bits = source->glyph_bitmap + dsc->bitmap_index;
    const uint32_t stride = lv_draw_buf_width_to_stride(glyph->box_w, LV_COLOR_FORMAT_A8);
    for (uint32_t y = 0; y < glyph->box_h; ++y) {
        const uint32_t sy = y * dsc->box_h / glyph->box_h;
        for (uint32_t x = 0; x < glyph->box_w; ++x) {
            const uint32_t sx = x * dsc->box_w / glyph->box_w;
            const uint32_t bit = sy * dsc->box_w + sx;
            buffer->data[y * stride + x] = (bits[bit / 8] & (0x80 >> (bit % 8))) ? 255 : 0;
        }
    }
    lv_draw_buf_flush_cache(buffer, NULL);
    return buffer;
}

const lv_font_t dormhub_zh_24_fallback = {
    .get_glyph_dsc = title_glyph,
    .get_glyph_bitmap = title_bitmap,
    .line_height = 30,
    .base_line = 6,
    .fallback = &lv_font_montserrat_24,
};
