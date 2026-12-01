#include "ui_draw.h"
#include <math.h>

static float fclamp01(float v) {
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static float fmax2(float a, float b) { return (a > b) ? a : b; }
static float fmin2(float a, float b) { return (a < b) ? a : b; }

static uint32_t canvas_pixel(COLORREF color, BYTE alpha) {
    return ((uint32_t)alpha << 24) | ((uint32_t)GetRValue(color) << 16) |
           ((uint32_t)GetGValue(color) << 8) | (uint32_t)GetBValue(color);
}

static void blend_pixel(uint32_t *dst, COLORREF col, float alpha01) {
    if (alpha01 <= 0.001f) return;
    if (alpha01 > 1.0f) alpha01 = 1.0f;

    uint32_t sr = GetRValue(col);
    uint32_t sg = GetGValue(col);
    uint32_t sb = GetBValue(col);

    if (alpha01 >= 0.998f) {
        *dst = (0xFFU << 24) | (sr << 16) | (sg << 8) | sb;
        return;
    }

    uint32_t d = *dst;
    float da = (float)((d >> 24) & 0xFFU) / 255.0f;
    float dr = (float)((d >> 16) & 0xFFU);
    float dg = (float)((d >> 8) & 0xFFU);
    float db = (float)(d & 0xFFU);

    float out_a = alpha01 + da * (1.0f - alpha01);
    if (out_a <= 0.0001f) {
        *dst = 0;
        return;
    }

    float inv = 1.0f - alpha01;
    float or_f = ((float)sr * alpha01 + dr * da * inv) / out_a;
    float og_f = ((float)sg * alpha01 + dg * da * inv) / out_a;
    float ob_f = ((float)sb * alpha01 + db * da * inv) / out_a;

    uint32_t oa = (uint32_t)(fclamp01(out_a) * 255.0f + 0.5f);
    uint32_t rr = (uint32_t)(fmin2(fmax2(or_f, 0.0f), 255.0f) + 0.5f);
    uint32_t gg = (uint32_t)(fmin2(fmax2(og_f, 0.0f), 255.0f) + 0.5f);
    uint32_t bb = (uint32_t)(fmin2(fmax2(ob_f, 0.0f), 255.0f) + 0.5f);
    *dst = (oa << 24) | (rr << 16) | (gg << 8) | bb;
}

static float sd_rrect(float px, float py, RECT r, float radius) {
    float x0 = (float)r.left;
    float y0 = (float)r.top;
    float x1 = (float)r.right;
    float y1 = (float)r.bottom;
    float hx = (x1 - x0) * 0.5f;
    float hy = (y1 - y0) * 0.5f;
    if (hx <= 0.0f || hy <= 0.0f) return 1000.0f;
    float max_r = fmin2(hx, hy);
    if (radius > max_r) radius = max_r;
    if (radius < 0.0f) radius = 0.0f;
    float cx = (x0 + x1) * 0.5f;
    float cy = (y0 + y1) * 0.5f;
    float qx = fabsf(px - cx) - (hx - radius);
    float qy = fabsf(py - cy) - (hy - radius);
    if (qx <= 0.0f || qy <= 0.0f) return fmax2(qx, qy) - radius;
    return sqrtf(qx * qx + qy * qy) - radius;
}

static void draw_segment_aa(UiCanvas *cv, float x0, float y0, float x1, float y1,
                            float thickness, COLORREF col, BYTE alpha) {
    if (!cv || !cv->px || alpha == 0) return;
    float half_t = thickness * 0.5f;
    int min_x = (int)floorf(fmin2(x0, x1) - half_t - 2.0f);
    int max_x = (int)ceilf(fmax2(x0, x1) + half_t + 2.0f);
    int min_y = (int)floorf(fmin2(y0, y1) - half_t - 2.0f);
    int max_y = (int)ceilf(fmax2(y0, y1) + half_t + 2.0f);
    min_x = max(min_x, cv->clip.left);
    min_y = max(min_y, cv->clip.top);
    max_x = min(max_x, cv->clip.right);
    max_y = min(max_y, cv->clip.bottom);

    float vx = x1 - x0;
    float vy = y1 - y0;
    float len2 = vx * vx + vy * vy;
    float a_base = (float)alpha / 255.0f;

    for (int py = min_y; py < max_y; py++) {
        float fy = (float)py + 0.5f;
        for (int px = min_x; px < max_x; px++) {
            float fx = (float)px + 0.5f;
            float t = 0.0f;
            if (len2 > 0.0001f) {
                t = ((fx - x0) * vx + (fy - y0) * vy) / len2;
                t = fclamp01(t);
            }
            float qx = x0 + vx * t;
            float qy = y0 + vy * t;
            float d = sqrtf((fx - qx) * (fx - qx) + (fy - qy) * (fy - qy)) - half_t;
            float cov = fclamp01(0.5f - d);
            if (cov > 0.001f) {
                blend_pixel(&cv->px[py * cv->w + px], col, a_base * cov);
            }
        }
    }
}

bool ui_canvas_init(UiCanvas *cv, HDC ref_dc, int w, int h) {
    if (!cv || w <= 0 || h <= 0) return false;
    memset(cv, 0, sizeof(*cv));

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HDC tmp_dc = ref_dc ? ref_dc : GetDC(NULL);
    cv->hdc = CreateCompatibleDC(tmp_dc);
    cv->hbmp = CreateDIBSection(tmp_dc, &bmi, DIB_RGB_COLORS, (void **)&cv->px, NULL, 0);
    if (!ref_dc && tmp_dc) ReleaseDC(NULL, tmp_dc);

    if (!cv->hdc || !cv->hbmp || !cv->px) {
        ui_canvas_free(cv);
        return false;
    }
    cv->old_bmp = SelectObject(cv->hdc, cv->hbmp);
    cv->w = w;
    cv->h = h;
    cv->clip = (RECT){0, 0, w, h};
    memset(cv->px, 0, (size_t)(w * h) * sizeof(uint32_t));
    return true;
}

bool ui_canvas_ensure(UiCanvas *cv, HDC ref_dc, int w, int h) {
    if (!cv || w <= 0 || h <= 0) return false;
    if (cv->hdc && cv->hbmp && cv->px && cv->w == w && cv->h == h) {
        return true;
    }
    ui_canvas_free(cv);
    return ui_canvas_init(cv, ref_dc, w, h);
}

void ui_canvas_free(UiCanvas *cv) {
    if (!cv) return;
    if (cv->hdc && cv->old_bmp) SelectObject(cv->hdc, cv->old_bmp);
    if (cv->hbmp) DeleteObject(cv->hbmp);
    if (cv->hdc) DeleteDC(cv->hdc);
    memset(cv, 0, sizeof(*cv));
}

void ui_canvas_clip(UiCanvas *cv, const RECT *rect) {
    RECT bounds = {0, 0, cv->w, cv->h};
    cv->clip = bounds;
    SelectClipRgn(cv->hdc, NULL);
    if (rect) {
        IntersectRect(&cv->clip, &bounds, rect);
        IntersectClipRect(cv->hdc, cv->clip.left, cv->clip.top, cv->clip.right, cv->clip.bottom);
    }
}

static void fill_solid(UiCanvas *cv, RECT rect, uint32_t pixel) {
    for (LONG y = rect.top; y < rect.bottom; y++) {
        uint32_t *row = cv->px + y * cv->w;
        for (LONG x = rect.left; x < rect.right; x++) row[x] = pixel;
    }
}

void ui_canvas_clear(UiCanvas *cv, COLORREF col, BYTE alpha) {
    if (!cv || !cv->px) return;
    fill_solid(cv, cv->clip, alpha ? canvas_pixel(col, alpha) : 0);
}

void ui_canvas_premultiply(UiCanvas *cv) {
    if (!cv || !cv->px) return;
    size_t n = (size_t)cv->w * (size_t)cv->h;
    for (size_t i = 0; i < n; i++) {
        uint32_t c = cv->px[i];
        uint32_t a = (c >> 24) & 0xFFU;
        if (a == 255) continue;
        if (a == 0) {
            cv->px[i] = 0;
            continue;
        }
        uint32_t r = (((c >> 16) & 0xFFU) * a + 127U) / 255U;
        uint32_t g = (((c >> 8) & 0xFFU) * a + 127U) / 255U;
        uint32_t b = ((c & 0xFFU) * a + 127U) / 255U;
        cv->px[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
}

void ui_canvas_force_alpha_rect(UiCanvas *cv, RECT r, BYTE alpha) {
    if (!cv || !cv->px) return;
    RECT box;
    if (!IntersectRect(&box, &r, &cv->clip)) return;
    uint32_t amask = ((uint32_t)alpha) << 24;
    for (int py = box.top; py < box.bottom; py++) {
        for (int px = box.left; px < box.right; px++) {
            cv->px[py * cv->w + px] = (cv->px[py * cv->w + px] & 0x00FFFFFFU) | amask;
        }
    }
}

void ui_fill_rect(UiCanvas *cv, RECT r, COLORREF col, BYTE alpha) {
    if (!cv || !cv->px || alpha == 0) return;
    RECT box;
    if (!IntersectRect(&box, &r, &cv->clip)) return;
    if (alpha == 255) {
        fill_solid(cv, box, canvas_pixel(col, alpha));
        return;
    }
    float a = (float)alpha / 255.0f;
    for (int py = box.top; py < box.bottom; py++) {
        for (int px = box.left; px < box.right; px++) {
            blend_pixel(&cv->px[py * cv->w + px], col, a);
        }
    }
}

void ui_fill_rrect(UiCanvas *cv, RECT r, float radius, COLORREF fill_col, BYTE alpha) {
    if (!cv || !cv->px || alpha == 0) return;
    int x0 = r.left - 2; x0 = max(x0, cv->clip.left);
    int y0 = r.top - 2; y0 = max(y0, cv->clip.top);
    int x1 = r.right + 2; x1 = min(x1, cv->clip.right);
    int y1 = r.bottom + 2; y1 = min(y1, cv->clip.bottom);
    float a_base = (float)alpha / 255.0f;
    for (int py = y0; py < y1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float fx = (float)px + 0.5f;
            float d = sd_rrect(fx, fy, r, radius);
            float cov = fclamp01(0.5f - d);
            if (cov > 0.001f) {
                blend_pixel(&cv->px[py * cv->w + px], fill_col, a_base * cov);
            }
        }
    }
}

void ui_stroke_rrect(UiCanvas *cv, RECT r, float radius, float thickness, COLORREF border_col, BYTE alpha) {
    if (!cv || !cv->px || alpha == 0 || thickness <= 0.0f) return;
    int x0 = r.left - 2; x0 = max(x0, cv->clip.left);
    int y0 = r.top - 2; y0 = max(y0, cv->clip.top);
    int x1 = r.right + 2; x1 = min(x1, cv->clip.right);
    int y1 = r.bottom + 2; y1 = min(y1, cv->clip.bottom);
    float half_t = thickness * 0.5f;
    float a_base = (float)alpha / 255.0f;
    for (int py = y0; py < y1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float fx = (float)px + 0.5f;
            float d = sd_rrect(fx, fy, r, radius);
            float cov = fclamp01(half_t + 0.5f - fabsf(d + half_t));
            if (cov > 0.001f) {
                blend_pixel(&cv->px[py * cv->w + px], border_col, a_base * cov);
            }
        }
    }
}

void ui_shadow_rrect(UiCanvas *cv, RECT r, float radius, float blur, int offset_y, COLORREF col, BYTE max_alpha) {
    if (!cv || !cv->px || max_alpha == 0 || blur <= 0.0f) return;
    RECT sr = { r.left, r.top + offset_y, r.right, r.bottom + offset_y };
    int pad = (int)ceilf(blur) + 2;
    int x0 = sr.left - pad; x0 = max(x0, cv->clip.left);
    int y0 = sr.top - pad; y0 = max(y0, cv->clip.top);
    int x1 = sr.right + pad; x1 = min(x1, cv->clip.right);
    int y1 = sr.bottom + pad; y1 = min(y1, cv->clip.bottom);
    float a_base = (float)max_alpha / 255.0f;
    for (int py = y0; py < y1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float fx = (float)px + 0.5f;
            float d = sd_rrect(fx, fy, sr, radius);
            if (d < blur) {
                float t = fclamp01(1.0f - fmax2(d, 0.0f) / blur);
                float a = a_base * t * t;
                if (a > 0.001f) {
                    blend_pixel(&cv->px[py * cv->w + px], col, a);
                }
            }
        }
    }
}

