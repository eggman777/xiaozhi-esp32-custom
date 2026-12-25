#include "eye_face.h"

#include <esp_log.h>
#include <esp_random.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#include "audio/sound_direction.h"

static const char* TAG = "EyeFace";

namespace {

constexpr uint32_t kFrameMs = 20;
constexpr uint32_t kBlinkCloseMs = 70;
constexpr uint32_t kBlinkHoldMs = 30;
constexpr uint32_t kBlinkOpenMs = 140;
// Deliberate slow blink used by the idle director: reads as a relaxed sigh
// rather than the quick saccade blink.
constexpr uint32_t kSlowBlinkCloseMs = 340;
constexpr uint32_t kSlowBlinkHoldMs = 160;
constexpr uint32_t kSlowBlinkOpenMs = 460;
constexpr float kBlinkMin = 0.06f;

// Idle director: how often a micro act is considered, how likely one is to
// happen at each roll, and how far the face leans in on a "peek closer".
constexpr uint32_t kActGapMinMs = 2500;
constexpr uint32_t kActGapMaxMs = 6500;
constexpr uint32_t kActChancePct = 60;
constexpr uint32_t kPeekHoldMs = 520;
constexpr float kPeekZoom = 1.06f;

inline float Wave(float t, float hz, float phase = 0.0f)
{
    return sinf((t * hz + phase) * 6.2831853f);
}

inline float Clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

inline int32_t Roundi(float v)
{
    return static_cast<int32_t>(lroundf(v));
}

}  // namespace

// ---------------------------------------------------------------- helpers
EyeFace::Shape EyeFace::Mirror(Shape s)
{
    s.dx = -s.dx;
    s.tilt = -s.tilt;
    s.lid_tilt = -s.lid_tilt;
    return s;
}

EyeFace::Shape EyeFace::Mix(const Shape& a, const Shape& b, float k)
{
    Shape s;
    s.dx = a.dx + (b.dx - a.dx) * k;
    s.dy = a.dy + (b.dy - a.dy) * k;
    s.w = a.w + (b.w - a.w) * k;
    s.h = a.h + (b.h - a.h) * k;
    s.tilt = a.tilt + (b.tilt - a.tilt) * k;
    s.lid = a.lid + (b.lid - a.lid) * k;
    s.lid_tilt = a.lid_tilt + (b.lid_tilt - a.lid_tilt) * k;
    s.arc = a.arc + (b.arc - a.arc) * k;
    s.spin = a.spin + (b.spin - a.spin) * k;
    return s;
}

float EyeFace::Ease(float dt_ms, float rate)
{
    return 1.0f - expf(-dt_ms * 0.001f * rate);
}

