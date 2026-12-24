#include "stage_manager.h"

#include <cstring>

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
}

void StageManager::ApplyBubble(const char* text) {
    if (bubble_label_ == nullptr || text == nullptr) {
        return;
    }
    if (strcmp(shown_, text) == 0) {
        return;
    }
    strncpy(shown_, text, sizeof(shown_) - 1);
    shown_[sizeof(shown_) - 1] = '\0';
    lv_label_set_text(bubble_label_, shown_);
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
    strncpy(ev.text, text, kTextMax - 1);
    if (mood != nullptr) {
        strncpy(ev.mood, mood, sizeof(ev.mood) - 1);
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
    if (stage_ == nullptr) {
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
    if (stage_ == nullptr) {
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
    if (stage_ == nullptr) {
        return;
    }
    const uint32_t now = lv_tick_get();
    const bool same_combo = tap_count_ > 0 && (now - tap_last_ms_) <= kPokeComboWindowMs;
    tap_count_ = same_combo ? tap_count_ + 1 : 1;
    tap_last_ms_ = now;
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
