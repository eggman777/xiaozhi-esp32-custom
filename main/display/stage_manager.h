#ifndef STAGE_MANAGER_H
#define STAGE_MANAGER_H

#include <lvgl.h>

#include <cstdint>

#include "eye_face.h"

// The "stage" at the top of the desk main screen (x 12..228, y 30..152).
// It embeds the same EyeFace widget used by the voice-assistant page (idle
// director, blinks, glances, emotions) and owns the one-line bubble under it.
//
// P2 gives the stage a tiny event bus:
//  - Emit(priority, text, ms, mood): app -> stage messages. Higher priority
//    takes over at once; lower priority waits in a small queue and plays when
//    the current line expires. Events posted while the desk is covered by an
//    app page stay queued and play as soon as the desk is shown again.
//  - SetStatusLine(text): persistent line (pomodoro countdown) that replaces
//    the idle rotation whenever no event is on screen.
//  - Idle: a short list of character lines rotates while the desk is on screen.
// EyeFace and the bubble timer both skip work while the desk screen is hidden.
class StageManager {
public:
    // Priority levels for bubble events.
    enum Priority : uint8_t {
        kPriNormal = 2,  // app results, poke reply
        kPriHigh = 3,    // phase finished, alarm dismissed
    };

    StageManager() = default;
    ~StageManager() = default;

    StageManager(const StageManager&) = delete;
    StageManager& operator=(const StageManager&) = delete;

    // Creates the stage box, its EyeFace and the bubble pill below it as
    // children of `parent`. Stage occupies (x, y, w, h); the bubble sits at
    // y = 157, centred on the 240px screen.
    void Build(lv_obj_t* parent, int x, int y, int w, int h);

    // One-line bubble under the stage (the character's voice).
    void SetBubble(const char* text);

    // Posts an event line. duration_ms = 0 uses a default (~2.6 s). `mood`
    // optionally triggers an EyeFace reaction ("happy"/"confused"/"angry").
    void Emit(uint8_t priority, const char* text, uint32_t duration_ms = 0,
              const char* mood = nullptr);

    // Persistent line shown in place of the idle rotation (pomodoro countdown).
    // An empty string clears it. Ignored while a higher-priority event shows,
    // and applied as soon as that event ends.
    void SetStatusLine(const char* text);

    // Poke reaction (tap on the stage): the same tap combo the assistant page
    // has always had - 1 tap happy, 2 taps confused, 3 taps angry - with a
    // matching reply in the bubble.
    void Poke();

    // ---- desk AI chat mode (voice assistant runs on the desk stage) ----
    // While on: the bubble becomes a fixed-width strip under the stage (one
    // line, long sentences scroll), the idle rotation / status line / queued
    // app events are frozen, and the eyes follow the conversation emotion.
    void SetAiMode(bool on);
    bool IsAiMode() const { return ai_mode_; }
    // Shows one dialogue line: role "user" is tinted lighter, "assistant" /
    // anything else uses the normal ink. An empty text resets the strip to
    // the listening hint (used when a new turn starts).
    void AiMessage(const char* role, const char* text);
    // Conversation emotion forwarded to the eyes ("neutral" -> idle,
    // "listening" / "speaking" / "happy" / "angry" ... as EyeFace names).
    void AiEmotion(const char* emotion);

    lv_obj_t* root() const { return stage_; }

private:
    static constexpr int kTextMax = 128;
    static constexpr int kQueueMax = 4;

    struct Pending {
        uint8_t priority = 0;
        uint32_t duration_ms = 0;
        char text[kTextMax] = "";
        char mood[12] = "";
    };

    static void OnTick(lv_timer_t* timer);
    void Tick();
    void StartEvent(const Pending& ev, uint32_t now);
    void Enqueue(const Pending& ev);
    void ApplyBubble(const char* text);
    void ApplyAiBubbleStyle(bool on);
    void LayoutAiBubble();
    void StopAiScroll();
    static void OnAiScroll(void* var, int32_t value);

    lv_obj_t* stage_ = nullptr;
    EyeFace eyes_;
    lv_obj_t* bubble_box_ = nullptr;
    lv_obj_t* bubble_label_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    lv_anim_t ai_scroll_;

    // Tap combo state for Poke().
    uint32_t tap_count_ = 0;
    uint32_t tap_last_ms_ = 0;

    // Bubble state.
    char shown_[kTextMax] = "";       // text currently painted on the label
    char status_line_[kTextMax] = ""; // persistent status (pomodoro countdown)
    Pending active_;
    bool event_active_ = false;
    uint32_t event_until_ms_ = 0;
    Pending queue_[kQueueMax];
    int queue_count_ = 0;
    int idle_idx_ = 0;
    uint32_t idle_last_ms_ = 0;
    bool ai_mode_ = false;
};

#endif  // STAGE_MANAGER_H