void ui_glow_rrect(UiCanvas *cv, RECT r, float radius, float spread, COLORREF glow_col, BYTE max_alpha) {
    if (!cv || !cv->px || max_alpha == 0 || spread <= 0.0f) return;
    int pad = (int)ceilf(spread) + 2;
    int x0 = r.left - pad; x0 = max(x0, cv->clip.left);
    int y0 = r.top - pad; y0 = max(y0, cv->clip.top);
    int x1 = r.right + pad; x1 = min(x1, cv->clip.right);
    int y1 = r.bottom + pad; y1 = min(y1, cv->clip.bottom);
    float a_base = (float)max_alpha / 255.0f;
    for (int py = y0; py < y1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float fx = (float)px + 0.5f;
            float d = sd_rrect(fx, fy, r, radius);
            if (d > -0.5f && d < spread) {
                float dist_out = fmax2(d, 0.0f);
                float t = fclamp01(1.0f - dist_out / spread);
                float a = a_base * t * t;
                if (a > 0.001f) {
                    blend_pixel(&cv->px[py * cv->w + px], glow_col, a);
                }
            }
        }
    }
}

void ui_draw_circle(UiCanvas *cv, float cx, float cy, float radius, COLORREF col, BYTE alpha) {
    if (!cv || !cv->px || alpha == 0 || radius <= 0.0f) return;
    int x0 = (int)floorf(cx - radius - 2.0f); x0 = max(x0, cv->clip.left);
    int y0 = (int)floorf(cy - radius - 2.0f); y0 = max(y0, cv->clip.top);
    int x1 = (int)ceilf(cx + radius + 2.0f); x1 = min(x1, cv->clip.right);
    int y1 = (int)ceilf(cy + radius + 2.0f); y1 = min(y1, cv->clip.bottom);
    float a_base = (float)alpha / 255.0f;
    for (int py = y0; py < y1; py++) {
        float fy = (float)py + 0.5f;
        for (int px = x0; px < x1; px++) {
            float fx = (float)px + 0.5f;
            float d = sqrtf((fx - cx) * (fx - cx) + (fy - cy) * (fy - cy)) - radius;
            float cov = fclamp01(0.5f - d);
            if (cov > 0.001f) {
                blend_pixel(&cv->px[py * cv->w + px], col, a_base * cov);
            }
        }
    }
}

