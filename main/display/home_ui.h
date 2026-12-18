#ifndef HOME_UI_H
#define HOME_UI_H

#include <lvgl.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <functional>
#include <string>
#include <vector>

#include "voice_recorder.h"

class Display;

// Visual layers of one launcher tile. Kept so the press / entrance animations
// can address each layer directly instead of walking LVGL's object tree.
struct LauncherTileParts {
    lv_obj_t* tile = nullptr;        // outer block, clickable, deep "side" colour
    lv_obj_t* face = nullptr;        // gradient face, flattens on press
    lv_obj_t* disc = nullptr;        // warm-white icon disc
    lv_obj_t* icon_label = nullptr;
    lv_obj_t* title_label = nullptr;
    uint32_t light_color = 0;        // face gradient top
    uint32_t base_color = 0;         // face gradient bottom
    int base_x = 0;                  // resting position inside the viewport
    int base_y = 0;
};

// App launcher with these screens:
//   launcher_screen_   (level 1: app cards)
//   ai_screen_         (level 2: the existing xiaozhi chat UI)
//   clock_screen_      (level 2: clock app)
//   pomo_screen_       (level 2: pomodoro timer)
//   pomo_settings_     (level 3: editable durations)
// Level-2 screens return to the launcher on a bottom-edge upward swipe; the
// level-3 settings page steps back to the pomodoro page instead of skipping it.
class HomeUI {
public:
    static HomeUI& GetInstance();

    void Init(Display* display);

    // Public API may be called from any task; each acquires the display lock.
    void ShowLauncher();
    void ShowAi();
    void ShowClock();
    void ShowPomodoro();
    void ShowWater();
    void ShowAlbum();
    void ShowRecorder();
    void SetReturnHomeCallback(std::function<void()> cb);
    void ReturnHomeFromGesture();

    // True while a pomodoro countdown is actively running. Application uses
    // this to keep the device awake (no screen dim / power off) during a session.
    bool IsPomodoroActive() const;

    // True while the liquid-water game is visible. Application uses this to
    // keep the device awake while the user is tilting the board.
    bool IsWaterActive() const;

    // True while the album is visible. Album doubles as a desk standee, so
    // Application uses this to keep the screen lit and suppress auto power-off.
    bool IsAlbumActive() const;

    // True while any recorder page (list / recording / detail / naming) is on
    // screen. Keeps the device awake and the wake word paused.
    bool IsRecorderActive() const;

    // Called when a phase finishes, so the app layer can play the local chime
    // without HomeUI depending on Application.
    void SetChimeCallback(std::function<void()> cb);

    // Called when a countdown starts/resumes, to wake the device if the screen
    // was already dimmed before the session began.
    void SetWakeCallback(std::function<void()> cb);

    // Recorder app lifecycle: enter pauses wake word / AI chat, exit restores.
    void SetRecorderEnterCallback(std::function<void()> cb);
    void SetRecorderExitCallback(std::function<void()> cb);

private:
    HomeUI() = default;
    HomeUI(const HomeUI&) = delete;
    HomeUI& operator=(const HomeUI&) = delete;

    enum class Phase { kIdle, kFocus, kShortBreak, kLongBreak };

    // Which interactive screen is currently visible. The global input router
    // uses this so clicks only hit widgets on the active page, and swipe-to-
    // return works on every level-2 page (including the busy AI chat screen).
    enum class Page { kLauncher, kAi, kClock, kPomodoro, kPomoSettings, kWater, kAlbum,
                      kRecorderList, kRecorderRecording, kRecorderDetail, kRecorderName };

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
    static constexpr int kMaxHotspots = 40;

    struct Durations {
        int focus_min = 25;
        int short_min = 5;
        int long_min = 15;
        int long_interval = 4;  // long break after this many focus rounds
    };

    void Build();
    void BuildClock();
    void ShowLauncherLocked();
    void RememberLauncherScroll();
    void SetLauncherScroll(int offset);
    void UpdateLauncherClock();

