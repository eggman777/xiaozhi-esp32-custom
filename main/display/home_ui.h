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
class StageManager;
class MiniEyesBar;

// App launcher (desk) with these screens:
//   launcher_screen_   (level 1: desk = top bar + stage + bubble + 4-key dock)
//   ai_screen_         (level 2: the existing xiaozhi chat UI / eyes)
//   clock_screen_      (level 2: clock app, flip-card face)
//   alarm_list_        (level 3: alarm list inside the clock app)
//   alarm_edit_        (level 4: alarm time editor)
//   alarm_ring_        (alarm ringing overlay page)
//   pomo_screen_       (level 2: pomodoro timer)
//   pomo_settings_     (level 3: editable durations)
// Level-2 screens return to the launcher on a bottom-edge upward swipe; the
// level-3 settings page steps back to the pomodoro page instead of skipping it.
// The alarm pages step back one level at a time (edit -> list -> clock).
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

    // True while the desk (main screen) is the active page. Application uses
    // this to decide whether a conversation started from the physical button
    // should bring up the full-screen eyes/chat page.
    bool IsDeskActive() const { return active_page_ == Page::kLauncher; }

    // True while a voice conversation is running on the desk (the stage acts
    // as the assistant: eyes + dialogue strip in the bubble). Replaces the old
    // full-screen eyes page for voice sessions (desk AI chat mode, B layout).
    bool IsAiActive() const { return desk_ai_; }

    // Voice conversation entries, called from the display layer:
    //  - OnAiChatMessage: one dialogue line ("user"/"assistant"/"system").
    //  - OnAiEmotion: conversation mood forwarded to the stage eyes.
    //  - EndAi: conversation over -> leave AI mode, greet and resume the desk.
    // All are no-ops unless the desk AI mode is active (or being entered).
    void OnAiChatMessage(const char* role, const char* content);
    void OnAiEmotion(const char* emotion);
    void EndAi();

    // Top-bar status capsule shown while a desk conversation is running (it
    // replaces the water shortcut): 在听 / 在想 / 在说.
    enum class AiPhase : uint8_t { kListening, kThinking, kSpeaking };
    void SetAiPhase(AiPhase phase);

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

    // True while the clock app is on screen (face, alarm list, alarm editor or
    // the ringing page). The clock doubles as a desk ornament: Application
    // uses this to keep the panel lit and block the power-save dim / power-off.
    bool IsClockActive() const;

    // Called when a pomodoro phase finishes, so the app layer can play the
    // local chime without HomeUI depending on Application.
    void SetChimeCallback(std::function<void()> cb);

    // Called when an alarm rings (and every replay tick while it rings). Kept
    // separate from SetChimeCallback so the alarm's own tone never changes the
    // pomodoro chime or any other prompt sound.
    void SetAlarmSoundCallback(std::function<void()> cb);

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
    enum class Page { kLauncher, kAi, kClock, kAlarmList, kAlarmEdit, kRing,
                      kPomodoro, kPomoSettings, kWater, kAlbum,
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
    static constexpr int kMaxHotspots = 64;

    struct Durations {
        int focus_min = 25;
        int short_min = 5;
        int long_min = 15;
        int long_interval = 4;  // long break after this many focus rounds
    };

    void Build();
    void BuildDesk();
    void BuildClock();
    void BuildAlarms();
    void ShowLauncherLocked();
    void UpdateDeskClock();
    void UpdateDeskStageStatus();

    // desk dock: 4 keys pressed/bounced like the old launcher tiles; a tap
    // waits kOpenDelayMs so the bounce is seen before the page switches.
    static constexpr int kDockKeyCount = 4;
    void SetDockKeyPressed(int index, bool pressed);
    static void OnDockPressAnim(void* var, int32_t value);
    static void OnDeskOpenTimer(lv_timer_t* timer);
    bool DeskHitStage(int x, int y) const;
    void ShowAiLocked();
    void ApplyAiPhaseLocked(AiPhase phase);
    void UpdateDeskAiChromeLocked();
    void ShowClockLocked();
    void ShowPomodoroLocked();
    void ShowPomoSettingsLocked();
    void UpdateClock();
    void UpdateClockSeconds(int sec);
    void UpdateClockAlarmPill();

    // ---- clock face: split-flap cards ----
    // One card (hour or minute) is two static half windows plus two flaps that
    // fold around the hinge line: the old top folds down (shrink to 0), then
    // the new bottom unfolds (grow from 0). See the implementation comments.
    struct FlipCard {
        lv_obj_t* face = nullptr;            // rounded, clips its children
        lv_obj_t* top_label = nullptr;       // static top half
        lv_obj_t* bottom_label = nullptr;    // static bottom half
        lv_obj_t* flap_top = nullptr;        // old top folding down
        lv_obj_t* flap_top_label = nullptr;
        lv_obj_t* shade_top = nullptr;
        lv_obj_t* flap_bottom = nullptr;     // new bottom unfolding
        lv_obj_t* flap_bottom_label = nullptr;
        lv_obj_t* shade_bottom = nullptr;
        bool animating = false;
        char cur[4] = "00";                  // value shown / being flipped to
    };
    static constexpr int kClockCardCount = 2;
    void SetFlipCardText(int index, const char* text, bool animate);
    void FinishFlipCard(FlipCard& card);
    void ApplyFlipCardFrame(FlipCard& card, int32_t value);
    static void OnClockFlipAnim(void* var, int32_t value);

    // ---- alarms (inside the clock app) ----
    struct Alarm {
        uint8_t hour = 7;
        uint8_t minute = 0;
        uint8_t enabled = 1;
        uint8_t repeat = 1;   // 0 = once, 1 = daily, 2 = weekdays
    };
    static constexpr int kMaxAlarms = 4;
    static constexpr int kAlarmSnoozeMinutes = 5;
    static constexpr int kAlarmSnoozeMax = 3;
    static constexpr int kAlarmRingTimeoutS = 180;
    void LoadAlarms();
    void SaveAlarms();
    void RefreshAlarmListLocked();
    void UpdateAlarmEditUi();
    void ShowAlarmListLocked();
    void ShowAlarmEditLocked(int index, bool is_new);
    void ShowAlarmRingLocked();
    void CommitAlarmEditLocked();
    void ToggleAlarmLocked(int index);
    void CheckAlarmsTick();
    void FireAlarm(int index, bool is_snooze);
    void DismissAlarmLocked(bool restore_page);
    void SnoozeAlarmLocked();
    void StopAlarmPulseLocked();
    void RestorePageAfterAlarmLocked();
    bool AlarmTimeSynced() const;
    bool AlarmNextOccurrence(const Alarm& alarm, time_t from, time_t* out) const;
    void StopAlarmHold();
    static void OnAlarmHoldDelay(lv_timer_t* timer);
    static void OnAlarmHoldRepeat(lv_timer_t* timer);
    static void OnRingPulseAnim(void* var, int32_t value);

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

    // Desk stage channels (P4): a 1.5 s hold on the stage opens the channel
    // picker (eyes / pixel theme); short tap pokes the stage. The chosen
    // channel persists in NVS under the "desk" namespace.
    static void OnStageLongPress(lv_timer_t* timer);
    static void OnStageBarHide(lv_timer_t* timer);
    void StopStageLongPress();
    void StopStageBarHideTimer();
    void HideStageBarLocked();
    void SelectStageChannelLocked(int channel);
    void TapStageLocked();
    void SaveStageStateLocked();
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
    // Recycled-row scrolling list: pool rows are repositioned to the visible
    // slice as the view scrolls, so any number of recordings costs 6 widgets.
    void UpdateRecorderListRowsLocked();
    int RecorderRowAt(int x, int y) const;
    static void OnRecListScroll(lv_event_t* e);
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
    lv_obj_t* clock_date_ = nullptr;
    FlipCard clock_cards_[kClockCardCount];
    lv_obj_t* clock_sec_fill_ = nullptr;     // second progress fill inside the track
    lv_obj_t* clock_alarm_pill_ = nullptr;   // alarm entry pill (also the hotspot)
    lv_obj_t* clock_alarm_label_ = nullptr;
    int clock_last_min_key_ = -1;            // HH*60+MM last painted on the face
    int clock_last_day_ = -1;
    esp_timer_handle_t clock_timer_ = nullptr;

    // alarm state
    Alarm alarms_[kMaxAlarms];
    int alarm_count_ = 0;
    lv_obj_t* alarm_list_screen_ = nullptr;
    lv_obj_t* alarm_edit_screen_ = nullptr;
    lv_obj_t* alarm_ring_screen_ = nullptr;
    MiniEyesBar* alarm_list_eyes_ = nullptr;
    MiniEyesBar* alarm_edit_eyes_ = nullptr;
    lv_obj_t* alarm_warn_label_ = nullptr;
    lv_obj_t* alarm_empty_label_ = nullptr;
    lv_obj_t* alarm_row_[kMaxAlarms] = {};
    lv_obj_t* alarm_row_time_[kMaxAlarms] = {};
    lv_obj_t* alarm_row_repeat_[kMaxAlarms] = {};
    lv_obj_t* alarm_row_switch_[kMaxAlarms] = {};
    lv_obj_t* alarm_row_knob_[kMaxAlarms] = {};
    lv_obj_t* alarm_edit_hour_label_ = nullptr;
    lv_obj_t* alarm_edit_min_label_ = nullptr;
    lv_obj_t* alarm_edit_pill_[3] = {};
    lv_obj_t* alarm_edit_pill_label_[3] = {};
    lv_obj_t* alarm_edit_delete_ = nullptr;
    lv_obj_t* alarm_ring_halo_ = nullptr;
    lv_obj_t* alarm_ring_time_ = nullptr;
    int alarm_edit_index_ = -1;
    bool alarm_edit_is_new_ = false;
    int alarm_edit_hour_ = 7;
    int alarm_edit_min_ = 0;
    int alarm_edit_repeat_ = 1;
    bool alarm_ringing_ = false;
    int alarm_ring_hour_ = 7;
    int alarm_ring_min_ = 30;
    int64_t alarm_ring_start_us_ = 0;
    int alarm_ring_chime_tick_ = -1;
    int alarm_snooze_count_ = 0;
    int64_t alarm_snooze_deadline_ = 0;      // epoch seconds; 0 = none
    int64_t alarm_last_fire_key_ = -1;       // minute key of the last ring
    Page alarm_return_page_ = Page::kLauncher;
    // hold-to-repeat for the hour/minute steppers on the edit page
    lv_timer_t* alarm_hold_delay_ = nullptr;
    lv_timer_t* alarm_hold_repeat_ = nullptr;
    int alarm_hold_data_ = 0;
    bool alarm_hold_fired_ = false;
    std::function<void()> on_return_home_;
    bool initialized_ = false;

    // pomodoro members
    lv_obj_t* pomo_screen_ = nullptr;
    lv_obj_t* pomo_settings_ = nullptr;
    MiniEyesBar* pomo_eyes_ = nullptr;
    MiniEyesBar* pomo_settings_eyes_ = nullptr;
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
    std::function<void()> on_alarm_sound_;
    std::function<void()> on_wake_;
    std::function<void()> on_recorder_enter_;
    std::function<void()> on_recorder_exit_;

    // recorder app
    lv_obj_t* rec_list_screen_ = nullptr;
    lv_obj_t* rec_rec_screen_ = nullptr;
    lv_obj_t* rec_detail_screen_ = nullptr;
    lv_obj_t* rec_name_screen_ = nullptr;
    MiniEyesBar* rec_list_eyes_ = nullptr;
    MiniEyesBar* rec_rec_eyes_ = nullptr;
    MiniEyesBar* rec_detail_eyes_ = nullptr;
    MiniEyesBar* rec_name_eyes_ = nullptr;
    lv_obj_t* rec_storage_label_ = nullptr;
    lv_obj_t* rec_empty_label_ = nullptr;
    int rec_empty_hint_kind_ = -1;  // cached empty-list hint variant
    lv_obj_t* rec_count_label_ = nullptr;
    static constexpr int kRecPoolRows = 6;  // visible rows + one partially clipped
    lv_obj_t* rec_list_view_ = nullptr;     // scrollable viewport
    lv_obj_t* rec_list_content_ = nullptr;  // sized to n * kRecRowH for the scroll range
    lv_obj_t* rec_row_[kRecPoolRows] = {};
    lv_obj_t* rec_row_name_[kRecPoolRows] = {};
    lv_obj_t* rec_row_meta_[kRecPoolRows] = {};
    int rec_row_pool_idx_[kRecPoolRows] = {};
    int rec_row_pressed_ = -1;      // item index highlighted under the finger
    int rec_list_scroll_base_ = 0;  // scroll offset when the touch started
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

    // desk (main page): top bar + stage (eyes channel) + bubble + 4-key dock
    struct DockKey {
        lv_obj_t* base = nullptr;   // deep-side block under the face
        lv_obj_t* face = nullptr;   // rim box, flattens 48 -> 50 when pressed
        lv_obj_t* icon = nullptr;
        lv_obj_t* label = nullptr;
        int action = 0;
        int base_x = 0;
        int base_y = 0;
    };
    DockKey dock_keys_[kDockKeyCount];
    StageManager* stage_ = nullptr;
    lv_obj_t* desk_water_ = nullptr;   // droplet pill in the top bar -> water page
    lv_obj_t* desk_ai_pill_ = nullptr;        // conversation status capsule (top bar)
    lv_obj_t* desk_ai_pill_label_ = nullptr;
    int dock_pressed_key_ = -1;        // -1 when no key is held down
    bool stage_pressed_ = false;       // finger went down on the stage box
    lv_timer_t* stage_long_timer_ = nullptr;  // 1.5 s hold on the stage -> channel bar
    bool stage_long_fired_ = false;           // hold completed: swallow the release
    bool stage_bar_dismiss_ = false;          // press began while the channel bar was open
    int stage_bar_pressed_ = -1;              // channel pill under the finger, -1 none
    lv_timer_t* stage_bar_hide_timer_ = nullptr;  // auto-dismiss for the channel bar
    lv_timer_t* desk_open_timer_ = nullptr;  // delays page switch for the bounce
    int desk_pending_action_ = 0;
    int desk_pending_data_ = 0;
    // Desk top bar shows the live time/date; cached so the labels are only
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
    MiniEyesBar* water_eyes_ = nullptr;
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
    bool desk_ai_ = false;              // voice conversation runs on the desk stage
    AiPhase ai_phase_ = AiPhase::kListening;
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
