#include "pixel_theme.h"

#include <cmath>
#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "pixel_theme_data.h"

namespace {

constexpr uint32_t kStageFillRgb = 0xFFF3E9;
constexpr int kCornerRadius = 15;
constexpr uint32_t kHopMs = 600;
constexpr int kHopStepMs = 100;
constexpr int kGlowMid = 0;   // rest: dim warm lamp
constexpr int kGlowLow = 1;   // idle breathing low
constexpr int kGlowHigh = 2;  // focus / idle breathing high

uint16_t Rgb565(uint32_t rgb) {
    return static_cast<uint16_t>(((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x07E0) |
                                 ((rgb >> 3) & 0x001F));
}

}  // namespace

PixelTheme::~PixelTheme() {
    FreeBuffers();
}

uint8_t* PixelTheme::Alloc(size_t bytes) {
    return static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

void PixelTheme::FreeBuffers() {
    for (int i = 0; i < 3; ++i) {
        if (base_[i] != nullptr) {
            heap_caps_free(base_[i]);
            base_[i] = nullptr;
        }
        if (tail_[i] != nullptr) {
            heap_caps_free(tail_[i]);
            tail_[i] = nullptr;
        }
    }
    if (body_ != nullptr) {
        heap_caps_free(body_);
        body_ = nullptr;
    }
    if (blink_ != nullptr) {
        heap_caps_free(blink_);
        blink_ = nullptr;
    }
    if (happy_ != nullptr) {
        heap_caps_free(happy_);
        happy_ = nullptr;
    }
    if (frame_ != nullptr) {
        heap_caps_free(frame_);
        frame_ = nullptr;
    }
}

void PixelTheme::DecodeAsset(const uint8_t* src, uint8_t* dst, int raw_len) {
    int sp = 0;
    int dp = 0;
    while (dp < raw_len) {
        const uint8_t flags = src[sp++];
        for (int bit = 0; bit < 8 && dp < raw_len; ++bit) {
            if ((flags >> bit) & 1) {
                const uint8_t lo = src[sp++];
                const uint8_t hi = src[sp++];
                const int off = lo | ((hi & 0x0F) << 8);
                const int code = hi >> 4;
                int len = code + 3;
                if (code == 15) {
                    len = 18 + src[sp++];
                }
                for (int i = 0; i < len && dp < raw_len; ++i) {
                    dst[dp] = dst[dp - off];
                    ++dp;
                }
            } else {
                dst[dp++] = src[sp++];
            }
        }
    }
}

void PixelTheme::BakeCorners(uint8_t* buf) {
    if (buf == nullptr) {
        return;
    }
    const uint16_t fill = Rgb565(kStageFillRgb);
    const int fr = (fill >> 11) & 0x1F;
    const int fg = (fill >> 5) & 0x3F;
    const int fb = fill & 0x1F;
    uint16_t* px = reinterpret_cast<uint16_t*>(buf);
    auto blend = [&](int x, int y, float cov) {
        if (cov <= 0.0f) {
            px[y * kWidth + x] = fill;
            return;
        }
        if (cov >= 1.0f) {
            return;
        }
        const uint16_t v = px[y * kWidth + x];
        const int vr = (v >> 11) & 0x1F;
        const int vg = (v >> 5) & 0x3F;
        const int vb = v & 0x1F;
        const int nr = static_cast<int>(vr * cov + fr * (1.0f - cov) + 0.5f);
        const int ng = static_cast<int>(vg * cov + fg * (1.0f - cov) + 0.5f);
        const int nb = static_cast<int>(vb * cov + fb * (1.0f - cov) + 0.5f);
        px[y * kWidth + x] = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
    };
    const int r = kCornerRadius;
    for (int y = 0; y < r; ++y) {
        for (int x = 0; x < r; ++x) {
            const float dx = (static_cast<float>(x) + 0.5f) - static_cast<float>(r);
            const float dy = (static_cast<float>(y) + 0.5f) - static_cast<float>(r);
            float cov = static_cast<float>(r) + 0.5f - sqrtf(dx * dx + dy * dy);
            if (cov < 0.0f) {
                cov = 0.0f;
            } else if (cov > 1.0f) {
                cov = 1.0f;
            }
            blend(x, y, cov);
            blend(kWidth - 1 - x, y, cov);
            blend(x, kHeight - 1 - y, cov);
            blend(kWidth - 1 - x, kHeight - 1 - y, cov);
        }
    }
}

void PixelTheme::BuildBases() {
    // Decode the base scene indices once, then pre-composite the three lamp
    // glow levels directly into full-resolution RGB565 buffers (2x2 blocks).
    uint8_t* raw = Alloc(static_cast<size_t>(pixel_theme_data::kRaw_base));
    if (raw == nullptr) {
        return;
    }
    DecodeAsset(pixel_theme_data::kLz_base, raw, pixel_theme_data::kRaw_base);

    static const float kLevels[3] = {0.38f, 0.78f, 1.0f};
    const int glow_r = 31;
    const int glow_g = 57;
    const int glow_b = 20;
    const uint16_t* pal = pixel_theme_data::kPal_base;

    for (int lv = 0; lv < 3; ++lv) {
        uint8_t* buf = base_[lv];
        if (buf == nullptr) {
            continue;
        }
        uint16_t* out = reinterpret_cast<uint16_t*>(buf);
        for (int gy = 0; gy < pixel_theme_data::kGridH; ++gy) {
            for (int gx = 0; gx < pixel_theme_data::kGridW; ++gx) {
                uint16_t c = pal[raw[gy * pixel_theme_data::kGridW + gx]];
                const float dx = (static_cast<float>(gx) - 23.5f) / 1.15f;
                const float dy = (static_cast<float>(gy) - 18.0f) / 0.92f;
                const float d = sqrtf(dx * dx + dy * dy);
                if (d < 20.0f && (((gx + gy) & 1) == 0 || d < 9.5f)) {
                    const int a =
                        static_cast<int>(66.0f * (1.0f - d / 20.0f) * kLevels[lv]);
                    if (a > 0) {
                        const int r = (c >> 11) & 0x1F;
                        const int g = (c >> 5) & 0x3F;
                        const int b = c & 0x1F;
                        const int nr = r + (glow_r - r) * a / 255;
                        const int ng = g + (glow_g - g) * a / 255;
                        const int nb = b + (glow_b - b) * a / 255;
                        c = static_cast<uint16_t>((nr << 11) | (ng << 5) | nb);
                    }
                }
                const int px = gx * 2;
                const int py = gy * 2;
                uint16_t* r0 = out + py * kWidth + px;
                uint16_t* r1 = r0 + kWidth;
                r0[0] = c;
                r0[1] = c;
                r1[0] = c;
                r1[1] = c;
            }
        }
        BakeCorners(buf);
    }
    heap_caps_free(raw);
}

bool PixelTheme::Ensure(lv_obj_t* parent) {
    if (ready()) {
        return true;
    }
    if (parent == nullptr) {
        return false;
    }
    using namespace pixel_theme_data;
    frame_ = Alloc(kFrameBytes);
    for (int i = 0; i < 3; ++i) {
        base_[i] = Alloc(kFrameBytes);
        tail_[i] = Alloc(kRaw_tail0);
    }
    body_ = Alloc(kRaw_body);
    blink_ = Alloc(kRaw_blink);
    happy_ = Alloc(kRaw_happy);
    if (frame_ == nullptr || base_[0] == nullptr || base_[1] == nullptr ||
        base_[2] == nullptr || body_ == nullptr || tail_[0] == nullptr ||
        tail_[1] == nullptr || tail_[2] == nullptr || blink_ == nullptr ||
        happy_ == nullptr) {
        ESP_LOGW("PixelTheme", "no PSRAM for the pixel-theme buffers");
        FreeBuffers();
        return false;
    }

    DecodeAsset(kLz_body, body_, kRaw_body);
    DecodeAsset(kLz_tail0, tail_[0], kRaw_tail0);
    DecodeAsset(kLz_tail1, tail_[1], kRaw_tail1);
    DecodeAsset(kLz_tail2, tail_[2], kRaw_tail2);
    DecodeAsset(kLz_blink, blink_, kRaw_blink);
    DecodeAsset(kLz_happy, happy_, kRaw_happy);
    BuildBases();

    canvas_ = lv_canvas_create(parent);
    lv_obj_set_pos(canvas_, 1, 1);
    lv_obj_set_size(canvas_, kWidth, kHeight);
    lv_canvas_set_buffer(canvas_, frame_, kWidth, kHeight, LV_COLOR_FORMAT_RGB565);
    lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(canvas_, LV_OBJ_FLAG_HIDDEN);
    last_.valid = false;
    return true;
}

void PixelTheme::BlitCells(uint8_t* frame, const uint8_t* idx, int w, int h, int ox, int oy,
                           const uint16_t* pal) {
    if (frame == nullptr || idx == nullptr || pal == nullptr) {
        return;
    }
    uint16_t* out = reinterpret_cast<uint16_t*>(frame);
    for (int y = 0; y < h; ++y) {
        const int gy = oy + y;
        if (gy < 0 || gy >= pixel_theme_data::kGridH) {
            continue;
        }
        const uint8_t* row = idx + y * w;
        for (int x = 0; x < w; ++x) {
            const uint8_t v = row[x];
            if (v == pixel_theme_data::kTransparent) {
                continue;
            }
            const int gx = ox + x;
            if (gx < 0 || gx >= pixel_theme_data::kGridW) {
                continue;
            }
            const uint16_t c = pal[v];
            const int px = gx * 2;
            const int py = gy * 2;
            uint16_t* r0 = out + py * kWidth + px;
            uint16_t* r1 = r0 + kWidth;
            r0[0] = c;
            r0[1] = c;
            r1[0] = c;
            r1[1] = c;
        }
    }
}

void PixelTheme::PlotCell(uint8_t* frame, int gx, int gy, uint16_t color) {
    if (frame == nullptr || gx < 0 || gx >= pixel_theme_data::kGridW || gy < 0 ||
        gy >= pixel_theme_data::kGridH) {
        return;
    }
    uint16_t* out = reinterpret_cast<uint16_t*>(frame);
    const int px = gx * 2;
    const int py = gy * 2;
    uint16_t* r0 = out + py * kWidth + px;
    uint16_t* r1 = r0 + kWidth;
    r0[0] = color;
    r0[1] = color;
    r1[0] = color;
    r1[1] = color;
}

void PixelTheme::Compose(uint32_t now_ms, int dy, int glow, int tail, int eye, int star) {
    using namespace pixel_theme_data;
    (void)now_ms;
    memcpy(frame_, base_[glow], kFrameBytes);

    // Twinkling stars: a few get a bright plus sparkle that cycles over time.
    for (int i = 0; i < kTwinkleCount; ++i) {
        if (((i * 3 + star) & 3) != 0) {
            continue;
        }
        const int x = kTwinkleStars[i][0];
        const int y = kTwinkleStars[i][1];
        PlotCell(frame_, x, y, kStarBright);
        PlotCell(frame_, x - 1, y, kStarSoft);
        PlotCell(frame_, x + 1, y, kStarSoft);
        PlotCell(frame_, x, y - 1, kStarSoft);
        PlotCell(frame_, x, y + 1, kStarSoft);
    }

    const int oy = kCatY + dy;
    BlitCells(frame_, tail_[tail], kTailW, kTailH, kCatX, oy, kPal_tail0);
    BlitCells(frame_, body_, kCatW, kCatH, kCatX, oy, kPal_body);
    if (eye == 2) {
        BlitCells(frame_, happy_, kCatW, kCatH, kCatX, oy, kPal_happy);
    } else if (eye == 1) {
        BlitCells(frame_, blink_, kCatW, kCatH, kCatX, oy, kPal_blink);
    }
}

void PixelTheme::Tap() {
    hop_start_ = lv_tick_get();
    hop_active_ = true;
}

bool PixelTheme::Render(uint32_t now_ms, bool force) {
    if (!ready()) {
        return false;
    }
    int hop_idx = -1;
    if (hop_active_) {
        int32_t el = static_cast<int32_t>(now_ms - hop_start_);
        if (el < 0) {
            el = 0;
        }
        if (static_cast<uint32_t>(el) >= kHopMs) {
            hop_active_ = false;
        } else {
            hop_idx = static_cast<int>(static_cast<uint32_t>(el) / kHopStepMs);
            if (hop_idx > 5) {
                hop_idx = 5;
            }
        }
    }

    int dy = 0;
    int eye = 0;
    int tail = 1;
    if (hop_idx >= 0) {
        static const int8_t kHopOffs[6] = {0, -1, -2, -2, -1, 0};
        dy = kHopOffs[hop_idx];
        eye = 2;  // happy closed eyes during the hop
        tail = (hop_idx & 1) ? 2 : 0;
    } else if (mood_ == kMoodRest) {
        // Napping: eyes closed, tail still, no bobbing.
        eye = 1;
        tail = 1;
        dy = 0;
    } else {
        dy = ((now_ms / 1200) & 1) ? -1 : 0;
        static const uint8_t kTailSeq[4] = {1, 2, 1, 0};
        tail = kTailSeq[(now_ms / 650) & 3];
        if (((now_ms + 900) % 3800) < 200) {
            eye = 1;  // quick blink
        }
    }

    const int star = static_cast<int>((now_ms / 700) & 3);
    int glow = kGlowLow;
    if (mood_ == kMoodRest) {
        glow = kGlowMid;
    } else if (mood_ == kMoodFocus) {
        glow = kGlowHigh;
    } else {
        glow = ((now_ms / 2200) & 1) ? kGlowHigh : kGlowLow;
    }

    if (!force && last_.valid && last_.dy == dy && last_.glow == glow &&
        last_.tail == tail && last_.eye == eye && last_.star == star) {
        return false;
    }
    Compose(now_ms, dy, glow, tail, eye, star);
    last_.dy = static_cast<int16_t>(dy);
    last_.glow = static_cast<int16_t>(glow);
    last_.tail = static_cast<int16_t>(tail);
    last_.eye = static_cast<int16_t>(eye);
    last_.star = static_cast<int16_t>(star);
    last_.valid = true;
    return true;
}
