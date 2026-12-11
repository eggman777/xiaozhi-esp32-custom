#include "home_ui.h"

#include "display.h"
#include "lvgl_theme.h"
#include "settings.h"

#include <material_symbols.h>

#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <time.h>

#define TAG "HomeUI"

// Board fonts are generated for this target (see main/CMakeLists.txt).
LV_FONT_DECLARE(font_noto_sans_basic_20_4);
LV_FONT_DECLARE(font_noto_sans_basic_30_4);
LV_FONT_DECLARE(font_material_symbols_20_4);
// Custom Chinese UI font generated into the project (see main/assets/fonts).
// 12px keeps Chinese labels compact on the 240x240 screen; large digits use
// the board's noto font instead.
LV_FONT_DECLARE(pomo_ui_12);

namespace {

// Light palette: soft gray-white background, white cards, dark text.
constexpr uint32_t kBgColor = 0xF4F6FA;
constexpr uint32_t kCardColor = 0xFFFFFF;
constexpr uint32_t kCardBorderColor = 0xE2E8F0;
constexpr uint32_t kAccentBlue = 0x3B82F6;
constexpr uint32_t kAccentPurple = 0x8B5CF6;
constexpr uint32_t kAccentRed = 0xEF4444;    // pomodoro / focus
constexpr uint32_t kAccentGreen = 0x10B981;  // break phases
constexpr uint32_t kTextColor = 0x1E293B;
constexpr uint32_t kSubtleColor = 0x64748B;
// Keep the original hint color for the untouched AI screen.
constexpr uint32_t kHintColor = 0x3A4654;
constexpr uint32_t kHintColorLight = 0x94A3B8;
constexpr uint32_t kRingColor = 0xE2E8F0;

// Logical actions dispatched by the global input router.
enum InputAction {
    kActNone = 0,
    kActPomoSettings,
    kActPomoToggle,
    kActPomoReset,
    kActPomoSkip,
    kActPomoDone,
    kActPomoStep,  // data = field * 2 + (plus ? 1 : 0)
};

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

// Draws only the subtle bottom hint bar. Swipe handling is done globally at
// the indev layer (see HomeUI::OnGlobalInput) so it works even on the busy AI
// chat screen where child widgets swallow object-level events.
void AddSwipeUpLayer(lv_obj_t* screen, uint32_t hint_color = kHintColor) {
    lv_obj_t* hint = lv_obj_create(screen);
    lv_obj_set_size(hint, 56, 4);
    lv_obj_set_style_radius(hint, 2, 0);
    lv_obj_set_style_bg_color(hint, lv_color_hex(hint_color), 0);
    lv_obj_set_style_bg_opa(hint, LV_OPA_70, 0);
    lv_obj_set_style_border_width(hint, 0, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);
}

// A single launcher card: colored icon badge on the left, title + subtitle.
lv_obj_t* CreateCard(lv_obj_t* parent, const char* icon, uint32_t badge_color,
                     const char* title, const char* subtitle,
                     lv_event_cb_t callback, const lv_font_t* title_font,
                     const lv_font_t* subtitle_font, const lv_font_t* icon_font) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_set_size(card, 208, 48);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(kCardColor), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(kCardBorderColor), 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, callback, LV_EVENT_CLICKED, nullptr);

    lv_obj_t* badge = lv_obj_create(card);
    lv_obj_set_size(badge, 34, 34);
    lv_obj_set_style_radius(badge, 17, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(badge_color), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);
    lv_obj_align(badge, LV_ALIGN_LEFT_MID, 9, 0);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* icon_label = lv_label_create(badge);
    lv_label_set_text(icon_label, icon);
    lv_obj_set_style_text_font(icon_label, icon_font, 0);
    lv_obj_set_style_text_color(icon_label, lv_color_hex(kTextColor), 0);
    lv_obj_center(icon_label);
    lv_obj_remove_flag(icon_label, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title_label = lv_label_create(card);
    lv_label_set_text(title_label, title);
    lv_obj_set_style_text_font(title_label, title_font, 0);
    lv_obj_set_style_text_color(title_label, lv_color_hex(kTextColor), 0);
    lv_obj_align(title_label, LV_ALIGN_TOP_LEFT, 54, 5);
    lv_obj_remove_flag(title_label, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* subtitle_label = lv_label_create(card);
    lv_label_set_text(subtitle_label, subtitle);
    lv_obj_set_style_text_font(subtitle_label, subtitle_font, 0);
    lv_obj_set_style_text_color(subtitle_label, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(subtitle_label, LV_ALIGN_BOTTOM_LEFT, 54, -5);
    lv_obj_remove_flag(subtitle_label, LV_OBJ_FLAG_CLICKABLE);
    return card;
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

    LoadDurations();

    {
        DisplayLockGuard lock(display_);
        if (!lock) {
            ESP_LOGE(TAG, "Failed to lock display for HomeUI init");
            return;
        }
        Build();
    }

    // Attach a global touch router to every pointer input device. indev-layer
    // events fire for ALL touches regardless of which object was hit, so swipe
    // detection and button hit-testing are fully independent of LVGL hit-testing.
    lv_indev_t* indev = nullptr;
    while ((indev = lv_indev_get_next(indev)) != nullptr) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, OnGlobalInput, LV_EVENT_PRESSED, nullptr);
            lv_indev_add_event_cb(indev, OnGlobalInput, LV_EVENT_RELEASED, nullptr);
            ESP_LOGI(TAG, "Global touch router attached to pointer indev");
        }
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

    esp_timer_create_args_t pomo_args = {};
    pomo_args.callback = OnPomoTimer;
    pomo_args.arg = this;
    pomo_args.dispatch_method = ESP_TIMER_TASK;
    pomo_args.name = "home_pomodoro";
    pomo_args.skip_unhandled_events = false;
    if (esp_timer_create(&pomo_args, &pomo_timer_) == ESP_OK) {
        esp_timer_start_periodic(pomo_timer_, 1000 * 1000);
    }
    ESP_LOGI(TAG, "HomeUI initialized");
}