EyeFace::Face EyeFace::FaceFor(Mood mood, float t, float squash)
{
    Shape l;  // left eye; the right one is either mirrored or tweaked separately
    Face f;

    switch (mood) {
        case Mood::kListening:
            l.w = 82;
            l.h = 140 + 6 * Wave(t, 0.9f);
            l.tilt = -4;
            l.dy = -4;
            f = {l, Mirror(l)};
            f.right.h = 140 - 6 * Wave(t, 0.9f);
            break;
        case Mood::kThinking:
            l.w = 80;
            l.h = 124;
            l.dx = -16 + 6 * Wave(t, 0.25f);
            l.dy = -18;
            f = {l, l};
            f.right.h = 108;
            f.right.lid = 0.18f;
            f.right.lid_tilt = -8;
            break;
        case Mood::kSpeaking:
            l.w = 80 - 3 * Wave(t, 5.3f);
            l.h = 136 + 9 * Wave(t, 5.3f) + 5 * Wave(t, 3.1f, 0.3f);
            f = {l, l};
            break;
        case Mood::kHappy:
            l.arc = 1;
            l.w = 104;
            l.h = 104;
            l.dy = 8 + 4 * fabsf(Wave(t, 1.6f));
            l.tilt = -6;
            f = {l, Mirror(l)};
            break;
        case Mood::kExcited:
            l.w = 94;
            l.h = 156;
            l.dy = -6 - 6 * fabsf(Wave(t, 2.4f));
            f = {l, l};
            break;
        case Mood::kCurious:
            l.w = 86;
            l.h = 166;
            l.tilt = -6;
            l.dy = -6;
            f = {l, l};
            f.right.w = 70;
            f.right.h = 112;
            f.right.lid = 0.12f;
            break;
        case Mood::kConfused:
            l.w = 80;
            l.h = 140 + 10 * Wave(t, 0.6f);
            l.tilt = 8;
            f = {l, l};
            f.right.w = 72;
            f.right.h = 104 - 8 * Wave(t, 0.6f);
            f.right.tilt = -5;
            f.right.dy = -14;
            break;
        case Mood::kAngry:
            l.w = 96;
            l.h = 110;
            l.dy = 4;
            l.lid = 0.40f;
            l.lid_tilt = 22;  // inner edge lower
            f = {l, Mirror(l)};
            break;
        case Mood::kSurprised:
            l.w = l.h = 118 + 4 * Wave(t, 1.2f);
            l.dy = -10;
            f = {l, l};
            break;
        case Mood::kSad:
            l.w = 86;
            l.h = 108;
            l.dy = 20 + 3 * Wave(t, 0.4f);
            l.lid = 0.3f;
            l.lid_tilt = -14;  // outer edge lower
            f = {l, Mirror(l)};
            break;
        case Mood::kSleepy:
            l.arc = -1;
            l.w = 112;
            l.h = 112;
            l.dy = 26 + 4 * Wave(t, 0.22f);
            l.tilt = 4;
            f = {l, Mirror(l)};
            break;
        case Mood::kDizzy:
            l.w = l.h = 108;
            l.spin = 1;
            l.dx = 7 * Wave(t, 0.9f);
            l.dy = 7 * Wave(t, 0.9f, 0.25f);
            f = {l, l};
            f.right.dx = -l.dx;
            break;
        case Mood::kIdle:
        default:
            l.h = 150 + 3 * Wave(t, 0.3f);
            l.dy = 2 * Wave(t, 0.17f);
            f = {l, l};
            break;
    }

    if (squash < 0.999f) {
        for (Shape* s : {&f.left, &f.right}) {
            if (s->h > s->w) {
                s->h = s->w * (1.0f + (s->h / s->w - 1.0f) * squash);
            }
        }
    }
    return f;
}

