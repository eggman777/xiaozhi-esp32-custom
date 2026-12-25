#include "stage_manager.h"

#include <cstdio>
#include <cstring>

#include <esp_log.h>

// rec_ui_14: 14px Chinese font with the common-hanzi set (see CMakeLists.txt).
LV_FONT_DECLARE(rec_ui_14);

namespace {

// Warm cream palette shared with the clock face / desk dock (home_ui.cc).
constexpr uint32_t kStageFill = 0xFFF3E9;
constexpr uint32_t kStageRim = 0xF0D4BF;
constexpr uint32_t kEyeInk = 0x432A20;
constexpr uint32_t kBubbleFill = 0xFFFCF7;
constexpr uint32_t kBubbleRim = 0xF3D8C4;
constexpr uint32_t kBubbleInk = 0x432A20;

// EyeFace layout inside the 216x122 stage. Same pixel geometry as the
// full-screen assistant page (scale 0.72, half 48 on 240x240), so every mood -
// especially the slanted-lid angry face - reads identically on both screens.
constexpr float kStageEyeScale = 0.72f;
constexpr float kStageEyeHalf = 48.0f;
constexpr int kStageEyeCenterY = 58;
// Same combo as the assistant page (HomeUI::HandleAiTap): 1 tap happy,
// 2 taps confused, 3 taps angry within the combo window.
constexpr uint32_t kPokeReactMs = 3000;
constexpr uint32_t kPokeComboWindowMs = 1500;

// Bubble timing.
constexpr uint32_t kDefaultEventMs = 2600;
constexpr uint32_t kEventMoodMs = 1400;     // eye reaction on an event
constexpr uint32_t kPokeLineMs = 1600;
constexpr uint32_t kIdleRotateMs = 9000;    // one idle line every 9 s

// Desk AI chat mode: the bubble becomes a fixed-width strip as wide as the
// stage, so long replies scroll like the full-screen subtitle instead of
// pushing the pill past the screen edge. The lighter ink tells the user's own
// words apart from the assistant's reply.
constexpr int kAiBubbleW = 216;
constexpr int kAiBubbleH = 24;
// Text margins inside the pill while scrolling (border 1px + 9px breathing).
constexpr int kAiSideMargin = 10;
// Space between the two copies of the loop text, and the ticker timing.
constexpr int kAiScrollSpeed = 36;       // px per second
constexpr uint32_t kAiScrollStartMs = 900;
constexpr uint32_t kAiScrollLoopGapMs = 700;
const char* const kAiLoopGap = "        ";  // 8 spaces between the loop copies
constexpr uint32_t kAiUserInk = 0x8A5F48;
const char* const kAiListeningHint = "在听，你说～";

// Stage channel picker (long press on the stage).
constexpr uint32_t kBarFill = 0xFFFCF7;
constexpr uint32_t kBarRim = 0xF3D8C4;
constexpr uint32_t kBarOnFill = 0xE25F22;   // same accent as the dock / clock
constexpr uint32_t kBarInk = 0x432A20;
constexpr int kBarH = 30;
constexpr int kPillW = 54;
constexpr int kPillH = 22;
constexpr int kBarPad = 4;
constexpr int kBarGap = 4;
constexpr int kBarW = kPillW * StageManager::kChannelCount +
                      kBarGap * (StageManager::kChannelCount - 1) + kBarPad * 2;

// UTF-8 safe copy: if the text does not fit, cut on a character boundary so a
// half hanzi never reaches the label.
void CopyUtf8(char* dst, size_t cap, const char* src) {
    if (dst == nullptr || cap == 0) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) {
            --n;
        }
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

// Single-line text width in the bubble font (same measurement the label uses).
int MeasureTextW(const char* text) {
    lv_point_t size;
    lv_text_get_size(&size, text, &rec_ui_14, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return size.x;
}

// Idle lines (character voice, kept <= 10 hanzi so the pill stays compact).
// Every glyph is part of the rec_ui_14 subset.
const char* const kIdleLines[] = {
    "我在，先做点什么？",
    "要不要专注一会儿？",
    "记得喝口水哦～",
    "今天也要好好休息",
    "戳我试试看？",
    "慢慢来，不着急",
    "抬头看看远处吧",
    "陪着你呢～",
    "想起要做什么了吗？",
    "休息好了再出发",
};
constexpr int kIdleLineCount = static_cast<int>(sizeof(kIdleLines) / sizeof(kIdleLines[0]));

}  // namespace

void StageManager::Build(lv_obj_t* parent, int x, int y, int w, int h) {
    if (parent == nullptr) {
        return;
    }
    stage_ = lv_obj_create(parent);
    lv_obj_set_pos(stage_, x, y);
    lv_obj_set_size(stage_, w, h);
    lv_obj_set_style_radius(stage_, 16, 0);
    lv_obj_set_style_bg_color(stage_, lv_color_hex(kStageFill), 0);
    lv_obj_set_style_bg_opa(stage_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(stage_, 1, 0);
    lv_obj_set_style_border_color(stage_, lv_color_hex(kStageRim), 0);
    lv_obj_set_style_shadow_width(stage_, 0, 0);
    lv_obj_set_style_outline_width(stage_, 0, 0);
    lv_obj_set_style_pad_all(stage_, 0, 0);
    lv_obj_remove_flag(stage_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(stage_, LV_OBJ_FLAG_SCROLLABLE);

    // Reuse the exact widget the voice-assistant page shows: same shape,
    // blinking cadence, idle glances and emotion morphs. The eyelid colour
    // matches the stage fill so half-closed lids blend into the panel.
    EyeFace::Layout layout;
    layout.scale = kStageEyeScale;
    layout.half = kStageEyeHalf;
    layout.center_y = kStageEyeCenterY;
    layout.squash = 1.0f;
    eyes_.SetColors(lv_color_hex(kEyeInk), lv_color_hex(kStageFill));
    eyes_.Create(stage_, layout);

    // Bubble pill under the stage (the character's one-line voice).
    bubble_box_ = lv_obj_create(parent);
    lv_obj_set_size(bubble_box_, LV_SIZE_CONTENT, 24);
    lv_obj_set_style_radius(bubble_box_, 12, 0);
    lv_obj_set_style_bg_color(bubble_box_, lv_color_hex(kBubbleFill), 0);
    lv_obj_set_style_bg_opa(bubble_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bubble_box_, 1, 0);
    lv_obj_set_style_border_color(bubble_box_, lv_color_hex(kBubbleRim), 0);
    lv_obj_set_style_shadow_width(bubble_box_, 0, 0);
    lv_obj_set_style_outline_width(bubble_box_, 0, 0);
    lv_obj_set_style_pad_left(bubble_box_, 12, 0);
    lv_obj_set_style_pad_right(bubble_box_, 12, 0);
    lv_obj_set_style_pad_top(bubble_box_, 0, 0);
    lv_obj_set_style_pad_bottom(bubble_box_, 0, 0);
    lv_obj_set_style_pad_column(bubble_box_, 0, 0);
    lv_obj_set_flex_flow(bubble_box_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bubble_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_remove_flag(bubble_box_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(bubble_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(bubble_box_, LV_ALIGN_TOP_MID, 0, 157);

    bubble_label_ = lv_label_create(bubble_box_);
    lv_obj_set_style_text_font(bubble_label_, &rec_ui_14, 0);
    lv_obj_set_style_text_color(bubble_label_, lv_color_hex(kBubbleInk), 0);
    lv_obj_remove_flag(bubble_label_, LV_OBJ_FLAG_CLICKABLE);

    strncpy(shown_, kIdleLines[0], sizeof(shown_) - 1);
    lv_label_set_text(bubble_label_, shown_);
    idle_idx_ = 0;
    idle_last_ms_ = lv_tick_get();

    // 1 Hz bubble scheduler: advances idle lines, expires events and plays
    // queued ones, and falls back to the pomodoro status line. It does nothing
    // while another page covers the desk.
    timer_ = lv_timer_create(OnTick, 1000, this);

    // Channel picker overlay: a small pill bar in the lower part of the stage,
    // hidden until a long press on the stage. It sits above the eyes and the
    // (lazily created) pixel theme canvas.
    channel_bar_ = lv_obj_create(stage_);
    lv_obj_set_pos(channel_bar_, (w - kBarW) / 2, h - kBarH - 3);
    lv_obj_set_size(channel_bar_, kBarW, kBarH);
    lv_obj_set_style_radius(channel_bar_, kBarH / 2, 0);
    lv_obj_set_style_bg_color(channel_bar_, lv_color_hex(kBarFill), 0);
    lv_obj_set_style_bg_opa(channel_bar_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(channel_bar_, 1, 0);
    lv_obj_set_style_border_color(channel_bar_, lv_color_hex(kBarRim), 0);
    lv_obj_set_style_shadow_width(channel_bar_, 0, 0);
    lv_obj_set_style_outline_width(channel_bar_, 0, 0);
    lv_obj_set_style_pad_all(channel_bar_, 0, 0);
    lv_obj_remove_flag(channel_bar_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(channel_bar_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(channel_bar_, LV_OBJ_FLAG_HIDDEN);
    const char* names[kChannelCount] = {"眼睛", "主题"};
    for (int i = 0; i < kChannelCount; ++i) {
        lv_obj_t* pill = lv_obj_create(channel_bar_);
        lv_obj_set_pos(pill, kBarPad + i * (kPillW + kBarGap), kBarPad);
        lv_obj_set_size(pill, kPillW, kPillH);
        lv_obj_set_style_radius(pill, kPillH / 2, 0);
        lv_obj_set_style_border_width(pill, 0, 0);
        lv_obj_set_style_shadow_width(pill, 0, 0);
        lv_obj_set_style_outline_width(pill, 0, 0);
        lv_obj_set_style_pad_all(pill, 0, 0);
        lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t* lab = lv_label_create(pill);
        lv_label_set_text(lab, names[i]);
        lv_obj_set_style_text_font(lab, &rec_ui_14, 0);
        lv_obj_center(lab);
        channel_pill_[i] = pill;
        channel_label_[i] = lab;
    }
    UpdateChannelBar();
}

void StageManager::ApplyBubble(const char* text) {
    if (bubble_label_ == nullptr || text == nullptr) {
        return;
    }
    if (strcmp(shown_, text) == 0) {
        return;
    }
    CopyUtf8(shown_, sizeof(shown_), text);
    if (ai_mode_) {
        LayoutAiBubble();
    } else {
        lv_label_set_text(bubble_label_, shown_);
    }
    if (bubble_box_ == nullptr) {
        return;
    }
    if (shown_[0] == '\0') {
        lv_obj_add_flag(bubble_box_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(bubble_box_, LV_OBJ_FLAG_HIDDEN);
    }
}

void StageManager::SetBubble(const char* text) {
    if (text == nullptr) {
        return;
    }
    ApplyBubble(text);
}

void StageManager::Enqueue(const Pending& ev) {
    if (queue_count_ < kQueueMax) {
        queue_[queue_count_++] = ev;
        return;
    }
    // Full: drop the lowest-priority queued line, or this one if it is lower
    // than everything already waiting.
    int lowest = 0;
    for (int i = 1; i < kQueueMax; ++i) {
        if (queue_[i].priority < queue_[lowest].priority) {
            lowest = i;
        }
    }
    if (ev.priority >= queue_[lowest].priority) {
        queue_[lowest] = ev;
    }
}

void StageManager::StartEvent(const Pending& ev, uint32_t now) {
    active_ = ev;
    event_active_ = true;
    event_until_ms_ = now + active_.duration_ms;
    ApplyBubble(active_.text);
    if (active_.mood[0] != '\0') {
        eyes_.React(active_.mood, kEventMoodMs);
    }
}

void StageManager::Emit(uint8_t priority, const char* text, uint32_t duration_ms,
                        const char* mood) {
    if (stage_ == nullptr || text == nullptr || text[0] == '\0') {
        return;
    }
    Pending ev;
    ev.priority = priority;
    ev.duration_ms = (duration_ms == 0) ? kDefaultEventMs : duration_ms;
    CopyUtf8(ev.text, sizeof(ev.text), text);
    if (mood != nullptr) {
        strncpy(ev.mood, mood, sizeof(ev.mood) - 1);
    }

    // During a voice conversation the bubble belongs to the dialogue: hold app
    // events until the assistant leaves the stage, then they play in order.
    if (ai_mode_) {
        Enqueue(ev);
        return;
    }

    // While an app page covers the desk, hold the line until the desk returns
    // so the result is actually seen; OnTick/Tick starts it on show.
    if (lv_obj_get_screen(stage_) != lv_screen_active()) {
        Enqueue(ev);
        return;
    }

    const uint32_t now = lv_tick_get();
    if (event_active_ && static_cast<int32_t>(event_until_ms_ - now) <= 0) {
        event_active_ = false;
    }
    if (!event_active_ || priority >= active_.priority) {
        StartEvent(ev, now);
    } else {
        Enqueue(ev);
    }
}

void StageManager::SetStatusLine(const char* text) {
    if (text == nullptr) {
        text = "";
    }
    if (strcmp(status_line_, text) == 0) {
        return;
    }
    strncpy(status_line_, text, sizeof(status_line_) - 1);
    status_line_[sizeof(status_line_) - 1] = '\0';
    UpdateThemeMood();
    if (stage_ == nullptr || ai_mode_) {
        return;
    }
    if (lv_obj_get_screen(stage_) != lv_screen_active()) {
        return;
    }
    const uint32_t now = lv_tick_get();
    if (event_active_ && static_cast<int32_t>(event_until_ms_ - now) > 0) {
        return;  // an event owns the bubble right now; Tick restores the status
    }
    event_active_ = false;
    if (status_line_[0] != '\0') {
        ApplyBubble(status_line_);
    } else {
        idle_last_ms_ = now;
        ApplyBubble(kIdleLines[idle_idx_]);
    }
}

void StageManager::Tick() {
    if (stage_ == nullptr || ai_mode_) {
        return;
    }
    // Hidden desk (an app page is showing): freeze the bubble, so queued
    // result lines do not expire unseen.
    if (lv_obj_get_screen(stage_) != lv_screen_active()) {
        return;
    }
    const uint32_t now = lv_tick_get();

    if (event_active_) {
        if (static_cast<int32_t>(event_until_ms_ - now) > 0) {
            return;
        }
        event_active_ = false;
        idle_last_ms_ = now;
    }
    if (queue_count_ > 0) {
        // Play the highest-priority queued event (earliest on ties).
        int best = 0;
        for (int i = 1; i < queue_count_; ++i) {
            if (queue_[i].priority > queue_[best].priority) {
                best = i;
            }
        }
        Pending next = queue_[best];
        for (int i = best; i + 1 < queue_count_; ++i) {
            queue_[i] = queue_[i + 1];
        }
        --queue_count_;
        StartEvent(next, now);
        return;
    }

    if (status_line_[0] != '\0') {
        ApplyBubble(status_line_);
        return;
    }
    if (now - idle_last_ms_ >= kIdleRotateMs) {
        idle_idx_ = (idle_idx_ + 1) % kIdleLineCount;
        idle_last_ms_ = now;
    }
    ApplyBubble(kIdleLines[idle_idx_]);
}

void StageManager::OnTick(lv_timer_t* timer) {
    if (timer == nullptr) {
        return;
    }
    auto* self = static_cast<StageManager*>(lv_timer_get_user_data(timer));
    if (self != nullptr) {
        self->Tick();
    }
}

void StageManager::Poke() {
    if (stage_ == nullptr || ai_mode_) {
        return;
    }
    const uint32_t now = lv_tick_get();
    const bool same_combo = tap_count_ > 0 && (now - tap_last_ms_) <= kPokeComboWindowMs;
    tap_count_ = same_combo ? tap_count_ + 1 : 1;
    tap_last_ms_ = now;
    if (channel_ == kChannelTheme && theme_.ready()) {
        // Pixel pet reaction: hop + happy eyes, with pet lines on the combo.
        const char* line = "今天也要加油呀！";
        if (tap_count_ >= 3) {
            tap_count_ = 0;
            tap_last_ms_ = 0;
            line = "别戳啦！";
        } else if (tap_count_ == 2) {
            line = "好舒服～";
        }
        theme_.Tap();
        if (theme_.Render(lv_tick_get(), true)) {
            lv_obj_invalidate(theme_.canvas());
        }
        Emit(kPriNormal, line, kPokeLineMs + 200);
        return;
    }
    const char* mood = "happy";
    const char* line = "嘿嘿～";
    if (tap_count_ >= 3) {
        tap_count_ = 0;
        tap_last_ms_ = 0;
        mood = "angry";
        line = "别戳啦！";
    } else if (tap_count_ == 2) {
        mood = "confused";
        line = "在呢，怎么啦？";
    }
    eyes_.React(mood, kPokeReactMs);
    Emit(kPriNormal, line, kPokeLineMs);
}

void StageManager::StopAiScroll() {
    if (bubble_label_ != nullptr) {
        lv_anim_delete(bubble_label_, OnAiScroll);
    }
}

// Only horizontal offset is animated: the label never moves vertically, and
// the pill clips whatever leaves its bounds. Long lines are drawn twice with
// a gap; once copy 2 reaches the start position the loop restarts seamlessly.
void StageManager::OnAiScroll(void* var, int32_t value) {
    lv_obj_set_x(static_cast<lv_obj_t*>(var), value);
}

void StageManager::LayoutAiBubble() {
    if (bubble_box_ == nullptr || bubble_label_ == nullptr) {
        return;
    }
    StopAiScroll();
    if (!ai_mode_) {
        return;
    }

    // Flatten line breaks: the strip is strictly one text line high.
    char single[kTextMax];
    CopyUtf8(single, sizeof(single), shown_);
    for (char* p = single; *p != '\0'; ++p) {
        if (*p == '\n' || *p == '\r') {
            *p = ' ';
        }
    }

    const int inner_w = kAiBubbleW - 2;   // 1px border on each side
    const int inner_h = kAiBubbleH - 2;
    const int line_h = lv_font_get_line_height(&rec_ui_14);
    const int y = (inner_h > line_h) ? (inner_h - line_h) / 2 : 0;
    const int text_w = MeasureTextW(single);
    const int usable = inner_w - 2 * kAiSideMargin;

    lv_obj_set_style_text_align(bubble_label_, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_width(bubble_label_, LV_SIZE_CONTENT);

    if (text_w <= usable) {
        lv_label_set_text(bubble_label_, single);
        lv_obj_set_pos(bubble_label_, (inner_w - text_w) / 2, y);
        return;
    }

    char loop_text[2 * kTextMax + 16];
    snprintf(loop_text, sizeof(loop_text), "%s%s%s", single, kAiLoopGap, single);
    const int gap_w = MeasureTextW(kAiLoopGap);
    lv_label_set_text(bubble_label_, loop_text);
    lv_obj_set_pos(bubble_label_, kAiSideMargin, y);

    const int travel = text_w + gap_w;
    lv_anim_init(&ai_scroll_);
    lv_anim_set_var(&ai_scroll_, bubble_label_);
    lv_anim_set_exec_cb(&ai_scroll_, OnAiScroll);
    lv_anim_set_values(&ai_scroll_, kAiSideMargin, kAiSideMargin - travel);
    lv_anim_set_duration(&ai_scroll_, static_cast<uint32_t>(travel * 1000 / kAiScrollSpeed));
    lv_anim_set_delay(&ai_scroll_, kAiScrollStartMs);
    lv_anim_set_repeat_count(&ai_scroll_, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&ai_scroll_, kAiScrollLoopGapMs);
    lv_anim_start(&ai_scroll_);
}

void StageManager::ApplyAiBubbleStyle(bool on) {
    if (bubble_box_ == nullptr || bubble_label_ == nullptr) {
        return;
    }
    StopAiScroll();
    if (on) {
        // Fixed 216x24 strip. No flex layout: the label is positioned by hand
        // so only the horizontal offset is ever touched (LVGL's own label
        // scroll also has a vertical branch that pushed long text out of the
        // pill). Anything wider than the pill is clipped by its bounds.
        lv_obj_set_width(bubble_box_, kAiBubbleW);
        lv_obj_set_height(bubble_box_, kAiBubbleH);
        lv_obj_set_style_pad_left(bubble_box_, 0, 0);
        lv_obj_set_style_pad_right(bubble_box_, 0, 0);
        lv_obj_set_style_clip_corner(bubble_box_, true, 0);
        lv_obj_set_layout(bubble_box_, LV_LAYOUT_NONE);
        lv_label_set_long_mode(bubble_label_, LV_LABEL_LONG_CLIP);
        lv_obj_set_width(bubble_label_, LV_SIZE_CONTENT);
        lv_obj_remove_flag(bubble_box_, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    } else {
        // Restore the compact auto-width pill (flex centred).
        lv_obj_set_width(bubble_box_, LV_SIZE_CONTENT);
        lv_obj_set_height(bubble_box_, 24);
        lv_obj_set_style_pad_left(bubble_box_, 12, 0);
        lv_obj_set_style_pad_right(bubble_box_, 12, 0);
        lv_obj_set_style_clip_corner(bubble_box_, false, 0);
        lv_obj_set_flex_flow(bubble_box_, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(bubble_box_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_label_set_long_mode(bubble_label_, LV_LABEL_LONG_WRAP);
        lv_obj_set_width(bubble_label_, LV_SIZE_CONTENT);
        lv_obj_set_style_text_color(bubble_label_, lv_color_hex(kBubbleInk), 0);
        lv_label_set_text(bubble_label_, shown_);
        lv_obj_set_x(bubble_label_, 0);
        lv_obj_set_y(bubble_label_, 0);
    }
}

void StageManager::SetAiMode(bool on) {
    if (stage_ == nullptr || ai_mode_ == on) {
        return;
    }
    ai_mode_ = on;
    if (on) {
        // The dialogue owns the stage: drop a pending app line, freeze the
        // idle rotation / status line and bring the eyes back (even if the
        // theme channel was showing) until the conversation ends.
        event_active_ = false;
        queue_count_ = 0;
        ShowChannelBar(false);
        ApplyAiBubbleStyle(true);
        ApplyChannelVisuals();
        ApplyBubble(kAiListeningHint);
    } else {
        event_active_ = false;
        idle_last_ms_ = lv_tick_get();
        ApplyAiBubbleStyle(false);
        ApplyChannelVisuals();
    }
}

void StageManager::AiMessage(const char* role, const char* text) {
    if (!ai_mode_ || bubble_label_ == nullptr) {
        return;
    }
    if (text == nullptr || text[0] == '\0') {
        lv_obj_set_style_text_color(bubble_label_, lv_color_hex(kBubbleInk), 0);
        ApplyBubble(kAiListeningHint);
        return;
    }
    const bool from_user = (role != nullptr && strcmp(role, "user") == 0);
    lv_obj_set_style_text_color(bubble_label_,
                                lv_color_hex(from_user ? kAiUserInk : kBubbleInk), 0);
    ApplyBubble(text);
}

void StageManager::AiEmotion(const char* emotion) {
    if (!ai_mode_ || emotion == nullptr) {
        return;
    }
    eyes_.SetEmotion(emotion);
}

// ---- stage channels: eyes / pixel theme ------------------------------------

void StageManager::SetChannel(uint8_t channel) {
    if (stage_ == nullptr) {
        return;
    }
    if (channel >= kChannelCount) {
        channel = kChannelEyes;
    }
    channel_ = channel;
    UpdateChannelBar();
    ApplyChannelVisuals();
}

void StageManager::EnsureTheme() {
    if (stage_ == nullptr) {
        return;
    }
    if (!theme_.ready()) {
        if (!theme_.Ensure(stage_)) {
            return;
        }
        if (channel_bar_ != nullptr) {
            lv_obj_move_foreground(channel_bar_);
        }
    }
    if (theme_timer_ == nullptr) {
        theme_timer_ = lv_timer_create(OnThemeTick, 100, this);
    }
}

void StageManager::UpdateThemeMood() {
    PixelTheme::Mood mood = PixelTheme::kMoodIdle;
    if (status_line_[0] != '\0') {
        if (strstr(status_line_, "专注") != nullptr) {
            mood = PixelTheme::kMoodFocus;
        } else if (strstr(status_line_, "休息") != nullptr) {
            mood = PixelTheme::kMoodRest;
        }
    }
    theme_.SetMood(mood);
}

void StageManager::OnThemeTick(lv_timer_t* timer) {
    if (timer == nullptr) {
        return;
    }
    auto* self = static_cast<StageManager*>(lv_timer_get_user_data(timer));
    if (self == nullptr || self->stage_ == nullptr) {
        return;
    }
    if (self->channel_ != kChannelTheme || self->ai_mode_) {
        return;
    }
    if (lv_obj_get_screen(self->stage_) != lv_screen_active()) {
        return;
    }
    if (self->theme_.Render(lv_tick_get(), false)) {
        lv_obj_invalidate(self->theme_.canvas());
    }
}

void StageManager::ApplyChannelVisuals() {
    if (stage_ == nullptr) {
        return;
    }
    const bool want_theme = (channel_ == kChannelTheme) && !ai_mode_;
    if (want_theme) {
        EnsureTheme();
    }
    const bool theme_on = want_theme && theme_.ready();
    if (eyes_.obj() != nullptr) {
        if (theme_on) {
            lv_obj_add_flag(eyes_.obj(), LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(eyes_.obj(), LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (theme_.canvas() != nullptr) {
        if (theme_on) {
            lv_obj_remove_flag(theme_.canvas(), LV_OBJ_FLAG_HIDDEN);
            UpdateThemeMood();
            if (theme_.Render(lv_tick_get(), true)) {
                lv_obj_invalidate(theme_.canvas());
            }
        } else {
            lv_obj_add_flag(theme_.canvas(), LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void StageManager::UpdateChannelBar() {
    for (int i = 0; i < kChannelCount; ++i) {
        if (channel_pill_[i] == nullptr) {
            continue;
        }
        const bool on = (i == channel_);
        lv_obj_set_style_bg_color(channel_pill_[i], lv_color_hex(on ? kBarOnFill : kBarFill), 0);
        lv_obj_set_style_bg_opa(channel_pill_[i], on ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(channel_label_[i], lv_color_hex(on ? kBarFill : kBarInk), 0);
    }
}

void StageManager::ShowChannelBar(bool on) {
    if (channel_bar_ == nullptr) {
        return;
    }
    if (on) {
        UpdateChannelBar();
        lv_obj_remove_flag(channel_bar_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(channel_bar_);
    } else {
        lv_obj_add_flag(channel_bar_, LV_OBJ_FLAG_HIDDEN);
    }
}

bool StageManager::channel_bar_visible() const {
    return channel_bar_ != nullptr && !lv_obj_has_flag(channel_bar_, LV_OBJ_FLAG_HIDDEN);
}

int StageManager::ChannelBarHit(int x, int y) const {
    if (!channel_bar_visible()) {
        return -1;
    }
    for (int i = 0; i < kChannelCount; ++i) {
        if (channel_pill_[i] == nullptr) {
            continue;
        }
        lv_area_t a;
        lv_obj_get_coords(channel_pill_[i], &a);
        if (x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) {
            return i;
        }
    }
    return -1;
}
