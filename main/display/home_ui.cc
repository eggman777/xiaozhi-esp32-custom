#include "home_ui.h"

#include "display.h"
#include "lvgl_theme.h"

#include <esp_log.h>

#include <time.h>

#define TAG "HomeUI"

namespace {

constexpr uint32_t kBgColor = 0x0B0F14;
constexpr uint32_t kTileColor = 0x1E2630;
constexpr uint32_t kTextColor = 0xFFFFFF;
constexpr uint32_t kSubtleColor = 0x9AA7B4;
constexpr uint32_t kHintColor = 0x3A4654;

lv_point_t g_swipe_start;
bool g_swipe_tracking = false;

void OnSwipePressed(lv_event_t* e) {
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        indev = lv_event_get_indev(e);
    }
    if (indev == nullptr) {
        return;
    }
    lv_indev_get_point(indev, &g_swipe_start);
    g_swipe_tracking = true;
}

void OnSwipeReleased(lv_event_t* e) {
    if (!g_swipe_tracking) {
        return;
    }
    g_swipe_tracking = false;

    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        indev = lv_event_get_indev(e);
    }
    if (indev == nullptr) {
        return;
    }

    lv_point_t p;
    lv_indev_get_point(indev, &p);
    const int dx = p.x - g_swipe_start.x;
    const int dy = p.y - g_swipe_start.y;
    if (dy <= -40 && dx > -80 && dx < 80) {
        HomeUI::GetInstance().ReturnHomeFromGesture();
    }
}

void OnSwipeCancel(lv_event_t*) {
    g_swipe_tracking = false;
}

lv_obj_t* CreateScreen() {
    lv_obj_t* screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_hex(kBgColor), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(screen, 0, 0);
    lv_obj_set_style_radius(screen, 0, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    return screen;
}

// Adds a transparent input layer that catches an upward swipe and a subtle
// bottom hint bar. Used on level-2 screens to return to the launcher.
void AddSwipeUpLayer(lv_obj_t* screen) {
    lv_obj_t* layer = lv_obj_create(screen);
    lv_obj_set_size(layer, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_opa(layer, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(layer, 0, 0);
    lv_obj_set_style_radius(layer, 0, 0);
    lv_obj_set_style_pad_all(layer, 0, 0);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(layer, OnSwipePressed, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(layer, OnSwipeReleased, LV_EVENT_RELEASED, nullptr);
    lv_obj_add_event_cb(layer, OnSwipeCancel, LV_EVENT_PRESS_LOST, nullptr);

    lv_obj_t* hint = lv_obj_create(layer);
    lv_obj_set_size(hint, 56, 4);
    lv_obj_set_style_radius(hint, 2, 0);
    lv_obj_set_style_bg_color(hint, lv_color_hex(kHintColor), 0);
    lv_obj_set_style_bg_opa(hint, LV_OPA_70, 0);
    lv_obj_set_style_border_width(hint, 0, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
    // lv_obj is clickable by default; make the hint non-clickable so swipes that
    // start on it fall through to the layer that owns the gesture callback.
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);
}

lv_obj_t* CreateTile(lv_obj_t* parent, const char* glyph, const char* label,
                     lv_event_cb_t callback, const lv_font_t* font) {
    lv_obj_t* tile = lv_obj_create(parent);
    lv_obj_set_size(tile, 96, 92);
    lv_obj_set_style_radius(tile, 20, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(kTileColor), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, callback, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* glyph_label = lv_label_create(tile);
    lv_label_set_text(glyph_label, glyph);
    lv_obj_set_style_text_color(glyph_label, lv_color_hex(kTextColor), 0);
    if (font != nullptr) {
        lv_obj_set_style_text_font(glyph_label, font, 0);
    }
    lv_obj_align(glyph_label, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t* text_label = lv_label_create(tile);
    lv_label_set_text(text_label, label);
    lv_obj_set_style_text_color(text_label, lv_color_hex(kSubtleColor), 0);
    if (font != nullptr) {
        lv_obj_set_style_text_font(text_label, font, 0);
    }
    lv_obj_align(text_label, LV_ALIGN_BOTTOM_MID, 0, -8);
    return tile;
}

}  // namespace

HomeUI& HomeUI::GetInstance() {
    static HomeUI instance;
    return instance;
}

void HomeUI::Init(Display* display) {
    if (initialized_ || display == nullptr) {
        return;
    }
    display_ = display;
    initialized_ = true;

    {
        DisplayLockGuard lock(display_);
        if (!lock) {
            ESP_LOGE(TAG, "Failed to lock display for HomeUI init");
            return;
        }
        Build();
    }

    esp_timer_create_args_t args = {};
    args.callback = OnClockTimer;
    args.arg = this;
    args.dispatch_method = ESP_TIMER_TASK;
    args.name = "home_clock";
    args.skip_unhandled_events = false;
    if (esp_timer_create(&args, &clock_timer_) == ESP_OK) {
        esp_timer_start_periodic(clock_timer_, 1000 * 1000);
    }
    ESP_LOGI(TAG, "HomeUI initialized");
}

void HomeUI::Build() {
    // Built after assets are applied, so the display fonts are stable.
    const lv_font_t* text_font = &lv_font_montserrat_14;

    // The xiaozhi chat UI was built on the currently active screen.
    ai_screen_ = lv_screen_active();
    if (ai_screen_ == nullptr) {
        return;
    }
    AddSwipeUpLayer(ai_screen_);

    // ---- Level 1: launcher ----
    launcher_screen_ = CreateScreen();
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(launcher_screen_, text_font, 0);
    }

    lv_obj_t* title = lv_label_create(launcher_screen_);
    lv_label_set_text(title, "Apps");
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(title, text_font, 0);
    }
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t* grid = lv_obj_create(launcher_screen_);
    lv_obj_set_size(grid, LV_HOR_RES - 24, LV_VER_RES - 52);
    lv_obj_align(grid, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(grid, 0, 0);
    lv_obj_set_style_pad_all(grid, 10, 0);
    lv_obj_set_style_pad_row(grid, 12, 0);
    lv_obj_set_style_pad_column(grid, 12, 0);
    lv_obj_remove_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);

    CreateTile(grid, "AI", "Assistant", OnAiClicked, text_font);
    CreateTile(grid, "Clk", "Clock", OnClockClicked, text_font);

    // ---- Level 2: clock ----
    clock_screen_ = CreateScreen();
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(clock_screen_, text_font, 0);
    }

    clock_time_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_time_, "--:--");
    lv_obj_set_style_text_color(clock_time_, lv_color_hex(kTextColor), 0);
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(clock_time_, text_font, 0);
    }
    lv_obj_align(clock_time_, LV_ALIGN_CENTER, 0, -18);

    clock_date_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_date_, "----/--/--");
    lv_obj_set_style_text_color(clock_date_, lv_color_hex(kSubtleColor), 0);
    if (text_font != nullptr) {
        lv_obj_set_style_text_font(clock_date_, text_font, 0);
    }
    lv_obj_align(clock_date_, LV_ALIGN_CENTER, 0, 16);

    AddSwipeUpLayer(clock_screen_);

    ShowLauncherLocked();
}

