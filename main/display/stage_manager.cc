#include "stage_manager.h"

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
    lv_label_set_text(bubble_label_, "我在，先做点什么？");
    lv_obj_set_style_text_font(bubble_label_, &rec_ui_14, 0);
    lv_obj_set_style_text_color(bubble_label_, lv_color_hex(kBubbleInk), 0);
    lv_obj_remove_flag(bubble_label_, LV_OBJ_FLAG_CLICKABLE);
}

void StageManager::SetBubble(const char* text) {
    if (bubble_label_ == nullptr || text == nullptr) {
        return;
    }
    lv_label_set_text(bubble_label_, text);
    if (bubble_box_ == nullptr) {
        return;
    }
    if (text[0] == '\0') {
        lv_obj_add_flag(bubble_box_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(bubble_box_, LV_OBJ_FLAG_HIDDEN);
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
    if (tap_count_ >= 3) {
        tap_count_ = 0;
        tap_last_ms_ = 0;
        mood = "angry";
    } else if (tap_count_ == 2) {
        mood = "confused";
    }
    eyes_.React(mood, kPokeReactMs);
}