    // launcher micro-interactions (press sink/bounce, staggered entrance,
    // hint-bar breathing). All of them only repaint tile-sized regions.
    static constexpr int kLauncherTileCount = 6;
    void StartLauncherEntrance();
    void PrepareLauncherTilesHidden();
    void FinishLauncherEntrance();
    void StartLauncherHintBreathing();
    void StopLauncherHintBreathing();
    void SetLauncherTilePressed(int index, bool pressed, int duration_ms);
    int TileIndexForAction(int action) const;
    static int LauncherTileIndexFromVar(void* var);
    static void OnLauncherPressAnim(void* var, int32_t value);
    static void OnLauncherEnterAnim(void* var, int32_t value);
    static void OnLauncherHintAnim(void* var, int32_t value);
    static void OnLauncherOpenTimer(lv_timer_t* timer);
    void ShowAiLocked();
    void ShowClockLocked();
    void ShowPomodoroLocked();
    void ShowPomoSettingsLocked();
    void UpdateClock();
    void UpdateClockDots(int sec);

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

    // liquid water
    void BuildWater();
    void ShowWaterLocked();
    void ResetWater();
    void StirWater(int x, int y);
    void StepWater(float dt);
    void RenderWater();
    static void OnWaterClicked(lv_event_t* e);
    static void OnWaterTouchCb(lv_event_t* e);
    static void WaterTask(void* arg);

    // album / desk standee
    void BuildAlbum();
    void ShowAlbumLocked();
    void ShowAlbumPhoto(int index);
    void ShowAlbumChip(bool auto_hide);
    void UpdateAlbumChip();
    void StopAlbumChipTimer();
    static void OnAlbumChipTimer(lv_timer_t* timer);
    // upload mode: long-press the photo to show the Wi-Fi photo-manager URL on
    // top of it; the album-redraw timer then follows uploads/deletes/reorders.
    void EnterAlbumUploadLocked();
    void ExitAlbumUploadLocked();
    void LeaveAlbumIfNeededLocked();
    void UpdateAlbumUploadStatusLocked();
    bool AlbumDoneHit(int x, int y) const;
    void StopAlbumLongTimer();
    static void OnAlbumLongPress(lv_timer_t* timer);
    static void OnAlbumUploadPoll(lv_timer_t* timer);
    int album_count_ = 0;
    int album_index_ = -1;
    lv_obj_t* album_screen_ = nullptr;
    lv_obj_t* album_canvas_ = nullptr;
    uint8_t* album_buf_ = nullptr;       // 240x240 RGB565 canvas buffer, PSRAM
    lv_obj_t* album_chip_ = nullptr;     // "3 / 12" counter pill
    lv_obj_t* album_chip_label_ = nullptr;
    lv_timer_t* album_chip_timer_ = nullptr;
    lv_obj_t* album_upload_panel_ = nullptr;   // full-screen overlay, hidden
    lv_obj_t* album_upload_title_ = nullptr;   // "传图模式"
    lv_obj_t* album_upload_url_ = nullptr;     // "http://192.168.1.23:8080"
    lv_obj_t* album_upload_hint_ = nullptr;    // "手机或电脑浏览器打开"
    lv_obj_t* album_upload_status_ = nullptr;  // "已上传 3 / 64 张"
    lv_obj_t* album_upload_done_ = nullptr;    // "完成" pill, tap to exit
    lv_timer_t* album_poll_timer_ = nullptr;   // 400 ms, only while in upload mode
    lv_timer_t* album_long_timer_ = nullptr;   // 1 s one-shot started on touch-down
    bool album_long_press_fired_ = false;
    bool album_upload_ = false;
    uint32_t album_rev_seen_ = 0;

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

    // TEMPORARY: gravity calibration probe. Prints the raw accelerometer
    // vector at 4 Hz so the screen-axis mapping can be measured on hardware
    // instead of guessed. Removed once the mapping is fixed.
    static void OnCalibTimer(void* arg);

    // Global input router (attached to the touch indev in Init).
    static void OnGlobalInput(lv_event_t* e);
    void HandleGlobalPress(int x, int y);
    void HandleGlobalMove(int x, int y);
    void HandleGlobalRelease(int x, int y);
    // AI screen touch reactions: tap = happy, quick combo = confused/angry,
    // drag = eyes follow the finger. Dispatched from HandleGlobalRelease.
    void HandleAiTap(int x, int y);
    // Pops one navigation level: settings -> pomodoro, anything else -> launcher.
    void GoBackFromGesture();