void ui_draw_switch(UiCanvas *cv, RECT r, bool on, bool hover, bool disabled) {
    if (!cv) return;
    int h = r.bottom - r.top;
    float radius = (float)h * 0.5f;
    COLORREF track = on ? (hover && !disabled ? UI_COL_PRIMARY_HOVER : UI_COL_PRIMARY)
                        : (hover && !disabled ? UI_COL_INPUT_HOVER : UI_COL_SWITCH_OFF);
    BYTE track_a = disabled ? 130 : 255;
    ui_fill_rrect(cv, r, radius, track, track_a);

    float pad = (float)h * 0.14f;
    if (pad < 2.0f) pad = 2.0f;
    float knob_r = (float)h * 0.5f - pad;
    float ky = (float)r.top + (float)h * 0.5f;
    float kx = on ? ((float)r.right - pad - knob_r) : ((float)r.left + pad + knob_r);
    ui_draw_circle(cv, kx, ky + 1.0f, knob_r + 0.8f, RGB(15, 23, 42), disabled ? 16 : 36);
    ui_draw_circle(cv, kx, ky, knob_r, RGB(255, 255, 255), disabled ? 210 : 255);
}

void ui_draw_chevron(UiCanvas *cv, int cx, int cy, float half_size, bool up, COLORREF col) {
    float fcx = (float)cx;
    float fcy = (float)cy;
    float dy = half_size * 0.48f;
    float th = fmax2(1.4f, half_size * 0.34f);
    if (up) {
        draw_segment_aa(cv, fcx - half_size, fcy + dy, fcx, fcy - dy, th, col, 255);
        draw_segment_aa(cv, fcx, fcy - dy, fcx + half_size, fcy + dy, th, col, 255);
    } else {
        draw_segment_aa(cv, fcx - half_size, fcy - dy, fcx, fcy + dy, th, col, 255);
        draw_segment_aa(cv, fcx, fcy + dy, fcx + half_size, fcy - dy, th, col, 255);
    }
}

