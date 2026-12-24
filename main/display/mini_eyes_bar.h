#ifndef MINI_EYES_BAR_H
#define MINI_EYES_BAR_H

#include <lvgl.h>

#include "eye_face.h"

/**
 * 32px page header shared by the secondary app pages.
 *
 * Draws a hairline along the bottom and a scaled-down copy of the desk eyes in
 * the middle, so every app screen is still watched over by the same little
 * character. The page itself owns the title on the left and any header
 * controls on the right; a 14px label plus the colour-matched mini eyes leave
 * x 14..100 and x 146..236 free for them.
 */
class MiniEyesBar {
public:
    /**
     * The eyes are drawn as solid shapes and their eyelids are painted in the
     * background colour, so pass the actual page colours: `ink` for the eyes
     * and `bg` for the page behind them (also used by the blink/lid masks).
     */
    void Build(lv_obj_t* screen, uint32_t ink, uint32_t bg, uint32_t line_color);

    /** Same face API as the desk stage (React / SetEmotion / LookAt ...). */
    EyeFace& eyes() { return eyes_; }

    lv_obj_t* obj() const { return bar_; }

private:
    lv_obj_t* bar_ = nullptr;
    lv_obj_t* line_ = nullptr;
    EyeFace eyes_;
};

#endif  // MINI_EYES_BAR_H
