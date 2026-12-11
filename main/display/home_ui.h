#ifndef HOME_UI_H
#define HOME_UI_H

#include <lvgl.h>
#include <esp_timer.h>

#include <functional>

class Display;

// Three-screen launcher:
//   launcher_screen_  (level 1: app grid)
//   ai_screen_        (level 2: the existing xiaozhi chat UI)
//   clock_screen_     (level 2: clock app)
// Level-2 screens return to the launcher on a bottom-up swipe.
class HomeUI {
public:
    static HomeUI& GetInstance();

    void Init(Display* display);

    // Public API may be called from any task; each acquires the display lock.
    void ShowLauncher();
    void ShowAi();
    void ShowClock();
    void SetReturnHomeCallback(std::function<void()> cb);
    void ReturnHomeFromGesture();

private:
    HomeUI() = default;
    HomeUI(const HomeUI&) = delete;
    HomeUI& operator=(const HomeUI&) = delete;

    void Build();
    void ShowLauncherLocked();
    void ShowAiLocked();
    void ShowClockLocked();
    void UpdateClock();

    static void OnAiClicked(lv_event_t* e);
    static void OnClockClicked(lv_event_t* e);
    static void OnClockTimer(void* arg);

    Display* display_ = nullptr;
    lv_obj_t* ai_screen_ = nullptr;
    lv_obj_t* launcher_screen_ = nullptr;
    lv_obj_t* clock_screen_ = nullptr;
    lv_obj_t* clock_time_ = nullptr;
    lv_obj_t* clock_date_ = nullptr;
    esp_timer_handle_t clock_timer_ = nullptr;
    std::function<void()> on_return_home_;
    bool initialized_ = false;
};

#endif  // HOME_UI_H