void HomeUI::Build() {
    // Built after assets are applied, so the display fonts are stable.
    const lv_font_t* title_font = &font_noto_sans_basic_20_4;
    const lv_font_t* hero_font = &font_noto_sans_basic_30_4;
    const lv_font_t* icon_font = &font_material_symbols_20_4;
    const lv_font_t* subtitle_font = &lv_font_montserrat_14;

    // The xiaozhi chat UI was built on the currently active screen.
    ai_screen_ = lv_screen_active();
    if (ai_screen_ == nullptr) {
        return;
    }
    AddSwipeUpLayer(ai_screen_);

    // ---- Level 1: launcher ----
    launcher_screen_ = CreateScreen();
    lv_obj_set_style_text_font(launcher_screen_, title_font, 0);

    lv_obj_t* title = lv_label_create(launcher_screen_);
    lv_label_set_text(title, "XueWei");
    lv_obj_set_style_text_font(title, hero_font, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 20, 16);

    lv_obj_t* subtitle = lv_label_create(launcher_screen_);
    lv_label_set_text(subtitle, "Choose an app");
    lv_obj_set_style_text_font(subtitle, subtitle_font, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_LEFT, 21, 54);

    lv_obj_t* badge = lv_obj_create(launcher_screen_);
    lv_obj_set_size(badge, 40, 40);
    lv_obj_set_style_radius(badge, 20, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(kAccentBlue), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(badge, 0, 0);
    lv_obj_set_style_pad_all(badge, 0, 0);
    lv_obj_align(badge, LV_ALIGN_TOP_RIGHT, -20, 18);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* badge_icon = lv_label_create(badge);
    lv_label_set_text(badge_icon, MATERIAL_SYMBOLS_ROBOT_2);
    lv_obj_set_style_text_font(badge_icon, icon_font, 0);
    lv_obj_set_style_text_color(badge_icon, lv_color_hex(kTextColor), 0);
    lv_obj_center(badge_icon);
    lv_obj_remove_flag(badge_icon, LV_OBJ_FLAG_CLICKABLE);

    // Cards are centered horizontally; CreateCard places them at (0,0), so align here.
    // Compressed to 48px height so three cards fit the 240px screen.
    lv_obj_t* ai_card = CreateCard(launcher_screen_, MATERIAL_SYMBOLS_CHAT_BUBBLE,
                                   kAccentBlue, "Assistant", "Voice chat",
                                   OnAiClicked, title_font, subtitle_font, icon_font);
    lv_obj_align(ai_card, LV_ALIGN_TOP_MID, 0, 84);

    lv_obj_t* clock_card = CreateCard(launcher_screen_, MATERIAL_SYMBOLS_SCHEDULE,
                                      kAccentPurple, "Clock", "Time and date",
                                      OnClockClicked, title_font, subtitle_font,
                                      icon_font);
    lv_obj_align(clock_card, LV_ALIGN_TOP_MID, 0, 140);

    lv_obj_t* pomo_card = CreateCard(launcher_screen_, MATERIAL_SYMBOLS_ALARM,
                                     kAccentRed, "Pomodoro", "Focus timer",
                                     OnPomoClicked, title_font, subtitle_font, icon_font);
    lv_obj_align(pomo_card, LV_ALIGN_TOP_MID, 0, 196);

    // ---- Level 2: clock ----
    clock_screen_ = CreateScreen();
    lv_obj_set_style_text_font(clock_screen_, title_font, 0);

    lv_obj_t* clock_title = lv_label_create(clock_screen_);
    lv_label_set_text(clock_title, "Clock");
    lv_obj_set_style_text_font(clock_title, title_font, 0);
    lv_obj_set_style_text_color(clock_title, lv_color_hex(kTextColor), 0);
    lv_obj_align(clock_title, LV_ALIGN_TOP_LEFT, 20, 18);

    lv_obj_t* clock_badge = lv_obj_create(clock_screen_);
    lv_obj_set_size(clock_badge, 36, 36);
    lv_obj_set_style_radius(clock_badge, 18, 0);
    lv_obj_set_style_bg_color(clock_badge, lv_color_hex(kAccentPurple), 0);
    lv_obj_set_style_bg_opa(clock_badge, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(clock_badge, 0, 0);
    lv_obj_set_style_pad_all(clock_badge, 0, 0);
    lv_obj_align(clock_badge, LV_ALIGN_TOP_RIGHT, -20, 18);
    lv_obj_remove_flag(clock_badge, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(clock_badge, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* clock_badge_icon = lv_label_create(clock_badge);
    lv_label_set_text(clock_badge_icon, MATERIAL_SYMBOLS_ALARM);
    lv_obj_set_style_text_font(clock_badge_icon, icon_font, 0);
    lv_obj_set_style_text_color(clock_badge_icon, lv_color_hex(kTextColor), 0);
    lv_obj_center(clock_badge_icon);
    lv_obj_remove_flag(clock_badge_icon, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* ring = lv_obj_create(clock_screen_);
    lv_obj_set_size(ring, 176, 176);
    lv_obj_set_style_radius(ring, 88, 0);
    lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(ring, 2, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(kRingColor), 0);
    lv_obj_set_style_pad_all(ring, 0, 0);
    lv_obj_center(ring);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);

    clock_time_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_time_, "--:--");
    lv_obj_set_style_text_font(clock_time_, hero_font, 0);
    lv_obj_set_style_text_color(clock_time_, lv_color_hex(kTextColor), 0);
    lv_obj_align(clock_time_, LV_ALIGN_CENTER, 0, -14);

    clock_date_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_date_, "----/--/--");
    lv_obj_set_style_text_font(clock_date_, title_font, 0);
    lv_obj_set_style_text_color(clock_date_, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(clock_date_, LV_ALIGN_CENTER, 0, 28);

    AddSwipeUpLayer(clock_screen_, kHintColorLight);

    BuildPomodoro();
    BuildPomoSettings();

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

void HomeUI::ShowPomodoro() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowPomodoroLocked();
    }
}

bool HomeUI::IsPomodoroActive() const {
    return pomo_running_;
}

void HomeUI::SetChimeCallback(std::function<void()> cb) {
    on_chime_ = std::move(cb);
}

void HomeUI::SetWakeCallback(std::function<void()> cb) {
    on_wake_ = std::move(cb);
}

void HomeUI::ShowLauncherLocked() {
    active_page_ = Page::kLauncher;
    if (launcher_screen_ != nullptr) {
        lv_screen_load(launcher_screen_);
    }
}

void HomeUI::ShowAiLocked() {
    active_page_ = Page::kAi;
    if (ai_screen_ != nullptr) {
        lv_screen_load(ai_screen_);
    }
}

void HomeUI::ShowClockLocked() {
    active_page_ = Page::kClock;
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

void HomeUI::OnGlobalInput(lv_event_t* e) {
    lv_event_code_t code = lv_event_get_code(e);
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) indev = lv_event_get_indev(e);
    if (indev == nullptr) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    HomeUI& self = GetInstance();
    if (code == LV_EVENT_PRESSED) {
        self.HandleGlobalPress(p.x, p.y);
    } else if (code == LV_EVENT_RELEASED) {
        self.HandleGlobalRelease(p.x, p.y);
    }
}

void HomeUI::HandleGlobalPress(int x, int y) {
    touch_down_x_ = x;
    touch_down_y_ = y;
    touch_down_valid_ = true;
}

void HomeUI::HandleGlobalRelease(int x, int y) {
    if (!touch_down_valid_) return;
    touch_down_valid_ = false;

    // Swipe-to-return works on every level-2 page, including the AI chat
    // screen whose child widgets swallow object-level events.
    if (active_page_ != Page::kLauncher) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dy <= -40 && dx > -80 && dx < 80) {
            ReturnHomeFromGesture();
            return;
        }
    }

    // Button clicks resolved by absolute coordinates, independent of LVGL
    // object hit-testing. Only hotspots belonging to the visible page count.
    // Each hotspot may enlarge its invisible hit area via expand_x/expand_y;
    // if expanded areas overlap, pick the hotspot whose centre is nearest so
    // adjacent buttons still behave predictably.
    int best = -1;
    int64_t best_dist = 0;
    for (int i = 0; i < hotspot_count_; ++i) {
        Hotspot& h = hotspots_[i];
        if (h.page != active_page_ || h.obj == nullptr) continue;
        lv_area_t area;
        lv_obj_get_coords(h.obj, &area);
        area.x1 -= h.expand_x;
        area.x2 += h.expand_x;
        area.y1 -= h.expand_y;
        area.y2 += h.expand_y;
        if (x >= area.x1 && x <= area.x2 && y >= area.y1 && y <= area.y2) {
            int cx = (area.x1 + area.x2) / 2;
            int cy = (area.y1 + area.y2) / 2;
            int64_t dist = static_cast<int64_t>(x - cx) * (x - cx) +
                           static_cast<int64_t>(y - cy) * (y - cy);
            if (best < 0 || dist < best_dist) {
                best = i;
                best_dist = dist;
            }
        }
    }
    if (best >= 0) {
        DispatchHotspot(hotspots_[best].action, hotspots_[best].data);
    }
}