    // ---- recorder app ----
    void BuildRecorder();
    void ShowRecorderLocked();
    void ShowRecorderListLocked();
    void ShowRecorderDetailLocked(const std::string& id);
    void ShowRecorderRecordingLocked();
    void ShowRecorderNameLocked();
    void LeaveRecorderIfNeededLocked();
    void StartRecorderUiTimer();
    void StopRecorderUiTimer();
    void RefreshRecorderListLocked();
    void UpdateRecorderStorageLocked();
    void RefreshRecorderDetailLocked();
    void UpdateRecorderDetailUi();
    void UpdateRecorderRecordingUi();
    void UpdateRecorderNamingUi();
    void FinishRecordingLocked();
    void StartRecorderNamingForDetail();
    void DisarmRecorderDelete();
    static void OnRecorderUiTimer(lv_timer_t* timer);
    void RegisterHotspot(lv_obj_t* obj, int action, Page page, int data = 0,
                         int expand_x = 8, int expand_y = 8);
    // Returns the index of the hotspot a touch point should activate, or -1.
    int HitTestHotspot(int x, int y);
    void DispatchHotspot(int action, int data);

    Display* display_ = nullptr;
    lv_obj_t* ai_screen_ = nullptr;
    lv_obj_t* launcher_screen_ = nullptr;
    lv_obj_t* clock_screen_ = nullptr;
    lv_obj_t* clock_time_ = nullptr;
    lv_obj_t* clock_date_ = nullptr;
    // One dot per second around the dial; only the two that change per tick are
    // restyled, so the ring never costs a full repaint except once a minute.
    static constexpr int kClockDotCount = 60;
    lv_obj_t* clock_dots_[kClockDotCount] = {};
    int clock_last_sec_ = -1;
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
    std::function<void()> on_recorder_enter_;
    std::function<void()> on_recorder_exit_;

    // recorder app
    lv_obj_t* rec_list_screen_ = nullptr;
    lv_obj_t* rec_rec_screen_ = nullptr;
    lv_obj_t* rec_detail_screen_ = nullptr;
    lv_obj_t* rec_name_screen_ = nullptr;
    lv_obj_t* rec_storage_label_ = nullptr;
    lv_obj_t* rec_empty_label_ = nullptr;
    lv_obj_t* rec_count_label_ = nullptr;
    static constexpr int kRecRows = 5;
    lv_obj_t* rec_row_[kRecRows] = {};
    lv_obj_t* rec_row_name_[kRecRows] = {};
    lv_obj_t* rec_row_meta_[kRecRows] = {};
    std::vector<RecordingItem> rec_list_items_;
    lv_obj_t* rec_btn_record_ = nullptr;
    lv_obj_t* rec_btn_record_icon_ = nullptr;
    // recording page
    lv_obj_t* rec_elapsed_label_ = nullptr;
    static constexpr int kRecWaveBars = 20;
    lv_obj_t* rec_wave_bar_[kRecWaveBars] = {};
    lv_obj_t* rec_stop_btn_ = nullptr;
    // detail page
    lv_obj_t* rec_detail_name_ = nullptr;
    lv_obj_t* rec_detail_meta_ = nullptr;
    lv_obj_t* rec_progress_fill_ = nullptr;
    lv_obj_t* rec_pos_label_ = nullptr;
    lv_obj_t* rec_dur_label_ = nullptr;
    lv_obj_t* rec_play_icon_ = nullptr;
    lv_obj_t* rec_delete_btn_ = nullptr;
    lv_obj_t* rec_delete_label_ = nullptr;
    std::string rec_detail_id_;
    uint32_t rec_detail_duration_ms_ = 0;
    bool rec_delete_armed_ = false;
    int64_t rec_delete_arm_us_ = 0;
    // naming page
    lv_obj_t* rec_name_disc_ = nullptr;
    lv_obj_t* rec_name_status_ = nullptr;
    lv_obj_t* rec_name_result_ = nullptr;
    lv_obj_t* rec_name_cancel_btn_ = nullptr;
    lv_obj_t* rec_name_mid_btn_ = nullptr;
    lv_obj_t* rec_name_mid_label_ = nullptr;
    lv_obj_t* rec_name_primary_btn_ = nullptr;
    lv_obj_t* rec_name_primary_label_ = nullptr;
    VoiceRecorder::NameState rec_name_last_state_ = VoiceRecorder::NameState::kIdle;
    int rec_name_pulse_ = 0;
    lv_timer_t* rec_ui_timer_ = nullptr;