// ------------------------------------------------------------- geometry
EyeFace::Geom EyeFace::ComputeEye(const Shape& s, float home_x, float blink, uint32_t now,
                                  int index) const
{
    Geom g;
    // zoom_ is the director's "peek closer" lean-in; 1.0 at rest.
    const float scale = layout_.scale * zoom_;
    const float arc_weight = std::min(1.0f, fabsf(s.arc));
    // Staggered hand-off: the pill retracts during the first half of the blend and
    // the arc only opens during the second half. Any overlap between the two puts
    // a horizontal bar (or, with alpha, a double image) on screen mid-transition.
    const float body_scale = Clampf(1.0f - 2.0f * arc_weight, 0.0f, 1.0f);
    const float arc_grow = Clampf(2.0f * arc_weight - 1.0f, 0.0f, 1.0f);

    g.cx = Roundi(home_x + (s.dx + gaze_x_ * 34) * scale);
    g.cy = Roundi(static_cast<float>(layout_.center_y) + (s.dy + gaze_y_ * 26) * scale);

    int32_t x1 = g.cx, y1 = g.cy, x2 = g.cx, y2 = g.cy;
    auto grow = [&](int32_t l, int32_t t, int32_t r, int32_t b) {
        x1 = std::min(x1, l);
        y1 = std::min(y1, t);
        x2 = std::max(x2, r);
        y2 = std::max(y2, b);
    };

    if (body_scale >= 0.03f) {
        // Both axes shrink, so the pill disappears as a dot rather than as a wide
        // line. A collapsing line reads as a strobe; a vanishing dot reads as
        // nothing at all.
        g.w = std::max<int32_t>(4, Roundi(s.w * scale * body_scale));
        g.h = std::max<int32_t>(4, Roundi(s.h * scale * blink * body_scale));
        g.body_opa = 255;
        g.tilt10 = g.h > g.w ? Roundi(s.tilt * 10) : 0;
        // A tilted body is drawn as a round-capped thick line; the reach covers both.
        const int32_t reach = std::max(g.w, g.h) / 2 + 2;
        grow(g.cx - reach, g.cy - reach, g.cx + reach, g.cy + reach);

        if (s.lid >= 0.01f) {
            const float edge = g.cy - g.h / 2.0f + s.lid * g.h;
            const float slope = tanf(s.lid_tilt * 0.0174533f) * g.w / 2;
            g.lid_on = 1;
            g.lid_l = Roundi(edge - slope);
            g.lid_r = Roundi(edge + slope);
            // Fade the wedge in over the first 10% of the lid travel so a budding
            // lid does not bite a hard notch out of the eye in a single frame.
            g.lid_opa = Roundi(255 * std::min(1.0f, s.lid * 10.0f));
        }

        const int32_t d = std::min(g.w, g.h);
        if (s.spin >= 0.05f && d >= 20) {
            g.swirl_opa = Roundi(255 * s.spin);
            g.swirl_d = d;
            g.swirl_rot = static_cast<int32_t>(now * 0.42f) % 360 + index * 90;
        }
    }

    if (arc_grow >= 0.03f) {
        g.cap_up = s.arc > 0 ? 1 : 0;
        g.cap_opa = 255;
        // Grow the arc instead of fading it: at 3% it is a 6 px dot at the eye
        // centre, so it opens out of the spot where the pill just collapsed
        // rather than appearing as a finished smile.
        g.cap_d = std::max<int32_t>(6, Roundi(s.w * scale * arc_grow));
        g.cap_w = std::max<int32_t>(3, Roundi(g.cap_d * (g.cap_up ? 0.22f : 0.085f)));
        g.cap_cy = g.cy + Roundi(g.cap_d * (g.cap_up ? 0.22f : -0.28f) * arc_grow);
        g.cap_rot = Roundi(s.tilt);
        const int32_t r = g.cap_d / 2 + 2;
        grow(g.cx - r, g.cap_cy - r, g.cx + r, g.cap_cy + r);
    }

    g.box = {x1 - 1, y1 - 1, x2 + 1, y2 + 1};
    return g;
}