void HomeUI::RegisterHotspot(lv_obj_t* obj, int action, Page page, int data,
                             int expand_x, int expand_y) {
    if (hotspot_count_ >= kMaxHotspots) return;
    hotspots_[hotspot_count_].obj = obj;
    hotspots_[hotspot_count_].action = action;
    hotspots_[hotspot_count_].data = data;
    hotspots_[hotspot_count_].page = page;
    hotspots_[hotspot_count_].expand_x = expand_x;
    hotspots_[hotspot_count_].expand_y = expand_y;
    ++hotspot_count_;
}

void HomeUI::DispatchHotspot(int action, int data) {
    switch (action) {
        case kActPomoSettings:
            ShowPomoSettingsLocked();
            break;
        case kActPomoToggle:
            if (pomo_phase_state_ == Phase::kIdle) {
                StartPomodoro();
            } else if (pomo_running_) {
                PausePomodoro();
            } else {
                ResumePomodoro();
            }
            break;
        case kActPomoReset:
            ResetPomodoro();
            break;
        case kActPomoSkip:
            SkipPomodoro();
            break;
        case kActPomoDone:
            SaveDurations();
            ShowPomodoroLocked();
            break;
        case kActPomoStep: {
            int field = data / 2;
            int step = (data % 2) == 1 ? 1 : -1;
            switch (field) {
                case 0:
                    durations_.focus_min = std::clamp(durations_.focus_min + step, 1, 90);
                    break;
                case 1:
                    durations_.short_min = std::clamp(durations_.short_min + step, 1, 30);
                    break;
                case 2:
                    durations_.long_min = std::clamp(durations_.long_min + step, 1, 30);
                    break;
                case 3:
                    durations_.long_interval = std::clamp(durations_.long_interval + step, 2, 8);
                    break;
                default:
                    break;
            }
            UpdatePomoSettingsUi();
            break;
        }
        default:
            break;
    }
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

// ======================= Pomodoro =======================

void HomeUI::LoadDurations() {
    Settings settings("pomodoro", false);
    durations_.focus_min = settings.GetInt("focus", 25);
    durations_.short_min = settings.GetInt("short", 5);
    durations_.long_min = settings.GetInt("long", 15);
    durations_.long_interval = settings.GetInt("interval", 4);
    durations_.focus_min = std::clamp(durations_.focus_min, 1, 90);
    durations_.short_min = std::clamp(durations_.short_min, 1, 30);
    durations_.long_min = std::clamp(durations_.long_min, 1, 30);
    durations_.long_interval = std::clamp(durations_.long_interval, 2, 8);
    pomo_remaining_ = durations_.focus_min * 60;
}

void HomeUI::SaveDurations() {
    Settings settings("pomodoro", true);
    settings.SetInt("focus", durations_.focus_min);
    settings.SetInt("short", durations_.short_min);
    settings.SetInt("long", durations_.long_min);
    settings.SetInt("interval", durations_.long_interval);
}

int HomeUI::PhaseSeconds() const {
    switch (pomo_phase_state_) {
        case Phase::kFocus:      return durations_.focus_min * 60;
        case Phase::kShortBreak: return durations_.short_min * 60;
        case Phase::kLongBreak:  return durations_.long_min * 60;
        default:                 return durations_.focus_min * 60;
    }
}

const char* HomeUI::PhaseLabel() const {
    switch (pomo_phase_state_) {
        case Phase::kFocus:      return "专注";
        case Phase::kShortBreak: return "短休息";
        case Phase::kLongBreak:  return "长休息";
        default:                 return "专注";
    }
}

void HomeUI::BuildPomodoro() {
    LoadDurations();

    pomo_screen_ = CreateScreen();
    lv_obj_set_style_text_font(pomo_screen_, &pomo_ui_12, 0);

    // Title, top-left (English uses the board font, not the Chinese subset).
    lv_obj_t* title = lv_label_create(pomo_screen_);
    lv_label_set_text(title, "Pomodoro");
    lv_obj_set_style_text_font(title, &font_noto_sans_basic_20_4, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 9);

    // Settings pill, top-right. Explicitly raised to the top so nothing
    // (label/arc) can intercept its clicks.
    lv_obj_t* settings_btn = lv_btn_create(pomo_screen_);
    lv_obj_set_size(settings_btn, 46, 26);
    lv_obj_set_style_radius(settings_btn, 13, 0);
    lv_obj_set_style_bg_color(settings_btn, lv_color_hex(kCardColor), 0);
    lv_obj_set_style_border_width(settings_btn, 1, 0);
    lv_obj_set_style_border_color(settings_btn, lv_color_hex(kCardBorderColor), 0);
    lv_obj_set_style_pad_all(settings_btn, 0, 0);
    // Enlarge the invisible hit area so the small pill is easy to tap.
    lv_obj_align(settings_btn, LV_ALIGN_TOP_RIGHT, -14, 7);
    RegisterHotspot(settings_btn, kActPomoSettings, Page::kPomodoro, 0, 12, 14);
    lv_obj_t* settings_label = lv_label_create(settings_btn);
    lv_label_set_text(settings_label, "设置");
    lv_obj_set_style_text_font(settings_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(settings_label, lv_color_hex(kTextColor), 0);
    lv_obj_center(settings_label);

    // Arc ring. Use NORMAL mode over a 270-degree sweep with a fixed 0..100
    // percentage range. REVERSE + full 0..360 sweep made the indicator angle
    // collapse (360 == 0), so the ring never appeared to move.
    pomo_arc_ = lv_arc_create(pomo_screen_);
    lv_obj_set_size(pomo_arc_, 146, 146);
    lv_obj_align(pomo_arc_, LV_ALIGN_CENTER, 0, -4);
    lv_arc_set_range(pomo_arc_, 0, 100);
    lv_arc_set_bg_angles(pomo_arc_, 135, 405);
    lv_arc_set_mode(pomo_arc_, LV_ARC_MODE_NORMAL);
    lv_arc_set_value(pomo_arc_, 100);
    lv_obj_remove_style(pomo_arc_, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(pomo_arc_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(pomo_arc_, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kRingColor), LV_PART_MAIN);
    lv_obj_set_style_arc_width(pomo_arc_, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kAccentRed), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(pomo_arc_, true, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(pomo_arc_, 0, 0);

    // Big time label centered in ring (digits use the board font).
    pomo_time_ = lv_label_create(pomo_screen_);
    lv_label_set_text(pomo_time_, "25:00");
    lv_obj_set_style_text_font(pomo_time_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_color(pomo_time_, lv_color_hex(kTextColor), 0);
    lv_obj_align(pomo_time_, LV_ALIGN_CENTER, 0, -16);

    pomo_phase_ = lv_label_create(pomo_screen_);
    lv_label_set_text(pomo_phase_, "专注 · 第 1/4 轮");
    lv_obj_set_style_text_font(pomo_phase_, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(pomo_phase_, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(pomo_phase_, LV_ALIGN_CENTER, 0, 18);

    // Control buttons row. Raised to the very top so every button is clickable.
    struct BtnDef { const char* icon; uint32_t color; int action; };
    BtnDef defs[3] = {
        {MATERIAL_SYMBOLS_REFRESH, kSubtleColor, kActPomoReset},
        {MATERIAL_SYMBOLS_PLAY_ARROW, kAccentRed, kActPomoToggle},
        {MATERIAL_SYMBOLS_SKIP_NEXT, kSubtleColor, kActPomoSkip},
    };
    const int xs[3] = {-60, 0, 60};
    for (int i = 0; i < 3; ++i) {
        bool primary = (i == 1);
        lv_obj_t* btn = lv_btn_create(pomo_screen_);
        lv_obj_set_size(btn, primary ? 52 : 48, primary ? 52 : 48);
        lv_obj_set_style_radius(btn, primary ? 26 : 24, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(defs[i].color), 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, xs[i], -30);
        // Big invisible margin: the visual button stays compact but is easy to hit.
        RegisterHotspot(btn, defs[i].action, Page::kPomodoro, 0, 14, 14);
        lv_obj_t* icon = lv_label_create(btn);
        lv_label_set_text(icon, defs[i].icon);
        lv_obj_set_style_text_font(icon, &font_material_symbols_20_4, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(kCardColor), 0);
        lv_obj_center(icon);
        if (i == 1) pomo_toggle_icon_ = icon;
    }

    // Keep the settings pill above all siblings too.
    lv_obj_move_foreground(settings_btn);
    AddSwipeUpLayer(pomo_screen_, kHintColorLight);
    UpdatePomodoroUi();
}

void HomeUI::BuildPomoSettings() {
    pomo_settings_ = CreateScreen();
    lv_obj_set_style_text_font(pomo_settings_, &pomo_ui_12, 0);

    lv_obj_t* title = lv_label_create(pomo_settings_);
    lv_label_set_text(title, "时长设置");
    lv_obj_set_style_text_font(title, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 11);

    lv_obj_t* done_btn = lv_btn_create(pomo_settings_);
    lv_obj_set_size(done_btn, 46, 26);
    lv_obj_set_style_radius(done_btn, 13, 0);
    lv_obj_set_style_bg_color(done_btn, lv_color_hex(kAccentRed), 0);
    lv_obj_set_style_border_width(done_btn, 0, 0);
    lv_obj_set_style_pad_all(done_btn, 0, 0);
    lv_obj_align(done_btn, LV_ALIGN_TOP_RIGHT, -14, 7);
    RegisterHotspot(done_btn, kActPomoDone, Page::kPomoSettings, 0, 12, 14);
    lv_obj_t* done_label = lv_label_create(done_btn);
    lv_label_set_text(done_label, "完成");
    lv_obj_set_style_text_font(done_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(done_label, lv_color_hex(kCardColor), 0);
    lv_obj_center(done_label);

    // Row definitions: label, subtitle, which duration field (0..3).
    struct RowDef { const char* name; const char* hint; int field; };
    RowDef rows[4] = {
        {"专注时长", "每次专注", 0},
        {"短休息",   "每轮后",   1},
        {"长休息",   "第4轮后",  2},
        {"长休间隔", "几轮后长休", 3},
    };
    const int ys[4] = {50, 96, 142, 188};

    for (int i = 0; i < 4; ++i) {
        lv_obj_t* card = lv_obj_create(pomo_settings_);
        lv_obj_set_size(card, 216, 44);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(kCardColor), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(kCardBorderColor), 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(card, LV_ALIGN_TOP_MID, 0, ys[i]);

        lv_obj_t* name = lv_label_create(card);
        lv_label_set_text(name, rows[i].name);
        lv_obj_set_style_text_font(name, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(kTextColor), 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 10, -8);
        lv_obj_remove_flag(name, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* hint = lv_label_create(card);
        lv_label_set_text(hint, rows[i].hint);
        lv_obj_set_style_text_font(hint, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(kSubtleColor), 0);
        lv_obj_align(hint, LV_ALIGN_LEFT_MID, 10, 9);
        lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);

        // Minus button on the right; value label sits between minus and plus.
        // user_data encodes field*2 (minus) or field*2+1 (plus).
        lv_obj_t* minus = lv_btn_create(card);
        lv_obj_set_size(minus, 40, 40);
        lv_obj_set_style_radius(minus, 10, 0);
        lv_obj_set_style_bg_color(minus, lv_color_hex(0xE8EEF6), 0);
        lv_obj_set_style_border_width(minus, 0, 0);
        lv_obj_set_style_pad_all(minus, 0, 0);
        lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -70, 0);
        RegisterHotspot(minus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2, 10, 9);
        lv_obj_t* minus_label = lv_label_create(minus);
        lv_label_set_text(minus_label, "-");
        lv_obj_set_style_text_font(minus_label, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(minus_label, lv_color_hex(kTextColor), 0);
        lv_obj_center(minus_label);

        pomo_setting_labels_[i] = lv_label_create(card);
        lv_obj_set_style_text_font(pomo_setting_labels_[i], &pomo_ui_12, 0);
        lv_obj_set_style_text_color(pomo_setting_labels_[i], lv_color_hex(kTextColor), 0);
        lv_obj_align(pomo_setting_labels_[i], LV_ALIGN_RIGHT_MID, -34, 0);
        lv_obj_remove_flag(pomo_setting_labels_[i], LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* plus = lv_btn_create(card);
        lv_obj_set_size(plus, 40, 40);
        lv_obj_set_style_radius(plus, 10, 0);
        lv_obj_set_style_bg_color(plus, lv_color_hex(0xE8EEF6), 0);
        lv_obj_set_style_border_width(plus, 0, 0);
        lv_obj_set_style_pad_all(plus, 0, 0);
        lv_obj_align(plus, LV_ALIGN_RIGHT_MID, -6, 0);
        RegisterHotspot(plus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2 + 1, 10, 9);
        lv_obj_t* plus_label = lv_label_create(plus);
        lv_label_set_text(plus_label, "+");
        lv_obj_set_style_text_font(plus_label, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(plus_label, lv_color_hex(kTextColor), 0);
        lv_obj_center(plus_label);

        lv_obj_move_foreground(plus);
        lv_obj_move_foreground(minus);
    }

    lv_obj_move_foreground(done_btn);
    AddSwipeUpLayer(pomo_settings_, kHintColorLight);
    UpdatePomoSettingsUi();
}

void HomeUI::UpdatePomoSettingsUi() {
    int values[4] = {durations_.focus_min, durations_.short_min,
                     durations_.long_min, durations_.long_interval};
    const char* units[4] = {"分", "分", "分", "轮"};
    char buf[48];
    for (int i = 0; i < 4; ++i) {
        if (pomo_setting_labels_[i] == nullptr) continue;
        snprintf(buf, sizeof(buf), "%d %s", values[i], units[i]);
        lv_label_set_text(pomo_setting_labels_[i], buf);
    }
}

void HomeUI::UpdatePomodoroUi() {
    if (pomo_time_ == nullptr) return;

    int remaining = pomo_remaining_;
    if (pomo_running_ && pomo_deadline_us_ > 0) {
        int64_t now = esp_timer_get_time();
        int64_t left = (pomo_deadline_us_ - now) / 1000000;
        remaining = static_cast<int>(std::max<int64_t>(0, left));
    }

    int mins = remaining / 60;
    int secs = remaining % 60;
    char buf[48];
    snprintf(buf, sizeof(buf), "%02d:%02d", mins, secs);
    lv_label_set_text(pomo_time_, buf);

    if (pomo_phase_ != nullptr) {
        snprintf(buf, sizeof(buf), "%s · 第 %d/%d 轮", PhaseLabel(),
                 std::max(1, pomo_completed_focus_ + 1), durations_.long_interval);
        lv_label_set_text(pomo_phase_, buf);
    }

    if (pomo_toggle_icon_ != nullptr) {
        lv_label_set_text(pomo_toggle_icon_,
                          pomo_running_ ? MATERIAL_SYMBOLS_PAUSE : MATERIAL_SYMBOLS_PLAY_ARROW);
    }

    if (pomo_arc_ != nullptr) {
        int total = PhaseSeconds();
        // Percentage remaining, 0..100, with a NORMAL arc over 135..405 deg.
        // The indicator shrinks as time runs out and is clearly visible.
        int pct = (total > 0) ? static_cast<int>((remaining * 100) / total) : 0;
        pct = std::clamp(pct, 0, 100);
        lv_arc_set_value(pomo_arc_, pct);
        uint32_t color = (pomo_phase_state_ == Phase::kFocus || pomo_phase_state_ == Phase::kIdle)
                             ? kAccentRed : kAccentGreen;
        lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(color), LV_PART_INDICATOR);
    }
}

void HomeUI::StartPomodoro() {
    if (on_wake_) {
        on_wake_();
    }
    pomo_phase_state_ = Phase::kFocus;
    pomo_remaining_ = PhaseSeconds();
    pomo_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(pomo_remaining_) * 1000000;
    pomo_running_ = true;
    UpdatePomodoroUi();
}

void HomeUI::PausePomodoro() {
    if (!pomo_running_) return;
    int64_t left = (pomo_deadline_us_ - esp_timer_get_time()) / 1000000;
    pomo_remaining_ = static_cast<int>(std::max<int64_t>(0, left));
    pomo_running_ = false;
    UpdatePomodoroUi();
}

void HomeUI::ResumePomodoro() {
    if (pomo_running_ || pomo_phase_state_ == Phase::kIdle) return;
    if (on_wake_) {
        on_wake_();
    }
    if (pomo_remaining_ <= 0) pomo_remaining_ = PhaseSeconds();
    pomo_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(pomo_remaining_) * 1000000;
    pomo_running_ = true;
    UpdatePomodoroUi();
}

void HomeUI::ResetPomodoro() {
    pomo_phase_state_ = Phase::kIdle;
    pomo_running_ = false;
    pomo_completed_focus_ = 0;
    pomo_remaining_ = durations_.focus_min * 60;
    pomo_deadline_us_ = 0;
    UpdatePomodoroUi();
}

void HomeUI::AdvanceAfterFocus() {
    pomo_completed_focus_++;
    if (durations_.long_interval > 0 && pomo_completed_focus_ % durations_.long_interval == 0) {
        pomo_phase_state_ = Phase::kLongBreak;
    } else {
        pomo_phase_state_ = Phase::kShortBreak;
    }
    pomo_remaining_ = PhaseSeconds();
    pomo_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(pomo_remaining_) * 1000000;
    pomo_running_ = true;
}

void HomeUI::CompletePhase() {
    // Called from the timer tick; play chime then advance to the next phase.
    if (on_chime_) {
        on_chime_();
    }
    if (pomo_phase_state_ == Phase::kFocus) {
        AdvanceAfterFocus();
    } else {
        // Break finished -> next focus round.
        pomo_phase_state_ = Phase::kFocus;
        pomo_remaining_ = PhaseSeconds();
        pomo_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(pomo_remaining_) * 1000000;
        pomo_running_ = true;
    }
    UpdatePomodoroUi();
}

void HomeUI::SkipPomodoro() {
    if (pomo_phase_state_ == Phase::kIdle) {
        StartPomodoro();
        return;
    }
    // Skipping a focus phase does not count it as completed.
    if (pomo_phase_state_ == Phase::kFocus) {
        pomo_phase_state_ = Phase::kShortBreak;
    } else {
        pomo_phase_state_ = Phase::kFocus;
    }
    pomo_remaining_ = PhaseSeconds();
    pomo_deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(pomo_remaining_) * 1000000;
    pomo_running_ = true;
    UpdatePomodoroUi();
}

void HomeUI::OnPomodoroTick() {
    if (!pomo_running_) return;
    int64_t now = esp_timer_get_time();
    if (now >= pomo_deadline_us_) {
        CompletePhase();
    } else {
        UpdatePomodoroUi();
    }
}

void HomeUI::ShowPomodoroLocked() {
    active_page_ = Page::kPomodoro;
    if (pomo_screen_ != nullptr) {
        lv_screen_load(pomo_screen_);
        UpdatePomodoroUi();
    }
}

void HomeUI::ShowPomoSettingsLocked() {
    active_page_ = Page::kPomoSettings;
    if (pomo_settings_ != nullptr) {
        lv_screen_load(pomo_settings_);
        UpdatePomoSettingsUi();
    }
}

void HomeUI::OnPomoClicked(lv_event_t*) {
    HomeUI::GetInstance().ShowPomodoroLocked();
}

void HomeUI::OnPomoSettingsClicked(lv_event_t*) {
    HomeUI::GetInstance().ShowPomoSettingsLocked();
}

void HomeUI::OnPomoToggleClicked(lv_event_t*) {
    auto& self = HomeUI::GetInstance();
    if (self.pomo_phase_state_ == Phase::kIdle) {
        self.StartPomodoro();
    } else if (self.pomo_running_) {
        self.PausePomodoro();
    } else {
        self.ResumePomodoro();
    }
}

void HomeUI::OnPomoResetClicked(lv_event_t*) {
    HomeUI::GetInstance().ResetPomodoro();
}

void HomeUI::OnPomoSkipClicked(lv_event_t*) {
    HomeUI::GetInstance().SkipPomodoro();
}

void HomeUI::OnPomoDoneClicked(lv_event_t*) {
    auto& self = HomeUI::GetInstance();
    self.SaveDurations();
    self.ShowPomodoroLocked();
}

void HomeUI::OnPomoStepClicked(lv_event_t* e) {
    auto& self = HomeUI::GetInstance();
    intptr_t data = reinterpret_cast<intptr_t>(lv_event_get_user_data(e));
    int field = static_cast<int>(data / 2);
    bool plus = (data % 2) == 1;
    int step = plus ? 1 : -1;

    switch (field) {
        case 0:
            self.durations_.focus_min = std::clamp(self.durations_.focus_min + step, 1, 90);
            break;
        case 1:
            self.durations_.short_min = std::clamp(self.durations_.short_min + step, 1, 30);
            break;
        case 2:
            self.durations_.long_min = std::clamp(self.durations_.long_min + step, 1, 30);
            break;
        case 3:
            self.durations_.long_interval = std::clamp(self.durations_.long_interval + step, 2, 8);
            break;
        default:
            return;
    }
    self.UpdatePomoSettingsUi();
    // If idle, keep the big time display in sync with the new focus duration.
    if (self.pomo_phase_state_ == Phase::kIdle && !self.pomo_running_) {
        self.pomo_remaining_ = self.durations_.focus_min * 60;
        self.UpdatePomodoroUi();
    }
}

void HomeUI::OnPomoTimer(void* arg) {
    auto* self = static_cast<HomeUI*>(arg);
    if (self->display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(self->display_);
    if (!lock) {
        return;
    }
    self->OnPomodoroTick();
}