    // launcher scrolling viewport (vertical grid of app tiles)
    lv_obj_t* launcher_view_ = nullptr;
    int launcher_scroll_base_ = 0;  // scroll_y captured on touch-down
    int launcher_saved_scroll_ = 0; // scroll_y when leaving the launcher for an app
    LauncherTileParts launcher_tiles_[kLauncherTileCount];
    int launcher_pressed_tile_ = -1;   // -1 when no tile is held down
    bool launcher_tiles_hidden_ = false; // tiles are parked at the entrance start state
    lv_obj_t* launcher_hint_ = nullptr; // swipe-up bar of the launcher screen
    lv_timer_t* launcher_open_timer_ = nullptr; // delays app opening for the bounce
    int launcher_pending_action_ = 0;
    int launcher_pending_data_ = 0;
    // Launcher header shows the live time/date; cached so the labels are only
    // touched when the minute or the day actually changes.
    lv_obj_t* launcher_time_ = nullptr;
    lv_obj_t* launcher_date_ = nullptr;
    int launcher_last_min_ = -1;
    int launcher_last_day_ = -1;

    // liquid water. A closed ring of boundary points -- not a grid field.
    // The float mask pair is read several times per frame, so it lives in
    // internal SRAM; only the RGB565 canvas sits in PSRAM.
    static constexpr int kWaterRingPoints = 26;
    lv_obj_t* water_screen_ = nullptr;
    lv_obj_t* water_canvas_ = nullptr;
    void* water_buf_ = nullptr;
    bool water_full_redraw_ = false;
    float* water_mask_ = nullptr;
    float* water_mask_tmp_ = nullptr;
    // 160x160 byte coverage, one value per canvas pixel: the antialiased edge.
    // Lives in PSRAM (25.6KB); the two float grids stay in internal SRAM.
    uint8_t* water_cov_ = nullptr;
    // Subdivided outline in canvas pixels, plus the scanline crossing scratch.
    static constexpr int kWaterOutlineMax = 2 * kWaterRingPoints + 2;
    float water_out_x_[kWaterOutlineMax] = {};
    float water_out_y_[kWaterOutlineMax] = {};
    float water_xs_[2 * kWaterOutlineMax + 2] = {};
    float water_ring_x_[kWaterRingPoints] = {};
    float water_ring_y_[kWaterRingPoints] = {};
    float water_ring_vx_[kWaterRingPoints] = {};
    float water_ring_vy_[kWaterRingPoints] = {};
    float water_ring_r0_ = 1.0f;
    float water_ring_l0_ = 1.0f;
    uint8_t water_rlut_[256] = {};
    uint8_t water_glut_[256] = {};
    uint8_t water_blut_[256] = {};
    uint16_t water_bg_ = 0;
    uint8_t water_bg_r_ = 0;
    uint8_t water_bg_g_ = 0;
    uint8_t water_bg_b_ = 0;
    float water_gx_ = 0.0f;
    float water_gy_ = 0.0f;
    TaskHandle_t water_task_ = nullptr;
    volatile bool water_visible_ = false;
    int64_t water_last_frame_us_ = 0;
    int64_t water_last_tap_us_ = 0;
    int water_tap_x_ = 0;
    int water_tap_y_ = 0;
    // Dirty rect: union of this frame and the previous one, so pixels the water
    // has just left are repainted back to background.
    int water_prev_x0_ = 0;
    int water_prev_x1_ = 0;
    int water_prev_y0_ = 0;
    int water_prev_y1_ = 0;
    bool water_prev_valid_ = false;
    // Canvas origin in screen coordinates. The dirty rect is tracked in canvas
    // space and has to be offset by this before it is handed to LVGL, which
    // works in absolute coordinates.
    int water_ox_ = 0;
    int water_oy_ = 0;

    Page active_page_ = Page::kLauncher;
    Hotspot hotspots_[kMaxHotspots];
    int hotspot_count_ = 0;
    int touch_down_x_ = 0;
    int touch_down_y_ = 0;
    bool touch_down_valid_ = false;

    // AI screen (desk pet) touch state: tap combo tracking and drag-to-look.
    int64_t ai_last_tap_us_ = 0;
    int ai_tap_count_ = 0;
    int ai_tap_x_ = 0;
    int ai_tap_y_ = 0;
    bool ai_dragging_ = false;
    int ai_look_x_ = 0;
};

#endif  // HOME_UI_H