void HomeUI::ShowLauncher() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowLauncherLocked();
    }
}

void HomeUI::ShowAi() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowAiLocked();
    }
}

void HomeUI::ShowClock() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowClockLocked();
    }
}

void HomeUI::ShowLauncherLocked() {
    if (launcher_screen_ != nullptr) {
        lv_screen_load(launcher_screen_);
    }
}

void HomeUI::ShowAiLocked() {
    if (ai_screen_ != nullptr) {
        lv_screen_load(ai_screen_);
    }
}

void HomeUI::ShowClockLocked() {
    if (clock_screen_ != nullptr) {
        lv_screen_load(clock_screen_);
        UpdateClock();
    }
}

void HomeUI::UpdateClock() {
    if (clock_time_ == nullptr) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    char time_buf[16];
    strftime(time_buf, sizeof(time_buf), "%H:%M", &tm_now);
    lv_label_set_text(clock_time_, time_buf);

    if (clock_date_ != nullptr) {
        char date_buf[32];
        strftime(date_buf, sizeof(date_buf), "%Y-%m-%d %a", &tm_now);
        lv_label_set_text(clock_date_, date_buf);
    }
}

void HomeUI::SetReturnHomeCallback(std::function<void()> cb) {
    on_return_home_ = std::move(cb);
}

void HomeUI::ReturnHomeFromGesture() {
    if (on_return_home_) {
        on_return_home_();
    }
    ShowLauncherLocked();
}

void HomeUI::OnAiClicked(lv_event_t*) {
    HomeUI::GetInstance().ShowAiLocked();
}

void HomeUI::OnClockClicked(lv_event_t*) {
    HomeUI::GetInstance().ShowClockLocked();
}

void HomeUI::OnClockTimer(void* arg) {
    auto* self = static_cast<HomeUI*>(arg);
    if (self->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(self->display_);
    if (!lock) {
        return;
    }
    self->UpdateClock();
}
