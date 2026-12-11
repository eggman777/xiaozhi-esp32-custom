#ifndef HOME_UI_H
#define HOME_UI_H

#include <lvgl.h>
#include <esp_timer.h>

#include <functional>

class Display;

// App launcher with these screens:
//   launcher_screen_   (level 1: app cards)
//   ai_screen_         (level 2: the existing xiaozhi chat UI)
//   clock_screen_      (level 2: clock app)
//   pomo_screen_       (level 2: pomodoro timer)
//   pomo_settings_     (level 3: editable durations)
// Level-2 screens return to the launcher on a bottom-up swipe.
class HomeUI {
public:
    static HomeUI& GetInstance();

    void Init(Display* display);

    // Public API may be called from any task; each acquires the display lock.
    void ShowLauncher();
    void ShowAi();
    void ShowClock();
    void ShowPomodoro();
    void SetReturnHomeCallback(std::function<void()> cb);
    void ReturnHomeFromGesture();

    // True while a pomodoro countdown is actively running. Application uses
    // this to keep the device awake (no screen dim / power off) during a session.
    bool IsPomodoroActive() const;

    // Called when a phase finishes, so the app layer can play the local chime
    // without HomeUI depending on Application.
    void SetChimeCallback(std::function<void()> cb);

    // Called when a countdown starts/resumes, to wake the device if the screen
    // was already dimmed before the session began.
    void SetWakeCallback(std::function<void()> cb);

private:
    HomeUI() = default;
    HomeUI(const HomeUI&) = delete;
    HomeUI& operator=(const HomeUI&) = delete;

    enum class Phase { kIdle, kFocus, kShortBreak, kLongBreak };

    // Which interactive screen is currently visible. The global input router
    // uses this so clicks only hit widgets on the active page, and swipe-to-
    // return works on every level-2 page (including the busy AI chat screen).
    enum class Page { kLauncher, kAi, kClock, kPomodoro, kPomoSettings };

    // A clickable region resolved by absolute coordinates, independent of
    // LVGL's object hit-testing (which proved unreliable on this panel).
    struct Hotspot {
        lv_obj_t* obj;       // source of absolute coords via lv_obj_get_coords
        int action;          // which logical action to run
        int data;            // optional payload (e.g. duration field index)
        Page page;           // only active when this page is visible
        int expand_x;        // invisible hit-area padding (bigger touch target)
        int expand_y;        // without changing the visual size of the button
    };
    static constexpr int kMaxHotspots = 16;

    struct Durations {
        int focus_min = 25;
        int short_min = 5;
        int long_min = 15;
        int long_interval = 4;  // long break after this many focus rounds
    };

    void Build();
    void ShowLauncherLocked();
    void ShowAiLocked();
    void ShowClockLocked();
    void ShowPomodoroLocked();
    void ShowPomoSettingsLocked();
    void UpdateClock();

    // pomodoro
    void BuildPomodoro();
    void BuildPomoSettings();
    void LoadDurations();
    void SaveDurations();
    int PhaseSeconds() const;
    void StartPomodoro();
    void PausePomodoro();
    void ResumePomodoro();
    void ResetPomodoro();
    void SkipPomodoro();
    void CompletePhase();
    void AdvanceAfterFocus();
    void UpdatePomodoroUi();
    void UpdatePomoSettingsUi();
    void OnPomodoroTick();
    const char* PhaseLabel() const;

    static void OnAiClicked(lv_event_t* e);
    static void OnClockClicked(lv_event_t* e);
    static void OnPomoClicked(lv_event_t* e);
    static void OnPomoSettingsClicked(lv_event_t* e);
    static void OnPomoToggleClicked(lv_event_t* e);
    static void OnPomoResetClicked(lv_event_t* e);
    static void OnPomoSkipClicked(lv_event_t* e);
    static void OnPomoDoneClicked(lv_event_t* e);
    static void OnPomoStepClicked(lv_event_t* e);
    static void OnClockTimer(void* arg);
    static void OnPomoTimer(void* arg);

    // Global input router (attached to the touch indev in Init).
    static void OnGlobalInput(lv_event_t* e);
    void HandleGlobalPress(int x, int y);
    void HandleGlobalRelease(int x, int y);
    void RegisterHotspot(lv_obj_t* obj, int action, Page page, int data = 0,
                         int expand_x = 8, int expand_y = 8);
    void DispatchHotspot(int action, int data);

    Display* display_ = nullptr;
    lv_obj_t* ai_screen_ = nullptr;
    lv_obj_t* launcher_screen_ = nullptr;
    lv_obj_t* clock_screen_ = nullptr;
    lv_obj_t* clock_time_ = nullptr;
    lv_obj_t* clock_date_ = nullptr;
    esp_timer_handle_t clock_timer_ = nullptr;
    std::function<void()> on_return_home_;
    bool initialized_ = false;

    // pomodoro members
    lv_obj_t* pomo_screen_ = nullptr;
    lv_obj_t* pomo_settings_ = nullptr;
    lv_obj_t* pomo_arc_ = nullptr;
    lv_obj_t* pomo_time_ = nullptr;
    lv_obj_t* pomo_phase_ = nullptr;
    lv_obj_t* pomo_toggle_icon_ = nullptr;
    lv_obj_t* pomo_setting_labels_[4] = {nullptr, nullptr, nullptr, nullptr};
    Durations durations_;
    Phase pomo_phase_state_ = Phase::kIdle;
    volatile bool pomo_running_ = false;
    int pomo_remaining_ = 0;         // remaining seconds (authoritative when paused/idle)
    int64_t pomo_deadline_us_ = 0;   // absolute end time while running
    int pomo_completed_focus_ = 0;   // completed focus rounds in this cycle
    esp_timer_handle_t pomo_timer_ = nullptr;
    std::function<void()> on_chime_;
    std::function<void()> on_wake_;

    Page active_page_ = Page::kLauncher;
    Hotspot hotspots_[kMaxHotspots];
    int hotspot_count_ = 0;
    int touch_down_x_ = 0;
    int touch_down_y_ = 0;
    bool touch_down_valid_ = false;
};

#endif  // HOME_UI_H