// ------------------------------------------------------------- drawing
void EyeFace::DrawEye(lv_layer_t* layer, const Geom& g, int32_t ox, int32_t oy,
                      lv_color_t eye, lv_color_t bg)
{
    const int32_t cx = ox + g.cx;
    const int32_t cy = oy + g.cy;

    if (g.body_opa > 0) {
        if (g.tilt10 == 0) {
            lv_draw_rect_dsc_t body;
            lv_draw_rect_dsc_init(&body);
            body.bg_color = eye;
            body.bg_opa = static_cast<lv_opa_t>(g.body_opa);
            body.radius = LV_RADIUS_CIRCLE;
            const lv_area_t area = {cx - g.w / 2, cy - g.h / 2, cx - g.w / 2 + g.w - 1,
                                    cy - g.h / 2 + g.h - 1};
            lv_draw_rect(layer, &body, &area);
        } else {
            // Tilted pill: a thick line with round ends along the eye's long axis.
            const float a = g.tilt10 * 0.00174533f;
            const float half = (g.h - g.w) / 2.0f;
            lv_draw_line_dsc_t line;
            lv_draw_line_dsc_init(&line);
            line.color = eye;
            line.opa = static_cast<lv_opa_t>(g.body_opa);
            line.width = g.w;
            line.round_start = 1;
            line.round_end = 1;
            line.p1 = {static_cast<lv_value_precise_t>(cx - sinf(a) * half),
                       static_cast<lv_value_precise_t>(cy + cosf(a) * half)};
            line.p2 = {static_cast<lv_value_precise_t>(cx + sinf(a) * half),
                       static_cast<lv_value_precise_t>(cy - cosf(a) * half)};
            lv_draw_line(layer, &line);
        }

        if (g.lid_on) {
            // Wedge painted in the background colour over the top of the eye; its
            // lower edge is the lid line. Reach is deliberately larger than the
            // body's: the wedge has to sit clear of the eye's antialiased top row,
            // otherwise a hairline of the eye survives above the lid.
            const int32_t reach = std::max(g.w, g.h) / 2 + 6;
            const float l = static_cast<float>(cx - reach);
            const float r = static_cast<float>(cx + reach);
            const float top = static_cast<float>(cy - reach);
            const float k = static_cast<float>(g.lid_r - g.lid_l) / std::max<int32_t>(1, g.w);
            // lid_l / lid_r are widget-local (ComputeEye works in local
            // coordinates); shift them by oy like cx/cy above, otherwise a face
            // nested in a container (the desk stage at y=30) paints its lid
            // wedge 30px too high and the eye reads as a round blob.
            const float yl = static_cast<float>(oy + g.lid_l) - k * (reach - g.w / 2);
            const float yr = static_cast<float>(oy + g.lid_r) + k * (reach - g.w / 2);

            lv_draw_triangle_dsc_t tri;
            lv_draw_triangle_dsc_init(&tri);
            tri.color = bg;
            tri.opa = static_cast<lv_opa_t>(g.lid_opa);
            // Split along the diagonal from the top-left corner to the right end of
            // the lid line. The halves overlap that diagonal by one pixel: two AA
            // triangles meeting edge to edge leave the shared edge under-covered,
            // which paints a thin bright line across the top of each eye.
            tri.p[0] = {static_cast<lv_value_precise_t>(l),
                        static_cast<lv_value_precise_t>(top)};
            tri.p[1] = {static_cast<lv_value_precise_t>(r),
                        static_cast<lv_value_precise_t>(top)};
            tri.p[2] = {static_cast<lv_value_precise_t>(r),
                        static_cast<lv_value_precise_t>(yr)};
            lv_draw_triangle(layer, &tri);
            tri.p[0] = {static_cast<lv_value_precise_t>(l),
                        static_cast<lv_value_precise_t>(top - 1)};
            tri.p[1] = {static_cast<lv_value_precise_t>(r),
                        static_cast<lv_value_precise_t>(yr)};
            tri.p[2] = {static_cast<lv_value_precise_t>(l),
                        static_cast<lv_value_precise_t>(yl)};
            lv_draw_triangle(layer, &tri);
        }

        if (g.swirl_opa > 0) {
            lv_draw_arc_dsc_t arc;
            lv_draw_arc_dsc_init(&arc);
            arc.color = bg;
            arc.opa = static_cast<lv_opa_t>(g.swirl_opa);
            arc.center = {static_cast<lv_value_precise_t>(cx),
                          static_cast<lv_value_precise_t>(cy)};
            arc.width = std::max<int32_t>(3, g.swirl_d / 11);
            arc.rounded = 1;
            for (int r = 0; r < 2; ++r) {
                const int32_t turn = r ? 360 - g.swirl_rot % 360 : g.swirl_rot;
                arc.radius = static_cast<lv_value_precise_t>(g.swirl_d * (r ? 0.2f : 0.37f));
                arc.start_angle = turn;
                arc.end_angle = turn + (r ? 220 : 260);
                lv_draw_arc(layer, &arc);
            }
        }
    }

    if (g.cap_opa > 0) {
        lv_draw_arc_dsc_t arc;
        lv_draw_arc_dsc_init(&arc);
        arc.color = eye;
        arc.opa = static_cast<lv_opa_t>(g.cap_opa);
        arc.center = {static_cast<lv_value_precise_t>(cx),
                      static_cast<lv_value_precise_t>(oy + g.cap_cy)};
        arc.radius = static_cast<lv_value_precise_t>(g.cap_d / 2.0f);
        arc.width = g.cap_w;
        arc.rounded = 1;
        arc.start_angle = (g.cap_up ? 182 : 32) + g.cap_rot;
        arc.end_angle = (g.cap_up ? 358 : 148) + g.cap_rot;
        lv_draw_arc(layer, &arc);
    }
}

