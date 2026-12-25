#pragma once

#include <lvgl.h>

#include <cstdint>

// Built-in pixel theme channel: the approved "window-side cheese cat" scene,
// rendered from compact indexed assets (see pixel_theme_data.h) into a
// 214x120 RGB565 canvas. Handles ambient animation (breathing, blinking, tail
// swish, star twinkle, warm lamp glow), a focus/rest mood, and a tap hop.
class PixelTheme {
public:
    enum Mood : uint8_t {
        kMoodIdle = 0,
        kMoodFocus = 1,
        kMoodRest = 2,
    };

    static constexpr int kWidth = 214;  // stage interior (216x122 minus 1px rim)
    static constexpr int kHeight = 120;
    static constexpr int kFrameBytes = kWidth * kHeight * 2;

    PixelTheme() = default;
    ~PixelTheme();
    PixelTheme(const PixelTheme&) = delete;
    PixelTheme& operator=(const PixelTheme&) = delete;

    // Lazily allocates PSRAM buffers, decodes the assets and creates the canvas
    // as a child of `parent` at (1, 1), matching the stage interior geometry.
    bool Ensure(lv_obj_t* parent);
    bool ready() const { return canvas_ != nullptr && frame_ != nullptr; }
    lv_obj_t* canvas() const { return canvas_; }

    void SetMood(Mood mood) { mood_ = mood; }
    Mood mood() const { return mood_; }

    // Starts the hop/happy reaction triggered by tapping the stage.
    void Tap();

    // Composes the frame for `now_ms`. Returns true when the picture changed
    // (or `force`), so the caller only invalidates the canvas when needed.
    bool Render(uint32_t now_ms, bool force = false);

private:
    struct Sig {
        int16_t dy = 0;
        int16_t glow = 0;
        int16_t tail = 0;
        int16_t eye = 0;
        int16_t star = 0;
        bool valid = false;
    };

    uint8_t* Alloc(size_t bytes);
    void FreeBuffers();
    void BuildBases();
    void Compose(uint32_t now_ms, int dy, int glow, int tail, int eye, int star);
    static void DecodeAsset(const uint8_t* src, uint8_t* dst, int raw_len);
    static void BakeCorners(uint8_t* buf);
    static void BlitCells(uint8_t* frame, const uint8_t* idx, int w, int h, int ox, int oy,
                          const uint16_t* pal);
    static void PlotCell(uint8_t* frame, int gx, int gy, uint16_t color);

    lv_obj_t* canvas_ = nullptr;
    uint8_t* frame_ = nullptr;
    uint8_t* base_[3] = {nullptr, nullptr, nullptr};  // glow: rest / idle low / bright
    uint8_t* body_ = nullptr;
    uint8_t* tail_[3] = {nullptr, nullptr, nullptr};
    uint8_t* blink_ = nullptr;
    uint8_t* happy_ = nullptr;

    Mood mood_ = kMoodIdle;
    bool hop_active_ = false;
    uint32_t hop_start_ = 0;
    Sig last_;
};
