#ifndef EYE_FACE_H
#define EYE_FACE_H

#include <lvgl.h>

#include <atomic>
#include <cstdint>

/**
 * Procedural "two eyes" widget for the round/square LCD boards.
 *
 * The shapes are scalars, not images: every mood is a set of eight numbers
 * (dx, dy, w, h, tilt, lid, lid_tilt, arc, spin) that are interpolated frame to
 * frame, so going from idle to happy is a morph rather than a sprite swap.
 * Everything is drawn with lv_draw_rect / line / triangle / arc inside
 * LV_EVENT_DRAW_MAIN, so it coexists with the normal chat UI on the same
 * LVGL screen - no second renderer, no framebuffer push.
 *
 * The look was tuned offline first; see eye_preview/ in the repo root for the
 * 240x240 parameter sweep and the animation preview.
 */
class EyeFace {
public:
    /** Screen geometry. Defaults target the 240x240 panel with a bold layout. */
    struct Layout {
        float scale = 0.72f;    // eye size relative to the 76x150 design units
        float half = 48.0f;     // half the distance between the two eye centres
        int center_y = 104;     // eye centre measured from the top of the widget
        float squash = 1.0f;    // <1 pulls h toward w (rounder); 1.0 keeps 76:150
        // Render cadence in ms. Full-size eyes run at 50 fps; the 32px header
        // eyes are tiny enough that 30 fps looks the same and saves bus time.
        uint32_t frame_ms = 20;
    };

    EyeFace() = default;
    ~EyeFace();
    EyeFace(const EyeFace&) = delete;
    EyeFace& operator=(const EyeFace&) = delete;

    /** Must be called on the LVGL task, with the display lock held. */
    void Create(lv_obj_t* parent, const Layout& layout);

    /** Maps a xiaozhi emotion name (or device state) onto a mood. */
    bool SetEmotion(const char* emotion);

    /**
     * Transient reaction: holds `name` for duration_ms and then eases back to
     * idle by itself. Used by touch gestures and the idle director. Refused
     * while a conversation-driven emotion owns the face (reaction not active and
     * mood is not idle); any later SetEmotion cancels a pending reaction.
     */
    bool React(const char* name, uint32_t duration_ms);

    /** Accelerometer tilt in the -1..1 range; consumed by the render timer. */
    void SetTilt(float x, float y);

    /**
     * Glances towards a direction for about a second, then eases back. `dir` is
     * -1 (left) to +1 (right), `strength` scales how far the eyes travel. This is
     * an event, not a state: it also schedules a blink so the turn reads as
     * "I heard that" rather than the eyes sliding on their own. Pass
     * blink=false for a drag-follow look, where a forced blink every move would
     * chain into a constant fluttering.
     */
    void LookAt(float dir, float strength = 1.0f, bool blink = true);

    /** Eye ink and the colour painted over it for eyelids. Theme dependent. */
    void SetColors(lv_color_t eye, lv_color_t bg);

    void SetLayout(const Layout& layout);

    lv_obj_t* obj() const { return obj_; }

private:
    enum class Mood : uint8_t {
        kIdle, kListening, kThinking, kSpeaking, kHappy, kExcited,
        kCurious, kConfused, kAngry, kSurprised, kSad, kSleepy, kDizzy,
    };

    struct Shape {
        float dx = 0, dy = 0;
        float w = 76.0f, h = 150.0f;
        float tilt = 0, lid = 0, lid_tilt = 0, arc = 0, spin = 0;
    };

    struct Face {
        Shape left, right;
    };

    /** Integer geometry of one eye, compared frame to frame to skip redraws. */
    struct Geom {
        int32_t cx = 0, cy = 0, w = 0, h = 0, tilt10 = 0, body_opa = 0;
        int32_t lid_on = 0, lid_l = 0, lid_r = 0, lid_opa = 0;
        int32_t swirl_opa = 0, swirl_d = 0, swirl_rot = 0;
        int32_t cap_opa = 0, cap_d = 0, cap_w = 0, cap_cy = 0, cap_up = 0, cap_rot = 0;
        lv_area_t box{0, 0, -1, -1};

        bool operator==(const Geom& o) const
        {
            return cx == o.cx && cy == o.cy && w == o.w && h == o.h && tilt10 == o.tilt10 &&
                   body_opa == o.body_opa && lid_on == o.lid_on && lid_l == o.lid_l &&
                   lid_r == o.lid_r && lid_opa == o.lid_opa && swirl_opa == o.swirl_opa &&
                   swirl_d == o.swirl_d &&
                   swirl_rot == o.swirl_rot && cap_opa == o.cap_opa && cap_d == o.cap_d &&
                   cap_w == o.cap_w && cap_cy == o.cap_cy && cap_up == o.cap_up &&
                   cap_rot == o.cap_rot && box.x1 == o.box.x1 && box.y1 == o.box.y1 &&
                   box.x2 == o.box.x2 && box.y2 == o.box.y2;
        }
    };

    static Shape Mirror(Shape s);
    static Shape Mix(const Shape& a, const Shape& b, float k);
    static Face FaceFor(Mood mood, float t, float squash);
    static float Ease(float dt_ms, float rate);

    Geom ComputeEye(const Shape& s, float home_x, float blink, uint32_t now, int index) const;
    static void DrawEye(lv_layer_t* layer, const Geom& g, int32_t ox, int32_t oy,
                        lv_color_t eye, lv_color_t bg);

    static bool ParseMood(const char* name, Mood& out);
    float BlinkFactor(uint32_t now);
    void UpdateGaze(float dt);
    void DirectIdle(uint32_t now);
    void StartSlowBlink(uint32_t now);
    void Render();

    static void OnDraw(lv_event_t* e);
    static void OnTimer(lv_timer_t* timer);

    lv_obj_t* obj_ = nullptr;
    lv_timer_t* timer_ = nullptr;
    Layout layout_{};

    Face face_{};
    Geom geom_[2];
    Mood mood_ = Mood::kIdle;

    // Transient reaction (touch / idle director). While reaction_until_ is set,
    // the mood belongs to the reaction and eases back to idle when it expires.
    // reaction_until_ == 0 with mood_ != kIdle means the conversation owns it.
    uint32_t reaction_until_ = 0;
    Mood reaction_mood_ = Mood::kIdle;

    // Idle director: a small random act every few seconds while nothing else is
    // happening, so the face never looks frozen.
    uint32_t next_act_ = 0;
    int8_t last_act_ = -1;
    uint32_t zoom_until_ = 0;
    float zoom_ = 1.0f;
    bool slow_blink_ = false;

    lv_color_t eye_color_ = lv_color_white();
    lv_color_t bg_color_ = lv_color_black();

    uint32_t last_tick_ = 0;

    // Blink: quick close, short hold, slower open; occasionally twice in a row.
    uint32_t next_blink_ = 2500;
    uint32_t blink_start_ = 0;
    bool blinking_ = false;
    bool double_blink_ = false;

    // Small idle glances, combined with tilt.
    uint32_t next_glance_ = 1500;
    float glance_x_ = 0, glance_y_ = 0;
    float gaze_x_ = 0, gaze_y_ = 0;

    // Sound-triggered glance: decays on its own, so it never becomes a state.
    std::atomic<float> look_x_{0};
    uint32_t look_until_ = 0;

    std::atomic<float> tilt_x_{0};
    std::atomic<float> tilt_y_{0};
};

#endif  // EYE_FACE_H