// --------------------------------------------------------------- runtime
void EyeFace::Create(lv_obj_t* parent, const Layout& layout)
{
    if (obj_ != nullptr) {
        return;
    }
    layout_ = layout;
    face_ = FaceFor(Mood::kIdle, 0, layout_.squash);

    obj_ = lv_obj_create(parent);
    lv_obj_remove_style_all(obj_);
    lv_obj_set_size(obj_, LV_PCT(100), LV_PCT(100));
    lv_obj_remove_flag(obj_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(obj_, OnDraw, LV_EVENT_DRAW_MAIN, this);

    last_tick_ = lv_tick_get();
    next_blink_ = last_tick_ + 2500;
    next_glance_ = last_tick_ + 1500;
    next_act_ = last_tick_ + 1500;
    const uint32_t frame_ms = layout_.frame_ms >= 10 ? layout_.frame_ms : kFrameMs;
    timer_ = lv_timer_create(OnTimer, frame_ms, this);

    ESP_LOGI(TAG, "Eyes ready: scale %.2f, half %.0f, centre y %d, squash %.2f",
             layout_.scale, layout_.half, layout_.center_y, layout_.squash);
}

EyeFace::~EyeFace()
{
    if (timer_ != nullptr) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
}

void EyeFace::SetColors(lv_color_t eye, lv_color_t bg)
{
    eye_color_ = eye;
    bg_color_ = bg;
}

void EyeFace::SetLayout(const Layout& layout)
{
    layout_ = layout;
    if (timer_ != nullptr) {
        lv_timer_set_period(timer_, layout_.frame_ms >= 10 ? layout_.frame_ms : kFrameMs);
    }
}

void EyeFace::SetTilt(float x, float y)
{
    tilt_x_.store(Clampf(x, -1.0f, 1.0f), std::memory_order_relaxed);
    tilt_y_.store(Clampf(y, -1.0f, 1.0f), std::memory_order_relaxed);
}

void EyeFace::LookAt(float dir, float strength, bool blink)
{
    // Full travel is about 29px on the 240px panel: a clear turn that still keeps
    // both eyes inside the face. Half that is still obvious, which is what a
    // sound a metre away produces.
    constexpr float kTravel = 0.85f;
    look_x_.store(Clampf(dir, -1.0f, 1.0f) * Clampf(strength, 0.0f, 1.0f) * kTravel,
                  std::memory_order_relaxed);
    look_until_ = lv_tick_get() + 1500;
    // A forced blink sells "I heard that", but on a finger drag (blink=false)
    // every move would re-arm it and the eyes would flutter nonstop.
    if (blink) {
        next_blink_ = lv_tick_get();
    }
}

bool EyeFace::ParseMood(const char* name, Mood& out)
{
    struct Alias {
        const char* name;
        Mood mood;
    };
    static constexpr Alias kAliases[] = {
        {"thinking", Mood::kThinking},    {"listening", Mood::kListening},
        {"speaking", Mood::kSpeaking},    {"happy", Mood::kHappy},
        {"laughing", Mood::kHappy},       {"loving", Mood::kHappy},
        {"singing", Mood::kHappy},        {"winking", Mood::kHappy},
        {"excited", Mood::kExcited},      {"dancing", Mood::kExcited},
        {"rapper", Mood::kExcited},       {"basketball", Mood::kExcited},
        {"cool", Mood::kExcited},         {"curious", Mood::kCurious},
        {"confident", Mood::kCurious},    {"confused", Mood::kConfused},
        {"embarrassed", Mood::kConfused}, {"angry", Mood::kAngry},
        {"surprised", Mood::kSurprised},  {"shocked", Mood::kSurprised},
        {"sad", Mood::kSad},              {"crying", Mood::kSad},
        {"sleepy", Mood::kSleepy},        {"relaxed", Mood::kSleepy},
        {"dizzy", Mood::kDizzy},          {"silly", Mood::kDizzy},
        {"funny", Mood::kDizzy},
    };
    if (name == nullptr) {
        return false;
    }
    for (const auto& alias : kAliases) {
        if (strcmp(name, alias.name) == 0) {
            out = alias.mood;
            return true;
        }
    }
    return false;
}

bool EyeFace::SetEmotion(const char* name)
{
    // The conversation owns the face again: drop any transient reaction.
    reaction_until_ = 0;
    // Give the director a moment of quiet after every emotion change, so a
    // conversation ending does not hand straight over to a random micro act.
    next_act_ = lv_tick_get() + 1600;

    Mood mood;
    if (ParseMood(name, mood)) {
        mood_ = mood;
        return true;
    }
    // Unknown name (including "neutral"): fall back to idle rather than freezing
    // on the previous mood.
    mood_ = Mood::kIdle;
    return name != nullptr;
}

bool EyeFace::React(const char* name, uint32_t duration_ms)
{
    // Never override a conversation-driven mood (listening / thinking / speaking
    // / a cloud emotion): only idle or another transient reaction may be replaced.
    if (reaction_until_ == 0 && mood_ != Mood::kIdle) {
        return false;
    }
    Mood mood;
    if (!ParseMood(name, mood)) {
        return false;
    }
    mood_ = mood;
    reaction_mood_ = mood;
    reaction_until_ = lv_tick_get() + duration_ms;
    return true;
}

float EyeFace::BlinkFactor(uint32_t now)
{
    const bool allowed = mood_ != Mood::kHappy && mood_ != Mood::kSleepy &&
                         mood_ != Mood::kDizzy && mood_ != Mood::kSurprised;
    const bool slow = slow_blink_;
    const uint32_t close_ms = slow ? kSlowBlinkCloseMs : kBlinkCloseMs;
    const uint32_t hold_ms = slow ? kSlowBlinkHoldMs : kBlinkHoldMs;
    const uint32_t open_ms = slow ? kSlowBlinkOpenMs : kBlinkOpenMs;
    if (!blinking_) {
        if (static_cast<int32_t>(now - next_blink_) < 0 || !allowed) {
            return 1.0f;
        }
        blinking_ = true;
        blink_start_ = now;
        slow_blink_ = false;
    }

    const uint32_t age = now - blink_start_;
    float k;
    if (age < close_ms) {
        k = 1.0f - static_cast<float>(age) / close_ms;
    } else if (age < close_ms + hold_ms) {
        k = 0;
    } else if (age < close_ms + hold_ms + open_ms) {
        k = static_cast<float>(age - close_ms - hold_ms) / open_ms;
    } else {
        blinking_ = false;
        slow_blink_ = false;
        if (!slow && !double_blink_ && esp_random() % 5 == 0) {
            double_blink_ = true;
            next_blink_ = now + 90;
        } else {
            double_blink_ = false;
            next_blink_ = now + (slow ? 3000 + esp_random() % 3000 : 2600 + esp_random() % 3400);
        }
        return 1.0f;
    }
    return std::max(kBlinkMin, k);
}

void EyeFace::StartSlowBlink(uint32_t now)
{
    // Only from a clean idle face; the excluded moods ignore the blink channel
    // anyway, so the slow blink would never show.
    if (blinking_ || mood_ != Mood::kIdle) {
        return;
    }
    slow_blink_ = true;
    blinking_ = true;
    blink_start_ = now;
    double_blink_ = false;
}

void EyeFace::DirectIdle(uint32_t now)
{
    if (mood_ != Mood::kIdle || reaction_until_ != 0 || blinking_ || zoom_until_ != 0) {
        return;
    }
    if (static_cast<int32_t>(now - next_act_) < 0) {
        return;
    }
    next_act_ = now + kActGapMinMs + esp_random() % (kActGapMaxMs - kActGapMinMs + 1);
    if (esp_random() % 100 >= kActChancePct) {
        return;
    }
    int pick = static_cast<int>(esp_random() % 3);
    if (pick == last_act_) {
        // Never the same act twice in a row.
        pick = (pick + 1 + static_cast<int>(esp_random() % 2)) % 3;
    }
    last_act_ = static_cast<int8_t>(pick);
    switch (pick) {
        case 0: {
            // Curious tilt with a sideways look. The look outlives the mood by
            // design: the head returns to idle first, the eyes follow slowly.
            // 0.8 * 0.85 travel lands around 17px on the panel (a glance alone
            // goes to ~21px), clear without looking like a hard turn.
            const float dir = (esp_random() & 1u) != 0 ? 0.8f : -0.8f;
            React("curious", 700);
            LookAt(dir, 1.0f, false);
            break;
        }
        case 1:
            StartSlowBlink(now);
            break;
        default:
            zoom_until_ = now + kPeekHoldMs;
            break;
    }
}

void EyeFace::UpdateGaze(float dt)
{
    const uint32_t now = lv_tick_get();
    if (static_cast<int32_t>(now - next_glance_) >= 0) {
        if (esp_random() % 100 < 60) {
            // Uniform magnitude, not a centred range: the old expression
            // subtracted 0.5 from a 0..1 value, so the declared 0.7 amplitude was
            // really +-0.35 (about 12px). This writes the amplitude out in full.
            const float ux = static_cast<int32_t>(esp_random() % 1000) / 1000.0f;
            const float uy = static_cast<int32_t>(esp_random() % 1000) / 1000.0f;
            const float sx = (esp_random() & 1u) != 0 ? 1.0f : -1.0f;
            const float sy = (esp_random() & 1u) != 0 ? 1.0f : -1.0f;
            glance_x_ = sx * ux * 0.85f;
            glance_y_ = sy * uy * 0.42f;
        } else {
            glance_x_ = 0;
            glance_y_ = 0;
        }
        next_glance_ = now + 1300 + esp_random() % 1900;
    }

    // Three inputs, one channel: tilt from the IMU, the idle glance, and the
    // sound-triggered turn. The turn expires on its own so it never latches.
    const float look = (static_cast<int32_t>(now - look_until_) < 0)
                           ? look_x_.load(std::memory_order_relaxed)
                           : 0.0f;
    // Tilt and glance share a channel and are summed, so a strong tilt could
    // otherwise cancel a turn completely (the sum is clamped, and whichever term
    // is larger wins). A sound turn therefore takes over the channel and only
    // keeps a hint of the tilt, so it can never be swallowed.
    const float wander_x = Clampf(tilt_x_.load(std::memory_order_relaxed) + glance_x_, -1.0f, 1.0f);
    const float wander_y = Clampf(tilt_y_.load(std::memory_order_relaxed) + glance_y_, -1.0f, 1.0f);
    const float gx = std::fabs(look) > 0.01f ? Clampf(look + 0.3f * wander_x, -1.0f, 1.0f) : wander_x;
    const float gy = wander_y;
    // Glances snap (saccade-like); everything else eases.
    const float k = Ease(dt, 18);
    gaze_x_ += (gx - gaze_x_) * k;
    gaze_y_ += (gy - gaze_y_) * k;
}

void EyeFace::Render()
{
    if (obj_ == nullptr) {
        return;
    }

    const uint32_t now = lv_tick_get();
    const uint32_t gap = now - last_tick_;
    const float dt = static_cast<float>(std::min<uint32_t>(gap, 100));
    last_tick_ = now;

    // Hidden behind another stage channel (the pixel theme): skip all work
    // while invisible and resume cleanly when shown again.
    if (lv_obj_has_flag(obj_, LV_OBJ_FLAG_HIDDEN)) {
        blinking_ = false;
        next_blink_ = now + 900;
        next_act_ = now + 1500;
        return;
    }

    // The launcher, clock and pomodoro pages hide this screen; keep animating
    // for them would burn CPU and touch the SPI panel for nothing.
    if (lv_obj_get_screen(obj_) != lv_screen_active()) {
        // Drop anything transient so returning to the AI page starts clean: an
        // expired reaction hands the face back to idle, the peek zoom is
        // released, and the director waits 1.5 s before its first act.
        if (reaction_until_ != 0) {
            reaction_until_ = 0;
            if (mood_ == reaction_mood_) {
                mood_ = Mood::kIdle;
            }
        }
        zoom_until_ = 0;
        zoom_ = 1.0f;
        slow_blink_ = false;
        blinking_ = false;
        next_blink_ = now + 900;
        next_act_ = now + 1500;
        return;
    }

    // Transient reaction expired: ease back to idle unless the conversation has
    // taken the face over in the meantime.
    if (reaction_until_ != 0 && static_cast<int32_t>(now - reaction_until_) >= 0) {
        reaction_until_ = 0;
        if (mood_ == reaction_mood_) {
            mood_ = Mood::kIdle;
        }
    }

    // A sound just landed: turn towards it before recomputing the face.
    float sound_dir = 0.0f;
    float sound_level = 0.0f;
    if (SoundDirection::GetInstance().Take(sound_dir, sound_level)) {
        // Loudness only trims the turn: a quiet sound from the side should still
        // be answered, just less emphatically.
        LookAt(sound_dir, 0.80f + 0.20f * sound_level);
        ESP_LOGI("EyeFace", "sound gaze dir=%+.2f level=%.2f", sound_dir, sound_level);
    }

    // Idle director: when nothing else owns the face, consider a small act.
    DirectIdle(now);

    // Peek-closer zoom: lean in briefly, then ease back out.
    const float zoom_target =
        (zoom_until_ != 0 && static_cast<int32_t>(zoom_until_ - now) > 0) ? kPeekZoom : 1.0f;
    zoom_ += (zoom_target - zoom_) * Ease(dt, 9.0f);

    UpdateGaze(dt);
    const float blink = BlinkFactor(now);

    const float t = static_cast<float>(now % 100000) / 1000.0f;
    const Face target = FaceFor(mood_, t, layout_.squash);
    const float k = Ease(dt, mood_ == Mood::kDizzy ? 16.0f : 11.0f);
    face_.left = Mix(face_.left, target.left, k);
    face_.right = Mix(face_.right, target.right, k);

    const float half = layout_.half;
    lv_area_t origin;
    lv_obj_get_coords(obj_, &origin);
    // Geometry stays widget-local here: invalidation shifts by origin below and
    // DrawEye adds origin again. Using an absolute mid double-counted the parent
    // offset whenever the face did not sit at the screen origin (stage frame).
    const float mid = static_cast<float>(lv_obj_get_width(obj_)) / 2.0f;

    const Geom next[2] = {
        ComputeEye(face_.left, mid - half, blink, now, 0),
        ComputeEye(face_.right, mid + half, blink, now, 1),
    };

    for (int i = 0; i < 2; ++i) {
        if (next[i] == geom_[i]) {
            continue;
        }
        // Redraw the union of the old and new bounds: the shape shrank away from
        // the previous position, so the old box has to be cleared too.
        lv_area_t u = next[i].box;
        const lv_area_t& a = geom_[i].box;
        if (a.x2 >= a.x1) {
            u.x1 = std::min(a.x1, u.x1);
            u.y1 = std::min(a.y1, u.y1);
            u.x2 = std::max(a.x2, u.x2);
            u.y2 = std::max(a.y2, u.y2);
        }
        lv_area_move(&u, origin.x1, origin.y1);
        lv_obj_invalidate_area(obj_, &u);
        geom_[i] = next[i];
    }
}

void EyeFace::OnDraw(lv_event_t* e)
{
    auto* self = static_cast<EyeFace*>(lv_event_get_user_data(e));
    if (self == nullptr || self->obj_ == nullptr) {
        return;
    }
    lv_layer_t* layer = lv_event_get_layer(e);
    lv_area_t origin;
    lv_obj_get_coords(self->obj_, &origin);
    for (const auto& g : self->geom_) {
        DrawEye(layer, g, origin.x1, origin.y1, self->eye_color_, self->bg_color_);
    }
}

void EyeFace::OnTimer(lv_timer_t* timer)
{
    auto* self = static_cast<EyeFace*>(lv_timer_get_user_data(timer));
    if (self != nullptr) {
        self->Render();
    }
}
