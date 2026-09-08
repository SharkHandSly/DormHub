#include "lvgl.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LV_FONT_DECLARE(dormhub_zh_10);
LV_FONT_DECLARE(dormhub_zh_16);
LV_FONT_DECLARE(dormhub_zh_24);
LV_FONT_DECLARE(dormhub_zh_24_fallback);

/* Exercise the actual LVGL resolver AND bitmap callback, including rare CJK. */
static void check_glyph(const lv_font_t *font, uint32_t cp) {
    lv_font_glyph_dsc_t glyph;
    assert(lv_font_get_glyph_dsc(font, &glyph, cp, 0));
    assert(!glyph.is_placeholder);
    if (!glyph.box_w || !glyph.box_h) return;
    lv_draw_buf_t *buf = lv_draw_buf_create(glyph.box_w, glyph.box_h, LV_COLOR_FORMAT_A8, 0);
    assert(buf);
    const lv_draw_buf_t *rendered = lv_font_get_glyph_bitmap(&glyph, buf);
    assert(rendered == buf);
    const unsigned char *pixels = rendered->data;
    unsigned ink = 0;
    unsigned stride = lv_draw_buf_width_to_stride(glyph.box_w, LV_COLOR_FORMAT_A8);
    for (unsigned y = 0; y < glyph.box_h; ++y)
        for (unsigned x = 0; x < glyph.box_w; ++x) ink += pixels[y * stride + x] != 0;
    if (!ink && cp != 0x20 && cp != 0xa0 && cp != 0x3000) { fprintf(stderr, "Empty glyph U+%04X at line height %ld\n", cp, (long)font->line_height); abort(); }
    lv_font_glyph_release_draw_data(&glyph);
    lv_draw_buf_destroy(buf);
}

static void render_sample(const char *path) {
    const uint32_t sample[] = {0x8bfe,0x8868,0x63d0,0x9192,0x3400,0xff1a,
        0x201c,0x4e2d,0x6587,0x201d,0x2014,0x2026,0x00b0,'C',0x2192,0x2713};
    const lv_font_t *fonts[] = {&dormhub_zh_24, &dormhub_zh_16, &dormhub_zh_10};
    unsigned char canvas[140][400];
    memset(canvas, 255, sizeof(canvas));
    for (unsigned row = 0; row < 3; ++row) {
        const lv_font_t *font = fonts[row];
        int x = 10, baseline = 10 + row * 45 + font->line_height - font->base_line;
        for (unsigned c = 0; c < sizeof(sample)/sizeof(sample[0]); ++c) {
            lv_font_glyph_dsc_t g;
            assert(lv_font_get_glyph_dsc(font, &g, sample[c], 0));
            lv_draw_buf_t *buf = lv_draw_buf_create(g.box_w, g.box_h, LV_COLOR_FORMAT_A8, 0);
            assert(buf);
            const lv_draw_buf_t *rendered = lv_font_get_glyph_bitmap(&g, buf);
            assert(rendered == buf);
            const unsigned char *bitmap = rendered->data;
            const unsigned stride = lv_draw_buf_width_to_stride(g.box_w, LV_COLOR_FORMAT_A8);
            for (int py = 0; py < g.box_h; ++py) for (int px = 0; px < g.box_w; ++px) {
                int dx = x + g.ofs_x + px, dy = baseline - g.box_h - g.ofs_y + py;
                assert(dx >= 0 && dx < 400 && dy >= 0 && dy < 140);
                canvas[dy][dx] = 255 - bitmap[py * stride + px];
            }
            x += g.adv_w;
            lv_draw_buf_destroy(buf);
        }
    }
    FILE *out = fopen(path, "wb");
    assert(out);
    fprintf(out, "P5\n400 140\n255\n");
    assert(fwrite(canvas, 1, sizeof(canvas), out) == sizeof(canvas));
    fclose(out);
}

int main(int argc, char **argv) {
    lv_init();
    const lv_font_t *fonts[] = {&dormhub_zh_10, &dormhub_zh_16, &dormhub_zh_24};
    const uint32_t punctuation[] = {0xb0,0xb7,0x2014,0x2018,0x2019,0x201c,0x201d,
        0x2026,0x2103,0x2192,0x2713,0x3001,0x3002,0xff0c,0xff01,0xff1a,0xff1f};
    for (unsigned f = 0; f < 3; ++f) {
        for (unsigned i = 0; i < sizeof(punctuation)/sizeof(punctuation[0]); ++i)
            check_glyph(fonts[f], punctuation[i]);
    }
    lv_point_t measured;
    lv_text_get_size(&measured, "10:30-11:10", &dormhub_zh_10, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    assert(measured.x <= 57);  /* Longest timetable time fits without shrinking. */
    lv_text_get_size(&measured, "27C 55% 电90%", &dormhub_zh_16, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    assert(measured.x <= 126); /* Status must not wrap into the separator. */
    unsigned count = 0;
    /* Every supported Chinese character must resolve at 24 px, never at 16 px. */
    for (uint32_t cp = 0x3400; cp <= 0x9fff; ++cp) {
        lv_font_glyph_dsc_t source, title;
        if (!dormhub_zh_16.get_glyph_dsc(&dormhub_zh_16, &source, cp, 0) ||
            !source.adv_w || !source.box_w || !source.box_h) continue;
        assert(lv_font_get_glyph_dsc(&dormhub_zh_24, &title, cp, 0));
        if (title.is_placeholder || title.adv_w != 24) {
            fprintf(stderr, "U+%04X title width %u source width %u\n", cp, title.adv_w, source.adv_w);
            abort();
        }
        check_glyph(&dormhub_zh_24, cp);
        ++count;
    }
    lv_font_glyph_dsc_t rare;
    assert(lv_font_get_glyph_dsc(&dormhub_zh_24, &rare, 0x3400, 0));
    assert(rare.resolved_font == &dormhub_zh_24_fallback);
    /* A UTF-8 corpus generated from product source catches punctuation added later. */
    if (argc > 1) {
        FILE *in = fopen(argv[1], "r");
        assert(in);
        unsigned cp;
        while (fscanf(in, "%x", &cp) == 1)
            for (unsigned f = 0; f < 3; ++f) check_glyph(fonts[f], cp);
        fclose(in);
    }
    if (argc > 2) render_sample(argv[2]);
    printf("Font tests passed: %u CJK glyphs at 24 px, punctuation and source corpus rendered.\n", count);
    lv_deinit();
    return 0;
}