void ui_draw_check(UiCanvas *cv, int cx, int cy, float scale, COLORREF col) {
    float fcx = (float)cx;
    float fcy = (float)cy;
    float th = fmax2(1.5f, 1.6f * scale);
    draw_segment_aa(cv, fcx - 4.2f * scale, fcy + 0.2f * scale,
                    fcx - 1.2f * scale, fcy + 3.2f * scale, th, col, 255);
    draw_segment_aa(cv, fcx - 1.2f * scale, fcy + 3.2f * scale,
                    fcx + 4.4f * scale, fcy - 3.0f * scale, th, col, 255);
}

void ui_draw_pin(UiCanvas *cv, int cx, int cy, float scale, COLORREF col) {
    static const float outline[][2] = {
        { -3.5f, -5.0f }, { 3.5f, -5.0f }, { 2.3f, -3.5f }, { 2.3f, -0.5f },
        { 4.0f, 1.5f }, { -4.0f, 1.5f }, { -2.3f, -0.5f }, { -2.3f, -3.5f },
        { -3.5f, -5.0f }
    };
    float thickness = fmax2(1.3f, 1.3f * scale);
    for (size_t i = 1; i < sizeof(outline) / sizeof(outline[0]); i++) {
        draw_segment_aa(cv, cx + outline[i - 1][0] * scale, cy + outline[i - 1][1] * scale,
                        cx + outline[i][0] * scale, cy + outline[i][1] * scale, thickness, col, 255);
    }
    draw_segment_aa(cv, (float)cx, cy + 1.5f * scale,
                    (float)cx, cy + 5.5f * scale, thickness, col, 255);
}

