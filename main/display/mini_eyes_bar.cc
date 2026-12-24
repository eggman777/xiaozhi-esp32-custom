#include "mini_eyes_bar.h"

namespace {

constexpr int kBarH = 32;
// Eye height is 150 * scale = 25.5px inside the 32px strip, centred at y=16
// (y 3.25..28.75). With half=12.5 the pair spans x 100..140 on the 240px
// panel, leaving room for a 14px title on the left and a pill/button on the
// right.
constexpr float kEyeScale = 0.17f;
constexpr float kEyeHalf = 12.5f;
constexpr int kEyeCenterY = 16;

}  // namespace

void MiniEyesBar::Build(lv_obj_t* screen, uint32_t ink, uint32_t bg, uint32_t line_color)
{
    bar_ = lv_obj_create(screen);
    lv_obj_remove_style_all(bar_);
    lv_obj_set_size(bar_, LV_PCT(100), kBarH);
    lv_obj_set_pos(bar_, 0, 0);
    lv_obj_remove_flag(bar_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(bar_, LV_OBJ_FLAG_SCROLLABLE);

    EyeFace::Layout lay;
    lay.scale = kEyeScale;
    lay.half = kEyeHalf;
    lay.center_y = kEyeCenterY;
    lay.frame_ms = 33;  // 30 fps: enough for a 25px eye, half the timer wakeups
    eyes_.Create(bar_, lay);
    eyes_.SetColors(lv_color_hex(ink), lv_color_hex(bg));

    line_ = lv_obj_create(screen);
    lv_obj_remove_style_all(line_);
    lv_obj_set_size(line_, LV_PCT(100), 1);
    lv_obj_set_pos(line_, 0, kBarH - 1);
    lv_obj_set_style_bg_color(line_, lv_color_hex(line_color), 0);
    lv_obj_set_style_bg_opa(line_, LV_OPA_COVER, 0);
    lv_obj_remove_flag(line_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(line_, LV_OBJ_FLAG_SCROLLABLE);
}
