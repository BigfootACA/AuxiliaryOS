/**
 * @file lv_draw_sw_neon.h
 */

#ifndef LV_DRAW_SW_NEON_H
#define LV_DRAW_SW_NEON_H

#if defined(__aarch64__) && defined(LV_DRAW_SW_BLEND_PRIVATE_H) && !defined(LV_AUX_SW_REFERENCE)
typedef uint32_t lv_aux_pixels4 __attribute__((vector_size(16)));

static inline lv_aux_pixels4 lv_aux_mix(lv_aux_pixels4 s, lv_aux_pixels4 d, lv_aux_pixels4 a)
{
    lv_aux_pixels4 out = {0xff000000, 0xff000000, 0xff000000, 0xff000000};
    lv_aux_pixels4 full = (lv_aux_pixels4)(a >= LV_OPA_MAX);
    lv_aux_pixels4 zero = (lv_aux_pixels4)(a <= LV_OPA_MIN);

    for(unsigned shift = 0; shift < 24; shift += 8) {
        lv_aux_pixels4 c = (((s >> shift) & 255) * a + ((d >> shift) & 255) * (255 - a)) >> 8;
        out |= c << shift;
    }
    out = (out & ~full) | (((s & 0xffffff) | (a << 24)) & full);
    return (out & ~zero) | (d & zero);
}

static inline lv_result_t lv_aux_blend(void * dest, int32_t stride, int32_t w, int32_t h,
                                     const void * source, int32_t src_stride, uint32_t color,
                                     const lv_opa_t * mask, int32_t mask_stride, lv_opa_t opa)
{
    uint8_t * dst = dest;
    const uint8_t * src = source;
    lv_aux_pixels4 fill = {color, color, color, color};

    if(!source && !mask && opa >= LV_OPA_MAX) {
        lv_aux_pixels4 opaque_fill = {color | 0xff000000U, color | 0xff000000U,
                                      color | 0xff000000U, color | 0xff000000U};
        for(int32_t y = 0; y < h; y++, dst += stride) {
            int32_t x = 0;
            for(; x + 4 <= w; x += 4) __builtin_memcpy(dst + x * 4, &opaque_fill, sizeof(opaque_fill));
        uint32_t pixel = color | 0xff000000U;
        for(; x < w; x++) lv_memcpy(dst + x * 4, &pixel, sizeof(pixel));
        }
        return LV_RESULT_OK;
    }

    /* The general alpha destination formula remains in LVGL's C renderer. */
    if(source || mask || opa < LV_OPA_MAX) {
        for(int32_t y = 0; y < h; y++)
            for(int32_t x = 0; x < w; x++)
                if(dst[y * stride + x * 4 + 3] != 255) return LV_RESULT_INVALID;
    }
    for(int32_t y = 0; y < h; y++, dst += stride) {
        for(int32_t x = 0; x < w; x += 4) {
            lv_aux_pixels4 s = fill, d, a;
            uint32_t tail[4] = {0}, input[4] = {0};
            int32_t n = w - x < 4 ? w - x : 4;

            if(n == 4) {
                __builtin_memcpy(&d, dst + x * 4, sizeof(d));
                if(src) __builtin_memcpy(&s, src + x * 4, sizeof(s));
            }
            else {
                lv_memcpy(tail, dst + x * 4, n * 4);
                __builtin_memcpy(&d, tail, sizeof(d));
                if(src) {
                    lv_memcpy(input, src + x * 4, n * 4);
                    __builtin_memcpy(&s, input, sizeof(s));
                }
            }
            a = src ? s >> 24 : (lv_aux_pixels4){255, 255, 255, 255};
            if(mask) {
                lv_aux_pixels4 m = {mask[x], n > 1 ? mask[x + 1] : 0,
                                   n > 2 ? mask[x + 2] : 0, n > 3 ? mask[x + 3] : 0};
                if(src) a = opa < LV_OPA_MAX ? (a * m * opa) >> 16 : (a * m) >> 8;
                else a = opa < LV_OPA_MAX ? (m * opa) >> 8 : m;
            }
            else if(opa < LV_OPA_MAX) a = src ? (a * opa) >> 8 : (lv_aux_pixels4){opa, opa, opa, opa};
            lv_aux_pixels4 out = lv_aux_mix(s, d, a);
            if(n == 4) __builtin_memcpy(dst + x * 4, &out, sizeof(out));
            else lv_memcpy(dst + x * 4, &out, n * 4);
        }
        if(src) src += src_stride;
        if(mask) mask += mask_stride;
    }
    return LV_RESULT_OK;
}

static inline lv_result_t lv_aux_color_blend_to_argb8888(lv_draw_sw_blend_fill_dsc_t * dsc)
{
    return lv_aux_blend(dsc->dest_buf, dsc->dest_stride, dsc->dest_w, dsc->dest_h,
                        NULL, 0, lv_color_to_u32(dsc->color), dsc->mask_buf, dsc->mask_stride, dsc->opa);
}

static inline lv_result_t lv_aux_image_blend_to_argb8888(lv_draw_sw_blend_image_dsc_t * dsc)
{
    return lv_aux_blend(dsc->dest_buf, dsc->dest_stride, dsc->dest_w, dsc->dest_h,
                        dsc->src_buf, dsc->src_stride, 0, dsc->mask_buf, dsc->mask_stride, dsc->opa);
}
#define LV_DRAW_SW_COLOR_BLEND_TO_ARGB8888(dsc) lv_aux_color_blend_to_argb8888(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_ARGB8888_WITH_OPA(dsc) lv_aux_color_blend_to_argb8888(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_ARGB8888_WITH_MASK(dsc) lv_aux_color_blend_to_argb8888(dsc)
#define LV_DRAW_SW_COLOR_BLEND_TO_ARGB8888_MIX_MASK_OPA(dsc) lv_aux_color_blend_to_argb8888(dsc)
#define LV_DRAW_SW_ARGB8888_BLEND_NORMAL_TO_ARGB8888(dsc) lv_aux_image_blend_to_argb8888(dsc)
#define LV_DRAW_SW_ARGB8888_BLEND_NORMAL_TO_ARGB8888_WITH_OPA(dsc) lv_aux_image_blend_to_argb8888(dsc)
#define LV_DRAW_SW_ARGB8888_BLEND_NORMAL_TO_ARGB8888_WITH_MASK(dsc) lv_aux_image_blend_to_argb8888(dsc)
#define LV_DRAW_SW_ARGB8888_BLEND_NORMAL_TO_ARGB8888_MIX_MASK_OPA(dsc) lv_aux_image_blend_to_argb8888(dsc)
#endif
#endif