void ui_draw_close_x(UiCanvas *cv, int cx, int cy, float half_size, COLORREF col) {
    float fcx = (float)cx;
    float fcy = (float)cy;
    float th = fmax2(1.4f, half_size * 0.32f);
    draw_segment_aa(cv, fcx - half_size, fcy - half_size, fcx + half_size, fcy + half_size, th, col, 255);
    draw_segment_aa(cv, fcx + half_size, fcy - half_size, fcx - half_size, fcy + half_size, th, col, 255);
}

void ui_draw_min_bar(UiCanvas *cv, int cx, int cy, float half_size, COLORREF col) {
    float fcx = (float)cx;
    float fcy = (float)cy;
    float th = fmax2(1.4f, half_size * 0.32f);
    draw_segment_aa(cv, fcx - half_size, fcy, fcx + half_size, fcy, th, col, 255);
}

void ui_draw_text(UiCanvas *cv, const wchar_t *text, RECT r, HFONT font, COLORREF col, UINT dt_flags) {
    if (!cv || !cv->hdc || !text) return;
    GdiFlush();
    HGDIOBJ old_f = font ? SelectObject(cv->hdc, font) : NULL;
    SetBkMode(cv->hdc, TRANSPARENT);
    SetTextColor(cv->hdc, col);
    DrawTextW(cv->hdc, text, -1, &r, dt_flags);
    GdiFlush();
    if (old_f) SelectObject(cv->hdc, old_f);
}

HFONT ui_create_font(UINT dpi, int pt_size, int weight) {
    if (dpi == 0) dpi = 96;
    int h = -MulDiv(pt_size, (int)dpi, 72);
    return CreateFontW(h, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

HICON ui_create_app_icon(int size_px) {
    return (HICON)LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(IDI_APP_ICON),
                            IMAGE_ICON, size_px, size_px, LR_DEFAULTCOLOR);
}
