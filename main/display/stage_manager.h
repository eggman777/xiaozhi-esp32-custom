#ifndef STAGE_MANAGER_H
#define STAGE_MANAGER_H

#include <lvgl.h>

#include "eye_face.h"

// The "stage" at the top of the desk main screen (x 12..228, y 30..152).
// P1 ships the eyes channel only: it embeds the same EyeFace widget used by
// the voice-assistant page (idle director, blinks, glances, emotions), scaled
// to the stage box. Later channels (photo / pixel art) plug in behind the
// same object. EyeFace already skips rendering while its screen is hidden, so
// StageManager owns no timer of its own.
class StageManager {
public:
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

    // Poke reaction (tap on the stage): the same tap combo the assistant page
    // has always had - 1 tap happy, 2 taps confused, 3 taps angry, easing back
    // to idle by itself.
    void Poke();

    lv_obj_t* root() const { return stage_; }

private:
    lv_obj_t* stage_ = nullptr;
    EyeFace eyes_;
    lv_obj_t* bubble_box_ = nullptr;
    lv_obj_t* bubble_label_ = nullptr;

    // Tap combo state for Poke().
    uint32_t tap_count_ = 0;
    uint32_t tap_last_ms_ = 0;
};

#endif  // STAGE_MANAGER_H
