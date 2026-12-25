#include "home_ui.h"

#include "display.h"
#include "stage_manager.h"
#include "mini_eyes_bar.h"
#include "photo_album.h"
#include "album_upload.h"
#include "lvgl_theme.h"
#include "settings.h"
#include "board.h"

#include <material_symbols.h>

#include <esp_log.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <time.h>

#define TAG "HomeUI"

// Board fonts are generated for this target (see main/CMakeLists.txt).
LV_FONT_DECLARE(font_noto_sans_basic_20_4);
LV_FONT_DECLARE(font_noto_sans_basic_30_4);
LV_FONT_DECLARE(font_material_symbols_20_4);
LV_FONT_DECLARE(font_material_symbols_30_4);
// Custom Chinese UI font generated into the project (see main/assets/fonts).
// 12px keeps Chinese labels compact on the 240x240 screen; large digits use
// the board's noto font instead.
LV_FONT_DECLARE(pomo_ui_12);
// 68px digits + ':' for the clock face, generated with lv_font_conv from
// Segoe UI Semibold: main/assets/fonts/clock_digits_68.c. Cap height 50px,
// "18:33" measures 167px, which leaves ~14px of air to the dot ring.
LV_FONT_DECLARE(clock_digits_68);
// 32px rounded bold digits for the launcher header time (Arial Rounded MT Bold,
// generated with lv_font_conv: main/assets/fonts/launcher_time_32.c).
LV_FONT_DECLARE(font_launcher_time_32);
// 14px SimHei subset for the album upload overlay (URL stays on montserrat_14):
// main/assets/fonts/album_ui_14.c.
LV_FONT_DECLARE(album_ui_14);
// 14px SimHei common-hanzi set for the voice recorder (labels + arbitrary
// voice-recognized recording names): main/assets/fonts/rec_ui_14.c.
LV_FONT_DECLARE(rec_ui_14);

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
// Stepper (+/-) buttons on the pomodoro settings page. The fill is deliberately
// darker than the old 0xE8EEF6: on a white card that shade is ~1.06:1 contrast,
// i.e. invisible on this panel, which made the "-" button look like it was not
// drawn at all. A visible border pins the shape even in bright light.
constexpr uint32_t kStepBtnColor = 0xE1E8F2;
constexpr uint32_t kStepBtnBorderColor = 0xC7D4E6;

// Clock app: flip-card desk clock in the launcher's warm peach-cream theme.
// Two rounded cards (hour / minute) each 88x104 with a 4px deep "side" like the
// launcher tiles: warm cream face, warm rim, peach-orange accent. The face is
// split at the hinge line (y = 51): flipping the top half down and the bottom
// half down is done with two clipped flap objects (see ApplyFlipCardFrame).
// The second progress is a thin bar under the cards; the alarm entry is a small
// pill inside the bottom of the layout.
// Flat cream: the panel is RGB565, so a full-screen vertical gradient over
// only 240 px quantises into visible ~8 px bands ("uneven" colour). A solid
// fill is uniform on every screen.
constexpr uint32_t kClockBg = 0xFFEADB;
constexpr uint32_t kClockInk = 0x432A20;
constexpr uint32_t kClockDateColor = 0xA0745C;
constexpr uint32_t kClockCardFace = 0xFFFCF7;
constexpr uint32_t kClockCardRim = 0xF3D8C4;
constexpr uint32_t kClockCardSide = 0xF2C3A5;
constexpr uint32_t kClockAccent = 0xE25F22;
constexpr uint32_t kClockAccentDeep = 0xC94E17;  // accent key side / pressed
constexpr uint32_t kClockColon = 0xE25F22;
constexpr uint32_t kClockSecTrack = 0xF3D8C4;
constexpr uint32_t kClockPillBg = 0xFFDCC6;
constexpr uint32_t kClockPillRim = 0xF2C3A5;
constexpr uint32_t kClockPillText = 0xB54A18;
constexpr uint32_t kClockMuted = 0xB8977F;
constexpr int kFlipCardX[2] = {22, 130};
constexpr int kFlipCardY = 58;
constexpr int kFlipCardW = 88;
constexpr int kFlipCardH = 104;
constexpr int kFlipFaceInset = 1;          // border drawn by the rim object
constexpr int kFlipFaceW = kFlipCardW - 2 * kFlipFaceInset;   // 86
constexpr int kFlipFaceH = kFlipCardH - 2 * kFlipFaceInset;   // 102
constexpr int kFlipHingeY = kFlipFaceH / 2;                    // 51
constexpr int kFlipHalfH = kFlipHingeY;                        // 51
constexpr int kFlipDigitY = (kFlipFaceH - 50) / 2;             // 26 (glyph 50 tall)
constexpr int kFlipDigitW = kFlipFaceW;
constexpr int kFlipDigitH = 50;
constexpr int kFlipSidePx = 4;
constexpr int kClockFlipMs = 260;          // whole two-phase flip
constexpr int kClockDateY = 28;
constexpr int kClockSecBarX = 40;
constexpr int kClockSecBarY = 178;
constexpr int kClockSecBarW = 160;
constexpr int kClockSecBarH = 4;
constexpr int kClockPillX = 74;
constexpr int kClockPillY = 190;
constexpr int kClockPillW = 92;
constexpr int kClockPillH = 24;
// Subtle colour on the folding flap: black at up to ~35% opacity.
constexpr int kFlipShadeMax = 90;

// Alarm pages reuse the clock's warm palette.
constexpr uint32_t kAlarmRowBg = 0xFFFCF7;
constexpr uint32_t kAlarmRowRim = 0xF2D8C4;
constexpr uint32_t kAlarmMuted = 0xA0745C;
constexpr uint32_t kAlarmDisabled = 0xC9B3A3;
constexpr uint32_t kAlarmSwitchOff = 0xE6CBB8;
constexpr uint32_t kAlarmStepBg = 0xFFFCF7;
constexpr uint32_t kAlarmPillOffRim = 0xEAD0BC;
constexpr uint32_t kAlarmDanger = 0xD0503A;
constexpr uint32_t kAlarmWarn = 0xC2521C;
constexpr uint32_t kAlarmDeleteRim = 0xEBC3B5;
constexpr uint32_t kRingBg = 0xFFE2CC;
constexpr uint32_t kRingHalo = 0xFFF0E2;
// Four 46 px rows (gap 2) from y=36 stop at 226, clear of the swipe hint (230).
constexpr int kAlarmListRowY = 36;
constexpr int kAlarmListRowPitch = 48;
constexpr int kAlarmListRowH = 46;
constexpr int kAlarmListRowX = 14;
constexpr int kAlarmListRowW = 212;
// Hold-to-repeat on the alarm editor steppers (420 ms delay, then 110 ms/step).
constexpr int kAlarmHoldDelayMs = 420;
constexpr int kAlarmHoldRepeatMs = 110;
constexpr int kAlarmHoldSlopPx = 10;

// How far outside a button's expanded rect a tap may land and still be counted.
// Taps are resolved on RELEASED (see HandleGlobalRelease), and a finger always
// rolls a little between touchdown and liftoff. Without this slop a tap that
// looks dead-on silently does nothing.
constexpr int kHotspotSlopPx = 12;

// Bottom-edge swipe-to-go-back gesture.
//
// The gesture must START inside the bottom strip of the panel -- pressing in
// the middle of a page and flicking upward is an ordinary drag/scroll and must
// not navigate away. Measured against touch_down_y_, not the release point:
// by the time the finger lifts it has already travelled into the middle of the
// screen, so the release point cannot tell where the gesture began.
//
// Because the strip is only 56px tall, the required travel is shorter than a
// free-space swipe, and the 2:1 slope test keeps diagonal drags from counting.
constexpr int kSwipeReturnZoneH = 56;    // bottom strip height, screen is 240px
constexpr int kSwipeReturnRise = 28;     // minimum upward travel inside the strip
constexpr int kSwipeReturnSlopeN = 2;    // require |dy| >= 2*|dx| (within ~27 deg)

// TEMPORARY: logs every release on a page above the launcher together with the
// three gesture tests, so serial output proves which path fired. Verified on
// hardware 2026-12-12; flip to true again to re-check after touching this code.
constexpr bool kLogBackGesture = false;

// AI screen (desk pet) touch reactions. A tap is a press+release that stays
// inside kAiTapSlopPx; taps landing in the same spot within kAiTapWindowUs
// build a combo (2 = confused, 3 = angry). Moving further than the slop turns
// the touch into a drag instead, which makes the eyes follow the finger.
constexpr int kAiTapSlopPx = 12;
constexpr int kAiTapClusterPx = 44;
constexpr int64_t kAiTapWindowUs = 1500 * 1000;
constexpr int kAiTapComboCount = 3;
// Every tap-triggered reaction stays up for the same beat before easing back
// to idle: long enough to clearly read the expression on a 240px panel.
constexpr uint32_t kAiReactMs = 3000;
constexpr int kAiLookStepPx = 6;

// TEMPORARY bring-up probe for the album store: mount / scan / decode once at
// boot and log the result, so serial output proves the pipeline before the
// page is opened by hand. Verified on hardware 2026-12-18; flip to true to
// re-check after changing photo_album.cc.
constexpr bool kAlbumBootSelfTest = false;

// ---- Desk main screen: top bar + stage + bubble + 4-key dock --------------
// All colours are the warm cream tokens above (kClock*); no new palette.
constexpr int kDeskDockY = 186;
constexpr int kDeskDockW = 50;
constexpr int kDeskDockH = 48;
constexpr int kDeskDockGap = 8;
constexpr int kDeskDockX0 = 8;
constexpr int kDockTapSlopPx = 22;
constexpr int kDockCancelSlopPx = 26;
// Dock hit-test: the bottom bar is split into four equal 60px columns that
// cover the whole panel width, gaps and side margins included, so a finger
// landing in a gap or on the right edge still selects the nearest key (the
// visible key faces keep their 50px width).
constexpr int kDockSlotCount = 4;
constexpr int kDockSlotW = 60;
constexpr int kDockHitTopY = 184;

// Maps a touch point in the bottom strip to a dock key index, or -1.
inline int DockKeyAt(int x, int y) {
    if (y < kDockHitTopY || y >= 240 || x < 0 || x >= 240) {
        return -1;
    }
    int key = x / kDockSlotW;
    if (key >= kDockSlotCount) {
        key = kDockSlotCount - 1;
    }
    return key;
}

// Swipe-up hint bar tint used on the cream clock/alarm pages.
constexpr uint32_t kHintPink = 0xE7B392;

// Voice recorder app: warm cream palette shared with the clock/desk pages
// (same tokens as kClock*), orange accent for the record / play keys.
constexpr uint32_t kRecBg = 0xFFEADB;
constexpr uint32_t kRecCard = 0xFFFCF7;
constexpr uint32_t kRecCardHi = 0xFFE6D2;
constexpr uint32_t kRecLine = 0xF3D8C4;
constexpr uint32_t kRecText = 0x432A20;
constexpr uint32_t kRecMuted = 0xA0745C;
constexpr uint32_t kRecAccent = 0xE25F22;
constexpr uint32_t kRecAccentDeep = 0xC94E17;
constexpr uint32_t kRecDangerBg = 0xFFD8CC;
constexpr uint32_t kRecDangerText = 0xB3411F;
constexpr uint32_t kRecDangerRim = 0xF0B9A4;
constexpr uint32_t kRecDangerSide = 0xE8A48C;
constexpr uint32_t kRecHint = 0xE7B392;
constexpr int kRecDetailTrackW = 184;
constexpr int kRecRowH = 39;
constexpr int kRecListY = 52;
constexpr int kRecListViewH = 120;  // below header+storage line; ends at y=172
constexpr int kRecTapSlopPx = 12;
constexpr int kRecWaveCenterY = 116;
constexpr int kRecWaveMaxH = 34;

// Album / desk standee. The photo is shown edge to edge on a black canvas;
// a small dark pill ("3 / 12") appears on entry and on tap, then fades out of
// the way so the panel reads as a plain photo frame.
constexpr uint32_t kAlbumBackdrop = 0x000000;
constexpr uint32_t kAlbumChipBg = 0x1C1416;
constexpr lv_opa_t kAlbumChipBgOpa = LV_OPA_80;
constexpr uint32_t kAlbumChipText = 0xFFFFFF;
constexpr int kAlbumChipW = 92;
constexpr int kAlbumChipH = 26;
constexpr int kAlbumChipY = -14;      // sits just above the bottom edge
constexpr uint32_t kAlbumChipHoldMs = 1800; // auto-hide delay for the pill
constexpr int kAlbumSwipePx = 44;     // horizontal flick that changes photo
constexpr int kAlbumTapSlopPx = 12;   // a tap (not a drag) re-shows the pill
// Upload overlay (long-press on the album page): dark sheet over the photo
// with the web address, a live count and a "完成" pill at the bottom.
constexpr uint32_t kAlbumUploadBg = 0x0E1419;
constexpr uint32_t kAlbumUploadUrl = 0x8FE3D2;
constexpr uint32_t kAlbumUploadText = 0xE9F1F6;
constexpr uint32_t kAlbumUploadMuted = 0x8BA0AE;
constexpr uint32_t kAlbumUploadDoneBg = 0x24323D;
constexpr int kAlbumLongPressMs = 1000;   // hold this long to toggle upload mode
constexpr int kAlbumLongSlopPx = 18;      // finger jitter allowed while holding
constexpr int kAlbumUploadDoneW = 88;
constexpr int kAlbumUploadDoneH = 30;
constexpr int kAlbumUploadDoneY = -22;
constexpr int kAlbumUploadPollMs = 400;
constexpr int kAlbumDoneSlopPx = 12;      // forgiving tap target for "完成"
// Desk dock micro-interactions. Each press only invalidates one 50x50 key, so
// it stays smooth well above 30 fps on SPI 60MHz. Set kEnableUiAnim to false
// to fall back to a fully static dock.
constexpr bool kEnableUiAnim = true;
constexpr int kPressDownMs = 70;      // face flatten time on touch-down
constexpr int kPressUpMs = 130;       // bounce back on release / cancel
constexpr int kOpenDelayMs = 110;     // bounce time before the app opens
// Desk stage channels (P4): hold the stage to open the channel picker.
constexpr uint32_t kStageLongPressMs = 1500;  // 1.5 s hold opens the picker
constexpr int kStageLongSlopPx = 14;          // finger drift allowed while holding
constexpr uint32_t kStageBarAutoHideMs = 5000;  // picker auto-dismiss
// Chinese weekday names for the clock face / alarm pages (glyphs come from
// rec_ui_14, the only font carrying the full common-hanzi set).
const char* const kWeekdaysCn[7] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
const char* const kAlarmRepeatNames[3] = {"仅一次", "每天", "工作日"};

// Liquid water game.
//   160x160 canvas centred on the 240x240 panel. The puddle is a closed ring of
//   boundary points: perimeter springs hold the outline together, a bending term
//   keeps it round, and an internal pressure pins the enclosed area. Gravity acts
//   on every point, so the puddle slides to whichever edge is low, squashes
//   against the wall and wobbles when it is stirred.
//
//   Two grid models were tried before this one (shallow water, then drops in a
//   density field) and both share the same fatal property: without surface
//   tension a depth field has exactly one equilibrium, a uniform film. Level, the
//   puddle fades into a one-cell sheet that renders as nothing; tilted, it
//   stretches into a pencil-thin tongue along the wall. A ring is constrained
//   directly instead -- area and outline -- so it cannot do either, and it runs in
//   a fraction of the time with no stability limits at all.
// Puddle colours on the warm cream card: soft teal, deep at the outline and
// pale in the body so the water still reads as water without fighting the orange.
constexpr uint32_t kWaterEdgeRgb = 0x307D76;
constexpr uint32_t kWaterLightRgb = 0xAAE4DD;

// Pomo break phase accent: muted warm green that sits beside the orange.
constexpr uint32_t kPomoBreak = 0x52A37E;

constexpr int kWaterCanvasSize = 160;
constexpr int kWaterCanvasY = 54;
constexpr int kWaterGrid = 60;

// C2 tuning (measured offline, then on the board). Larger footprint for a
// little more water, and one notch softer so the puddle deforms instead of
// springing back to a disc. kWaterEdgeK is deliberately left alone: softening
// it as well was what made the corner outline go blocky.
constexpr int kWaterRingPoints = 28;
constexpr float kWaterArea = 620.0f;       // footprint in cells, ~17% of 60x60
constexpr float kWaterEdgeK = 260.0f;      // perimeter springs
constexpr float kWaterBendK = 80.0f;       // bending, keeps the outline round
constexpr float kWaterPressK = 820.0f;     // internal pressure -> area is held
constexpr float kWaterGravAcc = 950.0f;    // cells/s^2 per unit of screen gravity
constexpr float kWaterDamp = 0.985f;       // velocity damping per substep
constexpr float kWaterBounce = 0.21f;      // wall restitution
constexpr float kWaterVmax = 160.0f;       // sanity clamp, cells/s
constexpr float kWaterFilterAlpha = 0.22f; // accelerometer low-pass
constexpr int kWaterSubsteps = 4;
constexpr int kWaterFps = 45;

// Padding added around the outline's bounding box before it is used as the
// repaint rect: 1px of antialiasing plus the 3px drop-shadow offset.
constexpr int kWaterDirtyPad = 4;

// Widening applied to the coverage buffer clear, so the shadow pass (which
// samples at a negative offset) never reads last frame's water.
constexpr int kWaterClearPad = 4;

// Shading. Depth is measured in grid cells from the outline: 0 at the edge.
// kWaterDepthFull is where the body colour is reached. The old pipeline smeared
// this gradient across the whole interior, which is why the puddle read as a
// shaded sphere instead of a flat film. Kept tight (1.7 cells) on purpose: a
// wider ramp both looked spherical again and exposed the chamfer quantisation
// as a beaded dark collar around the puddle.
constexpr float kWaterDepthFull = 1.7f;

// Inner glint: a thin bright line sitting just INSIDE the contour, which is
// drawn darker. A bright line on the contour itself reads as a white gap against
// the drop shadow; one cell in, it reads as a meniscus.
constexpr float kWaterGlintAt = 1.15f;   // cells from the outline
constexpr float kWaterGlintWidth = 0.55f;
constexpr float kWaterGlintAmp = 38.0f;

// Drop shadow: a pixel is shadowed by water found at (-dx,-dy), i.e. light comes
// from the top-left. Tight offsets matter -- an offset large enough to leave a
// lit band between puddle and shadow looks like a crack in the card.
constexpr int kWaterShadowDX = 1;
constexpr int kWaterShadowDY = 2;
constexpr float kWaterShadowStrength = 0.15f;

// Outline capacity: one Catmull-Rom point per ring span.
constexpr int kWaterOutlineMax = 2 * kWaterRingPoints + 2;

// IMU axis mapping, measured on this board with the CALIB probe rather than
// guessed. Median readings while holding four poses:
//     flat, screen up        ax=-0.85  ay=-0.82  az=-11.2
//     right edge pressed     ax=+5.84  ay=-0.80  az=-8.59
//     far (top) edge pressed ax=-0.84  ay=-7.65  az=-8.39
//     stood upright          ax=-0.92  ay=+9.08  az=-1.98
// The reported vector points along gravity, so screen X (rightwards) is +ax
// and screen Y (downwards) is +ay, both with a positive sign.
//
// Both in-plane axes sit at about -0.84 instead of 0 when the board is flat.
// That bias is 0.075 g and was being fed to the simulation as a permanent
// sideways push, which dragged the puddle into a corner and held it there --
// the puddle only ever moved when a reset re-seeded it. It is subtracted
// before use, and a small deadzone keeps sensor noise from creeping the water.
constexpr float kWaterAxisXSign = 1.0f;
constexpr float kWaterAxisYSign = 1.0f;
constexpr float kWaterBiasX = -0.85f;
constexpr float kWaterBiasY = -0.82f;
constexpr float kWaterDeadzone = 0.030f;  // normalised, roughly 2 degrees

// Logical actions dispatched by the global input router.
enum InputAction {
    kActNone = 0,
    kActOpenAi,
    kActOpenClock,
    kActOpenAlarms,
    kActAlarmAdd,
    kActAlarmEdit,      // data = alarm index
    kActAlarmToggle,    // data = alarm index
    kActAlarmBack,
    kActAlarmDone,
    kActAlarmDelete,
    kActAlarmStep,      // data = column * 2 + (plus ? 1 : 0); column 0 hour, 1 minute
    kActAlarmRepeat,    // data = repeat mode 0..2
    kActAlarmDismiss,
    kActAlarmSnooze,
    kActOpenPomo,
    kActOpenWater,
    kActWaterReset,
    kActOpenAlbum,
    kActOpenRecorder,
    kActRecRecord,
    kActRecStopRecord,
    kActRecOpenItem,     // data = index in rec_list_items_
    kActRecPlayPause,
    kActRecRename,
    kActRecDelete,
    kActRecBack,
    kActRecNameCancel,
    kActRecNameMid,
    kActRecNamePrimary,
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
lv_obj_t* AddSwipeUpLayer(lv_obj_t* screen, uint32_t hint_color = kHintColor) {
    lv_obj_t* hint = lv_obj_create(screen);
    lv_obj_set_size(hint, 56, 4);
    lv_obj_set_style_radius(hint, 2, 0);
    lv_obj_set_style_bg_color(hint, lv_color_hex(hint_color), 0);
    lv_obj_set_style_bg_opa(hint, LV_OPA_70, 0);
    lv_obj_set_style_border_width(hint, 0, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);
    return hint;
}

// A solid rounded bar, used to draw the +/- glyphs of a stepper button.
//
// These are shapes rather than text on purpose: pomo_ui_12 is a hand-subset
// font whose character list contains '+' (U+002B) but not '-' (U+002D), so a
// label holding "-" renders as nothing at all -- an invisible button. Drawing
// the glyph keeps the two buttons symmetric and immune to the font subset.
lv_obj_t* CreateBar(lv_obj_t* parent, int w, int h, int y_ofs,
                    uint32_t color = kTextColor) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_set_size(bar, w, h);
    lv_obj_set_style_radius(bar, (h < w ? h : w) / 2, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_shadow_width(bar, 0, 0);
    lv_obj_set_style_outline_width(bar, 0, 0);
    lv_obj_set_style_pad_all(bar, 0, 0);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(bar, LV_ALIGN_CENTER, 0, y_ofs);
    return bar;
}

// Plain rounded rectangle with no border, no padding, no scrolling and not
// clickable. The base block for the clock cards, alarm rows and pills.
lv_obj_t* MakeBox(lv_obj_t* parent, int x, int y, int w, int h, int radius,
                  uint32_t color) {
    lv_obj_t* obj = lv_obj_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    return obj;
}

// Rounded rectangle with a 1px rim drawn as a border (no padding).
lv_obj_t* MakeRimBox(lv_obj_t* parent, int x, int y, int w, int h, int radius,
                     uint32_t fill, uint32_t rim) {
    lv_obj_t* obj = MakeBox(parent, x, y, w, h, radius, fill);
    lv_obj_set_style_border_width(obj, 1, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(rim), 0);
    return obj;
}

// Rounded card with a deep "side" peeking out below (the clock template look).
// The side is created first so it sits behind the face; side_px <= 0 skips it.
lv_obj_t* MakeRaisedBox(lv_obj_t* parent, int x, int y, int w, int h, int radius,
                        uint32_t face, uint32_t rim, uint32_t side, int side_px = 3) {
    if (side_px > 0) {
        MakeBox(parent, x, y + side_px, w, h, radius, side);
    }
    return MakeRimBox(parent, x, y, w, h, radius, face, rim);
}

// Round raised key: circle face with a rim and a deep side below.
lv_obj_t* MakeRaisedDisc(lv_obj_t* parent, int x, int y, int size, uint32_t face,
                         uint32_t rim, uint32_t side, int side_px = 3) {
    if (side_px > 0) {
        MakeBox(parent, x, y + side_px, size, size, LV_RADIUS_CIRCLE, side);
    }
    return MakeRimBox(parent, x, y, size, size, LV_RADIUS_CIRCLE, face, rim);
}

// Top-bar water shortcut: a small orange teardrop baked once into a 20x24
// RGB565 canvas (bulb + cone to an apex, 1.6px deep side, soft glint). The
// returned 24x24 container keeps the old pill's spot and tap hotspot.
lv_obj_t* MakeDropButton(lv_obj_t* parent, int x, int y) {
    constexpr int kW = 20;
    constexpr int kH = 24;
    static uint16_t drop_buf[kW * kH];
    const float cx = 10.0f;
    const float r = 8.0f;
    const float apex_y = 1.0f;
    const float cy = 23.0f - r;  // bulb bottom sits on the last pixel row
    // Tangent points on the bulb from the apex, so the cone blends smoothly
    // into the circle: angle from straight-up = acos(r / D).
    const float D = cy - apex_y;
    const float phi = acosf(std::min(1.0f, r / D));
    const float tx = r * sinf(phi);
    const float ty = -r * cosf(phi);  // relative to bulb centre
    const float cone_y1 = cy + ty;
    const float cone_slope = tx / (cone_y1 - apex_y);

    auto inside = [&](float px, float py) -> bool {
        const float dx = px - cx;
        const float dy = py - cy;
        if (dx * dx + dy * dy <= r * r) {
            return true;
        }
        if (py >= apex_y && py <= cone_y1) {
            return fabsf(dx) <= (py - apex_y) * cone_slope;
        }
        return false;
    };

    const float bg_r = 255.0f, bg_g = 234.0f, bg_b = 219.0f;      // kClockBg
    const float ac_r = 226.0f, ac_g = 95.0f, ac_b = 34.0f;       // kClockAccent
    const float dp_r = 201.0f, dp_g = 78.0f, dp_b = 23.0f;       // kClockAccentDeep
    const float hl_r = 255.0f, hl_g = 248.0f, hl_b = 240.0f;
    const float side_dy = 1.6f;
    const float hx = cx - 2.4f;
    const float hy = cy - 0.4f;

    for (int py = 0; py < kH; ++py) {
        for (int px = 0; px < kW; ++px) {
            int cov_main = 0;
            int cov_side = 0;
            for (int sy = 0; sy < 4; ++sy) {
                for (int sx = 0; sx < 4; ++sx) {
                    const float fx = px + (sx + 0.5f) * 0.25f;
                    const float fy = py + (sy + 0.5f) * 0.25f;
                    if (inside(fx, fy)) ++cov_main;
                    if (inside(fx, fy - side_dy)) ++cov_side;
                }
            }
            const float am = cov_main * (1.0f / 16.0f);
            const float as = cov_side * (1.0f / 16.0f);
            float cr = bg_r, cg = bg_g, cb = bg_b;
            if (as > 0.0f) {
                cr += (dp_r - cr) * as;
                cg += (dp_g - cg) * as;
                cb += (dp_b - cb) * as;
            }
            if (am > 0.0f) {
                cr += (ac_r - cr) * am;
                cg += (ac_g - cg) * am;
                cb += (ac_b - cb) * am;
            }
            // Small soft glint in the upper-left of the bulb.
            const float gdx = (px + 0.5f - hx) / 1.5f;
            const float gdy = (py + 0.5f - hy) / 2.6f;
            float gh = 1.0f - (gdx * gdx + gdy * gdy);
            if (gh > 0.0f) {
                const float a = 0.45f * gh * am;
                cr += (hl_r - cr) * a;
                cg += (hl_g - cg) * a;
                cb += (hl_b - cb) * a;
            }
            uint16_t r5 = static_cast<uint16_t>(std::clamp(static_cast<int>(cr + 0.5f), 0, 255) >> 3);
            uint16_t g6 = static_cast<uint16_t>(std::clamp(static_cast<int>(cg + 0.5f), 0, 255) >> 2);
            uint16_t b5 = static_cast<uint16_t>(std::clamp(static_cast<int>(cb + 0.5f), 0, 255) >> 3);
            drop_buf[py * kW + px] = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
        }
    }

    lv_obj_t* btn = MakeBox(parent, x, y, 24, 24, 0, kClockBg);
    lv_obj_set_style_bg_opa(btn, LV_OPA_TRANSP, 0);
    lv_obj_t* canvas = lv_canvas_create(btn);
    lv_canvas_set_buffer(canvas, drop_buf, kW, kH, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas, 2, 0);
    lv_obj_remove_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(canvas, LV_OBJ_FLAG_SCROLLABLE);
    return btn;
}

// Transparent, non-clickable container that clips its children (half-card
// windows for the flip cards).
lv_obj_t* MakeClipWindow(lv_obj_t* parent, int x, int y, int w, int h) {
    lv_obj_t* win = MakeBox(parent, x, y, w, h, 0, kClockCardFace);
    lv_obj_set_style_bg_opa(win, LV_OPA_TRANSP, 0);
    return win;
}

lv_obj_t* MakeLabel(lv_obj_t* parent, const char* text, const lv_font_t* font,
                    uint32_t color, int x, int y) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

// Label optically centred in its parent bubble (uses the label's own measured
// size, so it stays centred whatever the font's line height is).
lv_obj_t* MakeCenteredLabel(lv_obj_t* parent, const char* text, const lv_font_t* font,
                            uint32_t color) {
    lv_obj_t* label = MakeLabel(parent, text, font, color, 0, 0);
    lv_obj_center(label);
    return label;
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
    LoadAlarms();

    {
        DisplayLockGuard lock(display_);
        if (!lock) {
            ESP_LOGE(TAG, "Failed to lock display for HomeUI init");
            return;
        }
        Build();
    }

    if (kAlbumBootSelfTest) {
        PhotoAlbum& album = PhotoAlbum::GetInstance();
        album.Refresh();
        const int64_t t0 = esp_timer_get_time();
        const bool ok = album.Render(0, album_buf_);
        ESP_LOGI(TAG,
                 "ALBUM_SELFTEST ok=%d count=%d demo=%d in %lld ms psram_free=%u sram_free=%u",
                 ok, album.Count(), album.UsingDemo(),
                 static_cast<long long>((esp_timer_get_time() - t0) / 1000),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
    }

    // Attach a global touch router to every pointer input device. indev-layer
    // events fire for ALL touches regardless of which object was hit, so swipe
    // detection and button hit-testing are fully independent of LVGL hit-testing.
    lv_indev_t* indev = nullptr;
    while ((indev = lv_indev_get_next(indev)) != nullptr) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_add_event_cb(indev, OnGlobalInput, LV_EVENT_PRESSED, nullptr);
            lv_indev_add_event_cb(indev, OnGlobalInput, LV_EVENT_PRESSING, nullptr);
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

    esp_timer_create_args_t calib_args = {};
    calib_args.callback = OnCalibTimer;
    calib_args.arg = this;
    calib_args.dispatch_method = ESP_TIMER_TASK;
    calib_args.name = "home_calib";
    calib_args.skip_unhandled_events = false;
    esp_timer_handle_t calib_timer = nullptr;
    if (esp_timer_create(&calib_args, &calib_timer) == ESP_OK) {
        esp_timer_start_periodic(calib_timer, 250 * 1000);
    }

    // The water simulation runs in its own task instead of an esp_timer
    // callback: a frame takes several milliseconds, which must not block the
    // shared esp_timer task. The task idles when the game is not visible.
    if (water_task_ == nullptr) {
        BaseType_t ok = xTaskCreatePinnedToCore(WaterTask, "water_sim", 4096, this, 3,
                                                &water_task_, 0);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "Failed to start water simulation task");
            water_task_ = nullptr;
        }
    }
    ESP_LOGI(TAG, "HomeUI initialized");
}

// TEMPORARY gravity calibration probe. Prints the raw accelerometer vector at
// 4 Hz so the mapping from sensor axes to screen X/Y can be measured by holding
// the board in known poses. It is skipped while the water game runs, since the
// simulation task already polls the sensor every frame.
void HomeUI::OnCalibTimer(void* arg) {
    auto* self = static_cast<HomeUI*>(arg);
    if (self->active_page_ == Page::kWater) {
        return;
    }
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 0.0f;
    if (!Board::GetInstance().ReadAccelerometer(ax, ay, az)) {
        return;
    }
    const float mag = sqrtf(ax * ax + ay * ay + az * az);
    ESP_LOGI("CALIB", "ax=%.3f ay=%.3f az=%.3f |a|=%.2f", ax, ay, az, mag);
}

// ======================= Clock app: flip-card face =======================
// A desk clock in the launcher's warm cream theme. Two blocks (hour, minute)
// look like the launcher tiles (rounded face + 1px rim + 4px deep side). Each
// block is split at the hinge line: the top half of the current digit is shown
// by `top_label`, the bottom half by `bottom_label`, and a flip is two clipped
// flaps animated by one 0..200 value:
//   0..100   flap_top (old top half) shrinks 51 -> 0 with its bottom edge pinned
//            to the hinge; the new top half is already behind it.
//   100..200 flap_bottom (new bottom half) grows 0 -> 51 from the hinge, covering
//            the old bottom half.
// A black shade child on each flap fades in/out to fake the fold lighting.
// Only the two small flap rects repaint per frame, and a flip happens once a
// minute, so the SPI bus stays quiet; the second progress bar below is a
// 160x4 rect updated once a second.
void HomeUI::BuildClock() {
    clock_screen_ = CreateScreen();
    lv_obj_set_style_text_font(clock_screen_, &rec_ui_14, 0);
    lv_obj_set_style_bg_color(clock_screen_, lv_color_hex(kClockBg), 0);

    clock_date_ = MakeLabel(clock_screen_, "---", &rec_ui_14, kClockDateColor, 0,
                            kClockDateY);
    lv_obj_set_width(clock_date_, 240);
    lv_obj_set_style_text_align(clock_date_, LV_TEXT_ALIGN_CENTER, 0);

    auto make_digit = [](lv_obj_t* parent, int y) {
        lv_obj_t* label = lv_label_create(parent);
        lv_label_set_text(label, "00");
        lv_obj_set_style_text_font(label, &clock_digits_68, 0);
        lv_obj_set_style_text_color(label, lv_color_hex(kClockInk), 0);
        lv_obj_set_size(label, kFlipDigitW, kFlipDigitH);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(label, 0, y);
        lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
        return label;
    };
    auto make_shade = [](lv_obj_t* parent) {
        lv_obj_t* shade = MakeBox(parent, 0, 0, kFlipFaceW, kFlipHalfH, 0, 0x000000);
        lv_obj_set_style_bg_opa(shade, LV_OPA_TRANSP, 0);
        return shade;
    };

    for (int i = 0; i < kClockCardCount; ++i) {
        const int x = kFlipCardX[i];
        FlipCard& card = clock_cards_[i];

        // Deep side peeking 4px below the rim (launcher-tile thickness).
        MakeBox(clock_screen_, x, kFlipCardY + kFlipSidePx, kFlipCardW, kFlipCardH,
                18, kClockCardSide);
        lv_obj_t* rim = MakeRimBox(clock_screen_, x, kFlipCardY, kFlipCardW,
                                   kFlipCardH, 18, kClockCardRim, kClockCardRim);
        lv_obj_t* face = MakeBox(rim, kFlipFaceInset, kFlipFaceInset, kFlipFaceW,
                                 kFlipFaceH, 17, kClockCardFace);
        lv_obj_set_style_clip_corner(face, true, 0);
        card.face = face;

        // Static half windows. Glyph is 50px tall and centred in the 102px face,
        // so the top window shows rows 26..51 and the bottom one 51..76.
        lv_obj_t* top_win = MakeClipWindow(face, 0, 0, kFlipFaceW, kFlipHalfH);
        card.top_label = make_digit(top_win, kFlipDigitY);
        lv_obj_t* bottom_win =
            MakeClipWindow(face, 0, kFlipHingeY, kFlipFaceW, kFlipHalfH);
        card.bottom_label = make_digit(bottom_win, kFlipDigitY - kFlipHingeY);

        // Top flap: pinned to the hinge, shrinks upward toward it.
        card.flap_top = MakeBox(face, 0, 0, kFlipFaceW, kFlipHalfH, 0, kClockCardFace);
        card.flap_top_label = make_digit(card.flap_top, kFlipDigitY);
        card.shade_top = make_shade(card.flap_top);
        lv_obj_add_flag(card.flap_top, LV_OBJ_FLAG_HIDDEN);

        // Bottom flap: pinned to the hinge, grows downward from it.
        card.flap_bottom =
            MakeBox(face, 0, kFlipHingeY, kFlipFaceW, 0, 0, kClockCardFace);
        card.flap_bottom_label = make_digit(card.flap_bottom, kFlipDigitY - kFlipHingeY);
        card.shade_bottom = make_shade(card.flap_bottom);
        lv_obj_add_flag(card.flap_bottom, LV_OBJ_FLAG_HIDDEN);

        snprintf(card.cur, sizeof(card.cur), "00");
        card.animating = false;
    }

    // Colon: two peach-orange dots between the cards, centred on the digit line.
    for (int i = 0; i < 2; ++i) {
        MakeBox(clock_screen_, 116, 92 + i * 26, 8, 8, 4, kClockColon);
    }

    // Second progress track + fill (the fill width is set once per second).
    MakeBox(clock_screen_, kClockSecBarX, kClockSecBarY, kClockSecBarW, kClockSecBarH, 2,
            kClockSecTrack);
    clock_sec_fill_ =
        MakeBox(clock_screen_, kClockSecBarX, kClockSecBarY, 4, kClockSecBarH, 2,
                kClockAccent);

    // Alarm entry pill: bell icon + next alarm time (or the label "闹钟").
    clock_alarm_pill_ = MakeRimBox(clock_screen_, kClockPillX, kClockPillY, kClockPillW,
                                   kClockPillH, kClockPillH / 2, kClockPillBg, kClockPillRim);
    // Icon + label centred as one group, so the pill stays balanced whether the
    // label reads "闹钟" or a time such as "07:30".
    lv_obj_set_flex_flow(clock_alarm_pill_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(clock_alarm_pill_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                         LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(clock_alarm_pill_, 3, 0);
    lv_obj_t* bell = MakeCenteredLabel(clock_alarm_pill_, MATERIAL_SYMBOLS_ALARM,
                                       &font_material_symbols_20_4, kClockAccent);
    (void)bell;
    clock_alarm_label_ = MakeCenteredLabel(clock_alarm_pill_, "闹钟", &rec_ui_14,
                                           kClockPillText);
    RegisterHotspot(clock_alarm_pill_, kActOpenAlarms, Page::kClock, 0, 10, 10);

    AddSwipeUpLayer(clock_screen_, kHintPink);
    clock_last_min_key_ = -1;
    clock_last_day_ = -1;
    UpdateClockAlarmPill();
}

// Snap a card to its final state for a new value; no animation.
void HomeUI::SetFlipCardText(int index, const char* text, bool animate) {
    if (index < 0 || index >= kClockCardCount) {
        return;
    }
    FlipCard& card = clock_cards_[index];
    if (card.face == nullptr) {
        return;
    }
    if (!animate) {
        FinishFlipCard(card);
        snprintf(card.cur, sizeof(card.cur), "%s", text);
        lv_label_set_text(card.top_label, card.cur);
        lv_label_set_text(card.bottom_label, card.cur);
        return;
    }
    if (strcmp(card.cur, text) == 0 && !card.animating) {
        return;
    }
    // If a previous flip is still running, land it first so the new flip starts
    // from a clean state.
    if (card.animating) {
        FinishFlipCard(card);
    }
    char old_text[4];
    snprintf(old_text, sizeof(old_text), "%s", card.cur);
    snprintf(card.cur, sizeof(card.cur), "%s", text);
    if (strcmp(old_text, card.cur) == 0) {
        return;
    }
    lv_label_set_text(card.top_label, card.cur);       // new top, revealed
    lv_label_set_text(card.bottom_label, old_text);    // old bottom, covered later
    lv_label_set_text(card.flap_top_label, old_text);  // old top folds down
    lv_label_set_text(card.flap_bottom_label, card.cur);  // new bottom unfolds

    // Start pose: top flap full (covers top half), bottom flap empty.
    lv_obj_remove_flag(card.flap_top, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(card.flap_top, 0);
    lv_obj_set_height(card.flap_top, kFlipHalfH);
    lv_obj_set_pos(card.flap_top_label, 0, kFlipDigitY);
    lv_obj_set_style_bg_opa(card.shade_top, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(card.flap_bottom, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_height(card.flap_bottom, 0);
    card.animating = true;

    lv_anim_delete(&card, OnClockFlipAnim);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &card);
    lv_anim_set_exec_cb(&a, OnClockFlipAnim);
    lv_anim_set_values(&a, 0, 200);
    lv_anim_set_duration(&a, kClockFlipMs);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

void HomeUI::FinishFlipCard(FlipCard& card) {
    lv_anim_delete(&card, OnClockFlipAnim);
    card.animating = false;
    if (card.face == nullptr) {
        return;
    }
    lv_label_set_text(card.top_label, card.cur);
    lv_label_set_text(card.bottom_label, card.cur);
    lv_obj_add_flag(card.flap_top, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(card.flap_bottom, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_opa(card.shade_top, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(card.shade_bottom, LV_OPA_TRANSP, 0);
}

// value 0..200: 0..100 folds the old top half down; 100..200 unfolds the new
// bottom half down. See the BuildClock header comment.
void HomeUI::ApplyFlipCardFrame(FlipCard& card, int32_t value) {
    if (card.face == nullptr) {
        return;
    }
    if (value <= 100) {
        const int t = value;                       // 0..100
        const int h = (kFlipHalfH * (100 - t) + 50) / 100;
        lv_obj_set_y(card.flap_top, kFlipHingeY - h);
        lv_obj_set_height(card.flap_top, h);
        // Keep the glyph pinned to its resting face row: the flap top sits at
        // hinge - h, so the local offset is kFlipDigitY - (hinge - h).
        lv_obj_set_pos(card.flap_top_label, 0, kFlipDigitY - (kFlipHingeY - h));
        lv_obj_set_style_bg_opa(card.shade_top,
                                static_cast<lv_opa_t>(kFlipShadeMax * t / 100), 0);
        lv_obj_add_flag(card.flap_bottom, LV_OBJ_FLAG_HIDDEN);
    } else {
        const int t = value - 100;                 // 0..100
        if (!lv_obj_has_flag(card.flap_top, LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(card.flap_top, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_bg_opa(card.shade_top, LV_OPA_TRANSP, 0);
        }
        const int h = (kFlipHalfH * t + 50) / 100;
        lv_obj_remove_flag(card.flap_bottom, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(card.flap_bottom, h);
        lv_obj_set_style_bg_opa(card.shade_bottom,
                                static_cast<lv_opa_t>(kFlipShadeMax * (100 - t) / 100), 0);
    }
    if (value >= 200) {
        FinishFlipCard(card);
    }
}

void HomeUI::OnClockFlipAnim(void* var, int32_t value) {
    auto* card = static_cast<FlipCard*>(var);
    GetInstance().ApplyFlipCardFrame(*card, value);
}

// P1 desk: top bar (time / water marker / date), stage box with the eyes
// channel + bubble, and the fixed 4-key dock (时间 / 专注 / 便签 / 回忆). The
// old 2x3 tile grid is gone; tapping a dock key opens the same mature app
// pages as before, and the stage core lives in StageManager.
void HomeUI::BuildDesk() {
    launcher_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(launcher_screen_, lv_color_hex(kClockBg), 0);

    // Top bar: live time on the left, date right next to it, and the small
    // round water shortcut tucked into the far-right corner. Nothing floats
    // between the time and the date any more.
    launcher_time_ = lv_label_create(launcher_screen_);
    lv_label_set_text(launcher_time_, "--:--");
    lv_obj_set_style_text_font(launcher_time_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(launcher_time_, lv_color_hex(kClockInk), 0);
    lv_obj_set_pos(launcher_time_, 16, 5);
    lv_obj_remove_flag(launcher_time_, LV_OBJ_FLAG_CLICKABLE);

    launcher_date_ = lv_label_create(launcher_screen_);
    lv_label_set_text(launcher_date_, "---");
    lv_obj_set_style_text_font(launcher_date_, &rec_ui_14, 0);
    lv_obj_set_style_text_color(launcher_date_, lv_color_hex(kClockDateColor), 0);
    lv_obj_set_width(launcher_date_, 130);
    lv_obj_set_style_text_align(launcher_date_, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_pos(launcher_date_, 62, 3);
    lv_obj_remove_flag(launcher_date_, LV_OBJ_FLAG_CLICKABLE);

    // Water shortcut: orange teardrop button in the top-right (same spot and
    // tap area as the old round "水" pill).
    desk_water_ = MakeDropButton(launcher_screen_, 200, 3);
    RegisterHotspot(desk_water_, kActOpenWater, Page::kLauncher, 0, 8, 4);

    // Conversation status capsule: takes the water shortcut's spot in the top
    // bar while the voice assistant runs on the desk (在听 / 在想 / 在说).
    desk_ai_pill_ = MakeRimBox(launcher_screen_, 176, 3, 48, 24, 12, kClockPillBg,
                               kClockPillRim);
    desk_ai_pill_label_ = MakeCenteredLabel(desk_ai_pill_, "在听", &rec_ui_14,
                                            kClockAccent);
    lv_obj_add_flag(desk_ai_pill_, LV_OBJ_FLAG_HIDDEN);

    // Stage (eyes / pixel theme channel) + the one-line bubble under it.
    stage_ = new StageManager();
    stage_->Build(launcher_screen_, 12, 30, 216, 122);

    // Restore the stage channel chosen before the reboot. Builds with the old
    // photo channel stored 1 for photo and 2 for the theme; with the photo
    // channel removed, any non-zero value now means the pixel theme.
    {
        Settings settings("desk", false);
        const int saved_ch = settings.GetInt("stage_ch", StageManager::kChannelEyes);
        if (saved_ch != StageManager::kChannelEyes) {
            stage_->SetChannel(StageManager::kChannelTheme);
        }
    }

    // 4-key dock: 时间 / 专注 / 便签 / 回忆. Each key is a cream face with a
    // 2px deep side below, flattening onto it while pressed (like the old tiles).
    struct DockDef {
        int action;
        const char* icon;
        const char* label;
    };
    const DockDef defs[kDockKeyCount] = {
        {kActOpenClock, MATERIAL_SYMBOLS_SCHEDULE, "时间"},
        {kActOpenPomo, MATERIAL_SYMBOLS_ALARM, "专注"},
        {kActOpenRecorder, MATERIAL_SYMBOLS_MIC, "便签"},
        {kActOpenAlbum, MATERIAL_SYMBOLS_IMAGE, "回忆"},
    };
    // All four keys share the cream face, but each carries a soft tinted
    // circle behind its icon (orange / coral / mint / butter) so the dock
    // reads as four distinct apps without any of them looking "selected".
    // Pressing a key still flattens it onto its deep side.
    const uint32_t kDockBadgeBg[kDockKeyCount] = {
        0xFBE1CD,  // 时间: soft apricot
        0xF8DBD3,  // 专注: soft coral
        0xD9EDE1,  // 便签: soft mint
        0xF7E6BF,  // 回忆: soft butter
    };
    const uint32_t kDockBadgeInk[kDockKeyCount] = {
        0xE25F22,  // kClockAccent
        0xD5573C,  // tomato coral
        0x3F8F6A,  // tea green
        0xB37A20,  // caramel amber
    };
    for (int i = 0; i < kDockKeyCount; ++i) {
        DockKey& k = dock_keys_[i];
        const int x = kDeskDockX0 + i * (kDeskDockW + kDeskDockGap);
        k.base_x = x;
        k.base_y = kDeskDockY;
        k.action = defs[i].action;
        k.base = MakeBox(launcher_screen_, x, kDeskDockY + 2, kDeskDockW,
                         kDeskDockH, 12, kClockCardSide);
        k.face = MakeRimBox(launcher_screen_, x, kDeskDockY, kDeskDockW, kDeskDockH,
                            12, kClockCardFace, kClockCardRim);

        // 24px tinted disc (0..24 within the 50px face) holding the 20px glyph.
        lv_obj_t* badge = MakeBox(k.face, 13, 3, 24, 24, LV_RADIUS_CIRCLE,
                                  kDockBadgeBg[i]);
        k.icon = lv_label_create(badge);
        lv_label_set_text(k.icon, defs[i].icon);
        lv_obj_set_style_text_font(k.icon, &font_material_symbols_20_4, 0);
        lv_obj_set_style_text_color(k.icon, lv_color_hex(kDockBadgeInk[i]), 0);
        lv_obj_center(k.icon);
        lv_obj_remove_flag(k.icon, LV_OBJ_FLAG_CLICKABLE);

        k.label = lv_label_create(k.face);
        lv_label_set_text(k.label, defs[i].label);
        lv_obj_set_style_text_font(k.label, &rec_ui_14, 0);
        lv_obj_set_style_text_color(k.label, lv_color_hex(kClockInk), 0);
        lv_obj_set_width(k.label, kDeskDockW - 2);
        lv_obj_set_style_text_align(k.label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_pos(k.label, 0, 28);
        lv_obj_remove_flag(k.label, LV_OBJ_FLAG_CLICKABLE);

        RegisterHotspot(k.face, defs[i].action, Page::kLauncher, 0, 0, 0);
    }

    launcher_last_min_ = -1;
    launcher_last_day_ = -1;
    UpdateDeskClock();
}

void HomeUI::Build() {
    // The xiaozhi chat UI was built on the currently active screen.
    ai_screen_ = lv_screen_active();
    if (ai_screen_ == nullptr) {
        return;
    }
    AddSwipeUpLayer(ai_screen_);

    // ---- Level 1: desk (top bar + stage + bubble + 4-key dock) ----
    BuildDesk();

    // ---- Level 2: clock (alarm list / editor / ringing live inside it) ----
    BuildClock();
    BuildAlarms();

    BuildPomodoro();
    BuildPomoSettings();
    BuildWater();
    BuildAlbum();
    BuildRecorder();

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

void HomeUI::ShowWater() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowWaterLocked();
    }
}

void HomeUI::ShowAlbum() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowAlbumLocked();
    }
}

bool HomeUI::IsPomodoroActive() const {
    return pomo_running_;
}

bool HomeUI::IsWaterActive() const {
    return active_page_ == Page::kWater;
}

bool HomeUI::IsAlbumActive() const {
    return active_page_ == Page::kAlbum;
}

bool HomeUI::IsRecorderActive() const {
    return active_page_ == Page::kRecorderList ||
           active_page_ == Page::kRecorderRecording ||
           active_page_ == Page::kRecorderDetail ||
           active_page_ == Page::kRecorderName;
}

bool HomeUI::IsClockActive() const {
    return active_page_ == Page::kClock || active_page_ == Page::kAlarmList ||
           active_page_ == Page::kAlarmEdit || active_page_ == Page::kRing;
}

void HomeUI::ShowRecorder() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (lock) {
        ShowRecorderLocked();
    }
}

void HomeUI::SetRecorderEnterCallback(std::function<void()> cb) {
    on_recorder_enter_ = std::move(cb);
}

void HomeUI::SetRecorderExitCallback(std::function<void()> cb) {
    on_recorder_exit_ = std::move(cb);
}

void HomeUI::SetChimeCallback(std::function<void()> cb) {
    on_chime_ = std::move(cb);
}

void HomeUI::SetAlarmSoundCallback(std::function<void()> cb) {
    on_alarm_sound_ = std::move(cb);
}

void HomeUI::SetWakeCallback(std::function<void()> cb) {
    on_wake_ = std::move(cb);
}

void HomeUI::ShowLauncherLocked() {
    const Page prev_page = active_page_;
    LeaveAlbumIfNeededLocked();
    LeaveRecorderIfNeededLocked();
    active_page_ = Page::kLauncher;
    water_visible_ = false;
    StopAlbumChipTimer();
    if (desk_open_timer_ != nullptr) {
        lv_timer_delete(desk_open_timer_);
        desk_open_timer_ = nullptr;
    }
    if (dock_pressed_key_ >= 0) {
        const int key = dock_pressed_key_;
        dock_pressed_key_ = -1;
        SetDockKeyPressed(key, false);
    }
    stage_pressed_ = false;
    if (launcher_screen_ != nullptr) {
        lv_screen_load(launcher_screen_);
        UpdateDeskClock();
        UpdateDeskStageStatus();
    }
    // Coming back from the full-screen eyes page: greet in the bubble. (Not
    // while a desk AI conversation is taking over the bubble.)
    if (!desk_ai_ && prev_page == Page::kAi && stage_ != nullptr) {
        stage_->Emit(StageManager::kPriNormal, "聊完啦，随时叫我～", 2400, "happy");
    }
    UpdateDeskAiChromeLocked();
}

// ---- Desk dock micro-interactions ------------------------------------------
// Each dock key is a cream face with a 2px deep side below. Press flattens the
// face onto the side (48 -> 50 px) in ~70 ms; release bounces it back in
// ~130 ms, and a valid tap waits kOpenDelayMs so the bounce is seen before the
// page switches (same timing the old launcher tiles used).

void HomeUI::OnDockPressAnim(void* var, int32_t value) {
    auto* k = static_cast<DockKey*>(var);
    if (k == nullptr || k->face == nullptr) {
        return;
    }
    lv_obj_set_height(k->face, value);
}

void HomeUI::SetDockKeyPressed(int index, bool pressed) {
    if (index < 0 || index >= kDockKeyCount) {
        return;
    }
    DockKey& k = dock_keys_[index];
    if (k.face == nullptr) {
        return;
    }
    lv_anim_delete(&k, OnDockPressAnim);
    const int target = pressed ? (kDeskDockH + 2) : kDeskDockH;
    if (!kEnableUiAnim) {
        lv_obj_set_height(k.face, target);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &k);
    lv_anim_set_exec_cb(&a, OnDockPressAnim);
    lv_anim_set_values(&a, lv_obj_get_height(k.face), target);
    lv_anim_set_duration(&a, pressed ? kPressDownMs : kPressUpMs);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

void HomeUI::OnDeskOpenTimer(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    self.desk_open_timer_ = nullptr;
    self.DispatchHotspot(self.desk_pending_action_, self.desk_pending_data_);
}

bool HomeUI::DeskHitStage(int x, int y) const {
    return x >= 12 && x <= 228 && y >= 30 && y <= 152;
}

// ---- desk stage channels: long-press picker -------------------------------

void HomeUI::StopStageLongPress() {
    if (stage_long_timer_ != nullptr) {
        lv_timer_delete(stage_long_timer_);
        stage_long_timer_ = nullptr;
    }
}

void HomeUI::StopStageBarHideTimer() {
    if (stage_bar_hide_timer_ != nullptr) {
        lv_timer_delete(stage_bar_hide_timer_);
        stage_bar_hide_timer_ = nullptr;
    }
}

void HomeUI::HideStageBarLocked() {
    StopStageBarHideTimer();
    stage_bar_pressed_ = -1;
    stage_bar_dismiss_ = false;
    if (stage_ != nullptr && stage_->channel_bar_visible()) {
        stage_->ShowChannelBar(false);
    }
}

void HomeUI::OnStageLongPress(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    self.stage_long_timer_ = nullptr;
    if (self.active_page_ != Page::kLauncher || self.desk_ai_ || self.stage_ == nullptr) {
        return;
    }
    self.stage_long_fired_ = true;
    self.stage_->ShowChannelBar(true);
    self.StopStageBarHideTimer();
    self.stage_bar_hide_timer_ = lv_timer_create(OnStageBarHide, kStageBarAutoHideMs, &self);
    if (self.stage_bar_hide_timer_ != nullptr) {
        lv_timer_set_repeat_count(self.stage_bar_hide_timer_, 1);
    }
}

void HomeUI::OnStageBarHide(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    self.stage_bar_hide_timer_ = nullptr;
    if (self.active_page_ == Page::kLauncher && self.stage_ != nullptr) {
        self.stage_->ShowChannelBar(false);
    }
    self.stage_bar_pressed_ = -1;
    self.stage_bar_dismiss_ = false;
}

void HomeUI::SelectStageChannelLocked(int channel) {
    if (stage_ == nullptr) {
        return;
    }
    const uint8_t prev = stage_->channel();
    stage_->SetChannel(static_cast<uint8_t>(channel));
    HideStageBarLocked();
    SaveStageStateLocked();
    if (prev != stage_->channel()) {
        if (stage_->channel() == StageManager::kChannelTheme) {
            stage_->Emit(StageManager::kPriNormal, "看看小猫～", 1800, "happy");
        } else {
            stage_->Emit(StageManager::kPriNormal, "回来啦～", 1800, "happy");
        }
    }
}

void HomeUI::TapStageLocked() {
    if (stage_ == nullptr) {
        return;
    }
    stage_->Poke();
}

void HomeUI::SaveStageStateLocked() {
    if (stage_ == nullptr) {
        return;
    }
    Settings settings("desk", true);
    settings.SetInt("stage_ch", stage_->channel());
}

// Refreshes the desk top-bar time/date. Called while the desk is visible (and
// once when it is shown), never while hidden. The minute/day caches keep the
// one-second tick from touching the labels unless the text actually changes.
void HomeUI::UpdateDeskClock() {
    if (launcher_time_ == nullptr || launcher_date_ == nullptr) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    const int minute_key = tm_now.tm_hour * 60 + tm_now.tm_min;
    if (minute_key != launcher_last_min_) {
        launcher_last_min_ = minute_key;
        char time_buf[8];
        snprintf(time_buf, sizeof(time_buf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
        lv_label_set_text(launcher_time_, time_buf);
    }

    const int day_key = tm_now.tm_yday;
    if (day_key != launcher_last_day_) {
        launcher_last_day_ = day_key;
        const int wd = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
        char date_buf[32];
        snprintf(date_buf, sizeof(date_buf), "%d月%d日 %s", tm_now.tm_mon + 1,
                 tm_now.tm_mday, kWeekdaysCn[wd]);
        lv_label_set_text(launcher_date_, date_buf);
    }
}

// Desk AI chat mode (B layout): a voice conversation no longer swaps to the
// full-screen eyes page. The desk stays up, the stage eyes follow the
// conversation and the dialogue text lands in the bubble under the stage.
void HomeUI::ShowAiLocked() {
    if (desk_ai_ && active_page_ == Page::kLauncher) {
        return;  // already on the desk in AI mode
    }
    StopStageLongPress();
    HideStageBarLocked();
    desk_ai_ = true;
    if (active_page_ != Page::kLauncher) {
        // Any app page gives way to the desk so the stage can answer.
        ShowLauncherLocked();
    }
    if (stage_ != nullptr) {
        stage_->SetAiMode(true);
    }
    UpdateDeskAiChromeLocked();
}

void HomeUI::EndAi() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (!lock || !desk_ai_) {
        return;
    }
    desk_ai_ = false;
    ai_phase_ = AiPhase::kListening;
    if (active_page_ != Page::kLauncher) {
        ShowLauncherLocked();
    }
    if (stage_ != nullptr) {
        stage_->SetAiMode(false);
        stage_->Emit(StageManager::kPriNormal, "聊完啦，随时叫我～", 2400, "happy");
    }
    UpdateDeskAiChromeLocked();
}

void HomeUI::ApplyAiPhaseLocked(AiPhase phase) {
    ai_phase_ = phase;
    if (desk_ai_pill_label_ == nullptr) {
        return;
    }
    const char* text = "在听";
    switch (phase) {
        case AiPhase::kThinking:
            text = "在想";
            break;
        case AiPhase::kSpeaking:
            text = "在说";
            break;
        case AiPhase::kListening:
        default:
            break;
    }
    if (strcmp(lv_label_get_text(desk_ai_pill_label_), text) != 0) {
        lv_label_set_text(desk_ai_pill_label_, text);
    }
}

void HomeUI::SetAiPhase(AiPhase phase) {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (!lock) {
        return;
    }
    ApplyAiPhaseLocked(phase);
}

// While a conversation runs on the desk the top bar shows the status capsule
// instead of the water shortcut; idle restores the water shortcut.
void HomeUI::UpdateDeskAiChromeLocked() {
    if (desk_water_ != nullptr) {
        if (desk_ai_) {
            lv_obj_add_flag(desk_water_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(desk_water_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (desk_ai_pill_ != nullptr) {
        if (desk_ai_) {
            lv_obj_remove_flag(desk_ai_pill_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(desk_ai_pill_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (desk_ai_) {
        ApplyAiPhaseLocked(ai_phase_);
    }
}

void HomeUI::OnAiChatMessage(const char* role, const char* content) {
    if (display_ == nullptr) {
        return;  // called before Init()
    }
    DisplayLockGuard lock(display_);
    if (!lock || !desk_ai_ || stage_ == nullptr) {
        return;
    }
    if (content == nullptr) {
        content = "";
    }
    if (content[0] != '\0' && active_page_ != Page::kLauncher) {
        ShowLauncherLocked();  // keep the dialogue visible on the desk
    }
    stage_->AiMessage(role, content);
    // The recognizer has delivered the user's words: the assistant is now
    // waiting for / generating its answer ("在想") until TTS starts ("在说").
    if (role != nullptr && strcmp(role, "user") == 0 && content[0] != '\0') {
        ApplyAiPhaseLocked(AiPhase::kThinking);
    }
}

void HomeUI::OnAiEmotion(const char* emotion) {
    if (display_ == nullptr || emotion == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (!lock || !desk_ai_ || stage_ == nullptr) {
        return;
    }
    stage_->AiEmotion(emotion);
}

void HomeUI::ShowClockLocked() {
    LeaveAlbumIfNeededLocked();
    StopAlarmHold();
    active_page_ = Page::kClock;
    if (on_wake_) {
        on_wake_();
    }
    if (clock_screen_ != nullptr) {
        // Paint the face instantly for the current minute (no flip on entry).
        time_t now = time(nullptr);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        char hour_buf[4];
        char min_buf[4];
        snprintf(hour_buf, sizeof(hour_buf), "%02d", tm_now.tm_hour);
        snprintf(min_buf, sizeof(min_buf), "%02d", tm_now.tm_min);
        SetFlipCardText(0, hour_buf, false);
        SetFlipCardText(1, min_buf, false);
        clock_last_min_key_ = tm_now.tm_hour * 60 + tm_now.tm_min;
        UpdateClockAlarmPill();
        lv_screen_load(clock_screen_);
        UpdateClock();
    }
}

void HomeUI::UpdateClock() {
    if (active_page_ == Page::kLauncher) {
        UpdateDeskClock();
        UpdateDeskStageStatus();
    }

    // Ringing: replay the chime every 3 s and auto-snooze/dismiss after the
    // timeout. The ringing page covers the clock face, so the flip bookkeeping
    // is dropped while it is up.
    if (alarm_ringing_) {
        const int ticks =
            static_cast<int>((esp_timer_get_time() - alarm_ring_start_us_) / 1000000);
        const int chime_index = ticks / 3;
        if (chime_index != alarm_ring_chime_tick_) {
            alarm_ring_chime_tick_ = chime_index;
            if (on_alarm_sound_) {
                on_alarm_sound_();
            }
        }
        if (ticks >= kAlarmRingTimeoutS) {
            if (alarm_snooze_count_ < kAlarmSnoozeMax) {
                SnoozeAlarmLocked();
            } else {
                DismissAlarmLocked(true);
            }
        }
        clock_last_min_key_ = -1;
        return;
    }
    CheckAlarmsTick();
    if (alarm_ringing_) {
        clock_last_min_key_ = -1;
        return;
    }

    if (clock_screen_ == nullptr) {
        return;
    }
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    if (clock_date_ != nullptr) {
        const int day_key = tm_now.tm_yday;
        if (day_key != clock_last_day_) {
            clock_last_day_ = day_key;
            const int wd = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
            char date_buf[32];
            snprintf(date_buf, sizeof(date_buf), "%d月%d日 %s", tm_now.tm_mon + 1,
                     tm_now.tm_mday, kWeekdaysCn[wd]);
            lv_label_set_text(clock_date_, date_buf);
        }
    }

    // The face only flips while it is on screen; leaving the page resets the
    // minute cache so re-entering paints instantly in ShowClockLocked().
    if (active_page_ != Page::kClock) {
        clock_last_min_key_ = -1;
        return;
    }

    const int minute_key = tm_now.tm_hour * 60 + tm_now.tm_min;
    if (minute_key != clock_last_min_key_) {
        clock_last_min_key_ = minute_key;
        char hour_buf[4];
        char min_buf[4];
        snprintf(hour_buf, sizeof(hour_buf), "%02d", tm_now.tm_hour);
        snprintf(min_buf, sizeof(min_buf), "%02d", tm_now.tm_min);
        SetFlipCardText(0, hour_buf, true);
        SetFlipCardText(1, min_buf, true);
        UpdateClockAlarmPill();
    }
    UpdateClockSeconds(tm_now.tm_sec);
}

// The second bar is a 160x4 fill growing left to right once per second.
void HomeUI::UpdateClockSeconds(int sec) {
    if (clock_sec_fill_ == nullptr) {
        return;
    }
    int w = (sec * kClockSecBarW) / 60;
    if (w < kClockSecBarH) {
        w = kClockSecBarH;
    }
    if (lv_obj_get_width(clock_sec_fill_) != w) {
        lv_obj_set_width(clock_sec_fill_, w);
    }
}

// Alarm entry pill: shows the snooze time if one is pending, otherwise the
// nearest enabled alarm, otherwise just the label "闹钟".
void HomeUI::UpdateClockAlarmPill() {
    if (clock_alarm_label_ == nullptr) {
        return;
    }
    char buf[16];
    bool found = false;
    if (alarm_snooze_deadline_ > 0) {
        time_t s = static_cast<time_t>(alarm_snooze_deadline_);
        struct tm t;
        localtime_r(&s, &t);
        snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
        found = true;
    } else if (AlarmTimeSynced()) {
        time_t now = time(nullptr);
        time_t best = 0;
        for (int i = 0; i < alarm_count_; ++i) {
            if (!alarms_[i].enabled) {
                continue;
            }
            time_t cand = 0;
            if (!AlarmNextOccurrence(alarms_[i], now, &cand)) {
                continue;
            }
            if (!found || cand < best) {
                best = cand;
                found = true;
            }
        }
        if (found) {
            struct tm t;
            localtime_r(&best, &t);
            snprintf(buf, sizeof(buf), "%02d:%02d", t.tm_hour, t.tm_min);
        }
    }
    lv_label_set_text(clock_alarm_label_, found ? buf : "闹钟");
}

void HomeUI::SetReturnHomeCallback(std::function<void()> cb) {
    on_return_home_ = std::move(cb);
}

void HomeUI::ReturnHomeFromGesture() {
    const Page from = active_page_;
    if (on_return_home_) {
        on_return_home_();
    }
    ShowLauncherLocked();
    if (stage_ == nullptr) {
        return;
    }
    // Return show: the character reacts to what was just done in the app.
    // Events posted while the app page was up (e.g. "recording saved") are
    // still queued and play right after this line.
    switch (from) {
        case Page::kClock: {
            char buf[32];
            time_t now = time(nullptr);
            struct tm tm_now;
            localtime_r(&now, &tm_now);
            if (tm_now.tm_year + 1900 >= 2020) {
                snprintf(buf, sizeof(buf), "现在 %d 点 %d 分", tm_now.tm_hour, tm_now.tm_min);
                stage_->Emit(StageManager::kPriNormal, buf, 2400);
            }
            break;
        }
        case Page::kPomodoro:
        case Page::kPomoSettings:
            if (pomo_phase_state_ != Phase::kIdle) {
                if (!pomo_running_) {
                    stage_->Emit(StageManager::kPriNormal, "专注暂停中，记得回来", 2400);
                } else if (pomo_phase_state_ == Phase::kFocus) {
                    stage_->Emit(StageManager::kPriNormal, "专注继续，加油！", 2200);
                } else {
                    stage_->Emit(StageManager::kPriNormal, "休息一下，别急～", 2200);
                }
            }
            break;
        case Page::kWater:
            stage_->Emit(StageManager::kPriNormal, "喝了口水，真舒服～", 2400, "happy");
            break;
        case Page::kAlbum:
            if (album_count_ > 0) {
                char buf[32];
                snprintf(buf, sizeof(buf), "一共 %d 张回忆", album_count_);
                stage_->Emit(StageManager::kPriNormal, buf, 2400);
            }
            break;
        default:
            break;
    }
}

// Stage status line: while a pomodoro phase is active (running or paused), the
// bubble shows the countdown instead of the idle rotation. Updated once a
// second from UpdateClock() while the desk is visible; SetStatusLine() drops
// identical text, so the label is only touched when the minute changes.
void HomeUI::UpdateDeskStageStatus() {
    if (stage_ == nullptr) {
        return;
    }
    char buf[48];
    buf[0] = '\0';
    if (pomo_phase_state_ != Phase::kIdle) {
        int remaining = pomo_remaining_;
        if (pomo_running_ && pomo_deadline_us_ > 0) {
            int64_t left = (pomo_deadline_us_ - esp_timer_get_time()) / 1000000;
            remaining = static_cast<int>(std::max<int64_t>(0, left));
        }
        const char* lead = "暂停中";
        if (pomo_running_) {
            if (pomo_phase_state_ == Phase::kFocus) {
                lead = "专注中";
            } else if (pomo_phase_state_ == Phase::kLongBreak) {
                lead = "长休息中";
            } else {
                lead = "休息中";
            }
        }
        if (remaining < 60) {
            snprintf(buf, sizeof(buf), "%s · 还剩 %d 秒", lead, remaining);
        } else {
            snprintf(buf, sizeof(buf), "%s · 还剩 %d 分", lead, (remaining + 59) / 60);
        }
    }
    stage_->SetStatusLine(buf);
}

// Back one level, the way a hardware back key would pop the stack:
// settings -> pomodoro -> launcher. Leaving the settings page saves the
// edited durations, matching what the "完成" button does -- otherwise a
// gesture-back would silently discard the changes.
void HomeUI::GoBackFromGesture() {
    // Alarm pages pop one level at a time; the ringing page treats the swipe as
    // "dismiss".
    if (active_page_ == Page::kRing) {
        DismissAlarmLocked(true);
        return;
    }
    if (active_page_ == Page::kAlarmEdit) {
        CommitAlarmEditLocked();
        ShowAlarmListLocked();
        return;
    }
    if (active_page_ == Page::kAlarmList) {
        ShowClockLocked();
        return;
    }
    if (active_page_ == Page::kPomoSettings) {
        SaveDurations();
        ShowPomodoroLocked();
        return;
    }
    if (active_page_ == Page::kRecorderName) {
        VoiceRecorder::GetInstance().CancelNaming();
        ShowRecorderDetailLocked(rec_detail_id_);
        return;
    }
    if (active_page_ == Page::kRecorderRecording) {
        FinishRecordingLocked();
        return;
    }
    if (active_page_ == Page::kRecorderDetail) {
        VoiceRecorder::GetInstance().StopPlayback();
        ShowRecorderListLocked();
        return;
    }
    ReturnHomeFromGesture();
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
    } else if (code == LV_EVENT_PRESSING) {
        self.HandleGlobalMove(p.x, p.y);
    } else if (code == LV_EVENT_RELEASED) {
        self.HandleGlobalRelease(p.x, p.y);
    }
}

void HomeUI::HandleGlobalPress(int x, int y) {
    touch_down_x_ = x;
    touch_down_y_ = y;
    touch_down_valid_ = true;
    if (active_page_ != Page::kLauncher && stage_ != nullptr && stage_->channel_bar_visible()) {
        HideStageBarLocked();  // a press on another page drops a stale picker
    }
    if (active_page_ == Page::kWater) {
        StirWater(x, y);
    } else if (active_page_ == Page::kLauncher) {
        // A pending open from the previous tap is superseded by this press.
        if (desk_open_timer_ != nullptr) {
            lv_timer_delete(desk_open_timer_);
            desk_open_timer_ = nullptr;
        }
        if (dock_pressed_key_ >= 0) {
            const int key = dock_pressed_key_;
            dock_pressed_key_ = -1;
            SetDockKeyPressed(key, false);
        }
        stage_pressed_ = false;
        // Channel picker is open: this press picks a pill or dismisses the bar.
        if (stage_ != nullptr && stage_->channel_bar_visible()) {
            StopStageLongPress();
            StopStageBarHideTimer();
            stage_bar_dismiss_ = true;
            stage_bar_pressed_ = stage_->ChannelBarHit(x, y);
            return;
        }
        const int dock_key = DockKeyAt(x, y);
        if (dock_key >= 0) {
            dock_pressed_key_ = dock_key;
            SetDockKeyPressed(dock_key, true);
        } else if (DeskHitStage(x, y)) {
            stage_pressed_ = true;
            // Hold the stage to open the channel picker (not during a dialogue,
            // where the stage belongs to the assistant).
            if (stage_ != nullptr && !desk_ai_) {
                StopStageLongPress();
                stage_long_fired_ = false;
                stage_long_timer_ = lv_timer_create(OnStageLongPress, kStageLongPressMs, this);
                if (stage_long_timer_ != nullptr) {
                    lv_timer_set_repeat_count(stage_long_timer_, 1);
                }
            }
        }
    } else if (active_page_ == Page::kRecorderList && rec_list_view_ != nullptr) {
        rec_list_scroll_base_ = lv_obj_get_scroll_y(rec_list_view_);
        rec_row_pressed_ = RecorderRowAt(x, y);
        if (rec_row_pressed_ >= 0) {
            UpdateRecorderListRowsLocked();  // highlight the row under the finger
        }
    } else if (active_page_ == Page::kAi) {
        ai_dragging_ = false;
        ai_look_x_ = x;
    } else if (active_page_ == Page::kAlbum) {
        // Holding the photo for kAlbumLongPressMs toggles upload mode. The
        // one-shot timer is cancelled by a drag (HandleGlobalMove) or release.
        StopAlbumLongTimer();
        album_long_press_fired_ = false;
        album_long_timer_ = lv_timer_create(OnAlbumLongPress, kAlbumLongPressMs, nullptr);
        if (album_long_timer_ != nullptr) {
            lv_timer_set_repeat_count(album_long_timer_, 1);
        }
    } else if (active_page_ == Page::kAlarmEdit) {
        // Holding an hour/minute stepper repeats it after a short delay.
        StopAlarmHold();
        const int best = HitTestHotspot(x, y);
        if (best >= 0 && hotspots_[best].action == kActAlarmStep) {
            alarm_hold_data_ = hotspots_[best].data;
            alarm_hold_fired_ = false;
            alarm_hold_delay_ = lv_timer_create(OnAlarmHoldDelay, kAlarmHoldDelayMs, this);
            if (alarm_hold_delay_ != nullptr) {
                lv_timer_set_repeat_count(alarm_hold_delay_, 1);
            }
        }
    }
}

void HomeUI::HandleGlobalMove(int x, int y) {
    // Drag handling lives in LVGL: it owns the scroll gesture for the launcher
    // and stirs the water through the canvas PRESSING callback. The AI screen
    // has no scrollable content, so a drag there is free for the eyes to follow.
    if (active_page_ == Page::kAlbum && album_long_timer_ != nullptr) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy > kAlbumLongSlopPx * kAlbumLongSlopPx) {
            StopAlbumLongTimer();  // a moving finger is a flick, not a long press
        }
    }
    if (active_page_ == Page::kAlarmEdit &&
        (alarm_hold_delay_ != nullptr || alarm_hold_repeat_ != nullptr)) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy > kAlarmHoldSlopPx * kAlarmHoldSlopPx) {
            StopAlarmHold();  // finger slid off the stepper: cancel the hold
        }
    }
    // Holding the stage: sliding the finger cancels the channel picker.
    if (active_page_ == Page::kLauncher && stage_pressed_ && stage_long_timer_ != nullptr) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy > kStageLongSlopPx * kStageLongSlopPx) {
            StopStageLongPress();
        }
    }
    if (active_page_ == Page::kLauncher && (dock_pressed_key_ >= 0 || stage_pressed_)) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy > kDockCancelSlopPx * kDockCancelSlopPx) {
            if (dock_pressed_key_ >= 0) {
                const int key = dock_pressed_key_;
                dock_pressed_key_ = -1;
                SetDockKeyPressed(key, false);
            }
            stage_pressed_ = false;  // finger slid off: no poke
        }
    }
    if (active_page_ == Page::kRecorderList && rec_list_view_ != nullptr &&
        rec_row_pressed_ >= 0) {
        const int delta = lv_obj_get_scroll_y(rec_list_view_) - rec_list_scroll_base_;
        if (delta > 2 || delta < -2) {
            rec_row_pressed_ = -1;  // the touch became a scroll
            UpdateRecorderListRowsLocked();
        }
    }
    if (active_page_ == Page::kAi && touch_down_valid_ && display_ != nullptr) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (!ai_dragging_ && dx * dx + dy * dy > kAiTapSlopPx * kAiTapSlopPx) {
            ai_dragging_ = true;
        }
        if (ai_dragging_ && std::abs(x - ai_look_x_) >= kAiLookStepPx) {
            ai_look_x_ = x;
            // Screen centre (120, 120) is straight ahead; edges map to +-1.
            const float nx = std::clamp((x - LV_HOR_RES / 2) / (LV_HOR_RES / 2.0f - 10.0f),
                                        -1.0f, 1.0f);
            display_->LookAt(nx, 1.0f);
        }
    }
}

void HomeUI::HandleAiTap(int x, int y)
{
    if (ai_dragging_) {
        return;
    }
    const int dx = x - touch_down_x_;
    const int dy = y - touch_down_y_;
    if (dx * dx + dy * dy > kAiTapSlopPx * kAiTapSlopPx) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    const bool same_cluster =
        ai_tap_count_ > 0 && (now - ai_last_tap_us_) <= kAiTapWindowUs &&
        std::abs(x - ai_tap_x_) <= kAiTapClusterPx && std::abs(y - ai_tap_y_) <= kAiTapClusterPx;
    ai_tap_count_ = same_cluster ? ai_tap_count_ + 1 : 1;
    ai_last_tap_us_ = now;
    ai_tap_x_ = x;
    ai_tap_y_ = y;
    if (display_ == nullptr) {
        return;
    }
    if (ai_tap_count_ >= kAiTapComboCount) {
        // Third quick tap: it has had enough.
        ai_tap_count_ = 0;
        ai_last_tap_us_ = 0;
        display_->ReactEmotion("angry", kAiReactMs);
    } else if (ai_tap_count_ == 2) {
        display_->ReactEmotion("confused", kAiReactMs);
    } else {
        display_->ReactEmotion("happy", kAiReactMs);
    }
}

void HomeUI::HandleGlobalRelease(int x, int y) {
    if (!touch_down_valid_) return;
    touch_down_valid_ = false;

    if (active_page_ == Page::kAlbum) {
        StopAlbumLongTimer();
        if (album_long_press_fired_) {
            // The long press already toggled upload mode; swallow this release
            // so it is not mistaken for a tap on the photo (or on "完成").
            album_long_press_fired_ = false;
            return;
        }
    }

    // Alarm editor steppers: a press that turned into a hold already stepped
    // the value, so swallow its release instead of adding one more step.
    if (active_page_ == Page::kAlarmEdit) {
        const bool fired = alarm_hold_fired_;
        StopAlarmHold();
        if (fired) {
            return;
        }
    }

    // Desk (kLauncher): a tap on the stage pokes the eyes; a tap on a dock key
    // plays its bounce and then opens the app after kOpenDelayMs. Touches that
    // hit neither fall through to the generic hotspot path below (water pill).
    if (active_page_ == Page::kLauncher) {
        // Channel picker: a tap on a pill selects it; anywhere else dismisses.
        if (stage_bar_dismiss_) {
            const int hit = stage_bar_pressed_;
            stage_bar_dismiss_ = false;
            stage_bar_pressed_ = -1;
            if (hit >= 0 && stage_ != nullptr && stage_->channel_bar_visible() &&
                stage_->ChannelBarHit(x, y) == hit) {
                SelectStageChannelLocked(hit);
            } else {
                HideStageBarLocked();
            }
            return;
        }
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        const bool tap_ok = dx * dx + dy * dy <= kDockTapSlopPx * kDockTapSlopPx;
        if (stage_pressed_) {
            StopStageLongPress();
            stage_pressed_ = false;
            if (stage_long_fired_) {
                stage_long_fired_ = false;  // the hold opened the picker; swallow the release
                return;
            }
            if (tap_ok && stage_ != nullptr) {
                TapStageLocked();
            }
            return;
        }
        if (dock_pressed_key_ >= 0) {
            const int key = dock_pressed_key_;
            dock_pressed_key_ = -1;
            SetDockKeyPressed(key, false);
            if (!tap_ok) {
                return;
            }
            if (kEnableUiAnim) {
                desk_pending_action_ = dock_keys_[key].action;
                desk_pending_data_ = 0;
                desk_open_timer_ = lv_timer_create(OnDeskOpenTimer, kOpenDelayMs, this);
                lv_timer_set_repeat_count(desk_open_timer_, 1);
            } else {
                DispatchHotspot(dock_keys_[key].action, 0);
            }
            return;
        }
    }

    // Recorder list: a drag scrolls (LVGL owns the gesture), a tap opens the
    // item under the finger. Releases that started inside the viewport are
    // consumed here so the record button's expanded hotspot below can never
    // fire underneath the list.
    if (active_page_ == Page::kRecorderList && rec_list_view_ != nullptr) {
        const bool from_list = touch_down_y_ >= kRecListY &&
                               touch_down_y_ < kRecListY + kRecListViewH;
        if (from_list || rec_row_pressed_ >= 0) {
            const int dx = x - touch_down_x_;
            const int dy = y - touch_down_y_;
            const int delta = lv_obj_get_scroll_y(rec_list_view_) - rec_list_scroll_base_;
            const int open_idx = rec_row_pressed_;
            rec_row_pressed_ = -1;
            UpdateRecorderListRowsLocked();
            if (delta > 3 || delta < -3) {
                return;  // scrolled: not a tap
            }
            if (from_list && dx * dx + dy * dy <= kRecTapSlopPx * kRecTapSlopPx &&
                open_idx >= 0 && open_idx < static_cast<int>(rec_list_items_.size())) {
                ShowRecorderDetailLocked(rec_list_items_[open_idx].id);
            }
            return;
        }
    }

    // Bottom-edge swipe to go back. This works on every page above the
    // launcher, including the AI chat screen whose child widgets swallow
    // object-level events. Only gestures that begin inside the bottom strip
    // count, so a drag that starts on a button or in the middle of the page
    // keeps its normal meaning.
    if (active_page_ != Page::kLauncher) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        const int adx = dx < 0 ? -dx : dx;
        const bool from_bottom = touch_down_y_ >= LV_VER_RES - kSwipeReturnZoneH;
        const bool upward = dy <= -kSwipeReturnRise;
        const bool vertical = (-dy) >= kSwipeReturnSlopeN * adx;
        if (kLogBackGesture) {
            ESP_LOGI(TAG,
                     "back-gesture: page=%d start=(%d,%d) end=(%d,%d) d=(%d,%d) "
                     "from_bottom=%d upward=%d vertical=%d",
                     static_cast<int>(active_page_), touch_down_x_, touch_down_y_, x, y, dx,
                     dy, from_bottom, upward, vertical);
        }
        if (from_bottom && upward && vertical) {
            // In upload mode the same swipe first drops back to the photo.
            if (active_page_ == Page::kAlbum && album_upload_) {
                ExitAlbumUploadLocked();
                return;
            }
            GoBackFromGesture();
            return;
        }
    }

    // Album (desk standee): a horizontal flick steps to the next/previous
    // photo and wraps around; a tap only brings the counter pill back. Other
    // drags are swallowed so no button from another page can fire here.
    if (active_page_ == Page::kAlbum) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        const int adx = dx < 0 ? -dx : dx;
        const int ady = dy < 0 ? -dy : dy;
        if (album_upload_) {
            // Overlay is up: only the "完成" pill (or a long press / the
            // bottom-edge swipe handled above) leaves upload mode.
            if (dx * dx + dy * dy <= kAlbumTapSlopPx * kAlbumTapSlopPx && AlbumDoneHit(x, y)) {
                ExitAlbumUploadLocked();
            }
            return;
        }
        if (adx >= kAlbumSwipePx && adx >= 2 * ady) {
            ShowAlbumPhoto(album_index_ + (dx < 0 ? 1 : -1));
            ShowAlbumChip(true);
        } else if (adx * adx + ady * ady <= kAlbumTapSlopPx * kAlbumTapSlopPx) {
            ShowAlbumChip(true);
        }
        return;
    }

    // AI screen (desk pet): tap = reaction, quick combo = confused/angry,
    // drag = look at the finger. No hotspots live on this page.
    if (active_page_ == Page::kAi) {
        HandleAiTap(x, y);
        return;
    }

    // Double tap on the water canvas resets the puddle. Single taps and
    // drags only stir the water through HandleGlobalPress/Move.
    if (active_page_ == Page::kWater) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy < 400) {
            int64_t now = esp_timer_get_time();
            if (water_last_tap_us_ != 0 &&
                now - water_last_tap_us_ < 350 * 1000 &&
                (x - water_tap_x_) * (x - water_tap_x_) +
                    (y - water_tap_y_) * (y - water_tap_y_) < 900) {
                ResetWater();
                water_last_tap_us_ = 0;
            } else {
                water_last_tap_us_ = now;
                water_tap_x_ = x;
                water_tap_y_ = y;
            }
        }
    }

    // Button clicks resolved by absolute coordinates, independent of LVGL
    // object hit-testing. On the desk only the water pill reaches here: dock
    // keys and the stage are handled above.
    int best = HitTestHotspot(x, y);
    if (best >= 0) {
        DispatchHotspot(hotspots_[best].action, hotspots_[best].data);
    }
}

// Resolve which hotspot a touch point belongs to.
//
// Pass 1 -- the point is inside a hotspot's (expanded) rect. When expanded rects
// overlap, the hotspot whose centre is nearest wins, so adjacent buttons stay
// predictable.
//
// Pass 2 -- nothing was hit, but some hotspot is within kHotspotSlopPx. Taps are
// dispatched on RELEASED, by which time the finger has rolled a few pixels away
// from where it landed; and the settings page has controls whose rect ends 8px
// from the panel edge. Without this pass a dead-on tap could resolve to nothing
// at all, which is what "按不到" feels like. Distance is measured to the rect,
// not to its centre, so corner-adjacent targets (完成 vs the first row's "+")
// still separate cleanly.
//
// The launcher keeps exact-only matching: its cards are large targets and a
// slop hit there would open the wrong app.
int HomeUI::HitTestHotspot(int x, int y) {
    const bool allow_slop = (active_page_ != Page::kLauncher);
    int best = -1;
    int64_t best_dist = 0;
    int best_near = -1;
    int64_t best_near_d2 = 0;

    for (int i = 0; i < hotspot_count_; ++i) {
        Hotspot& h = hotspots_[i];
        if (h.page != active_page_ || h.obj == nullptr) continue;
        if (lv_obj_has_flag(h.obj, LV_OBJ_FLAG_HIDDEN)) continue;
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
            continue;
        }

        if (!allow_slop) continue;
        int dx = 0;
        int dy = 0;
        if (x < area.x1) dx = area.x1 - x;
        else if (x > area.x2) dx = x - area.x2;
        if (y < area.y1) dy = area.y1 - y;
        else if (y > area.y2) dy = y - area.y2;
        int64_t d2 = static_cast<int64_t>(dx) * dx + static_cast<int64_t>(dy) * dy;
        if (d2 > static_cast<int64_t>(kHotspotSlopPx) * kHotspotSlopPx) continue;
        if (best_near < 0 || d2 < best_near_d2) {
            best_near = i;
            best_near_d2 = d2;
        }
    }

    return best >= 0 ? best : best_near;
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
        case kActOpenAi:
            ShowAiLocked();
            break;
        case kActOpenClock:
            ShowClockLocked();
            break;
        case kActOpenAlarms:
            ShowAlarmListLocked();
            break;
        case kActAlarmAdd:
            if (alarm_count_ < kMaxAlarms) {
                ShowAlarmEditLocked(alarm_count_, true);
            }
            break;
        case kActAlarmEdit:
            if (data >= 0 && data < alarm_count_) {
                ShowAlarmEditLocked(data, false);
            }
            break;
        case kActAlarmToggle:
            ToggleAlarmLocked(data);
            break;
        case kActAlarmBack:
        case kActAlarmDone:
            CommitAlarmEditLocked();
            ShowAlarmListLocked();
            break;
        case kActAlarmDelete:
            if (!alarm_edit_is_new_ && alarm_edit_index_ >= 0 &&
                alarm_edit_index_ < alarm_count_) {
                for (int i = alarm_edit_index_; i + 1 < alarm_count_; ++i) {
                    alarms_[i] = alarms_[i + 1];
                }
                alarm_count_--;
                SaveAlarms();
            }
            ShowAlarmListLocked();
            break;
        case kActAlarmStep: {
            const int col = data / 2;
            const int step = (data % 2) == 1 ? 1 : -1;
            if (col == 0) {
                alarm_edit_hour_ = (alarm_edit_hour_ + step + 24) % 24;
            } else {
                alarm_edit_min_ = (alarm_edit_min_ + step + 60) % 60;
            }
            UpdateAlarmEditUi();
            break;
        }
        case kActAlarmRepeat:
            if (data >= 0 && data < 3) {
                alarm_edit_repeat_ = data;
                UpdateAlarmEditUi();
            }
            break;
        case kActAlarmDismiss:
            DismissAlarmLocked(true);
            break;
        case kActAlarmSnooze:
            SnoozeAlarmLocked();
            break;
        case kActOpenPomo:
            ShowPomodoroLocked();
            break;
        case kActOpenWater:
            ShowWaterLocked();
            break;
        case kActWaterReset:
            if (active_page_ == Page::kWater) {
                ResetWater();
            }
            break;
        case kActOpenAlbum:
            ShowAlbumLocked();
            break;
        case kActOpenRecorder:
            ShowRecorderLocked();
            break;
        case kActRecRecord: {
            if (VoiceRecorder::GetInstance().StartRecording()) {
                ShowRecorderRecordingLocked();
            }
            break;
        }
        case kActRecStopRecord:
            FinishRecordingLocked();
            break;
        case kActRecOpenItem:
            if (data >= 0 && data < static_cast<int>(rec_list_items_.size())) {
                ShowRecorderDetailLocked(rec_list_items_[data].id);
            }
            break;
        case kActRecPlayPause: {
            VoiceRecorder& vr = VoiceRecorder::GetInstance();
            if (!rec_detail_id_.empty()) {
                if (vr.PlayingId() == rec_detail_id_ && vr.IsPlaying()) {
                    vr.TogglePlayback();
                } else {
                    vr.Play(rec_detail_id_);
                }
                UpdateRecorderDetailUi();
            }
            break;
        }
        case kActRecRename:
            StartRecorderNamingForDetail();
            break;
        case kActRecDelete: {
            if (rec_detail_id_.empty()) {
                break;
            }
            if (!rec_delete_armed_) {
                rec_delete_armed_ = true;
                rec_delete_arm_us_ = esp_timer_get_time();
                if (rec_delete_label_ != nullptr) {
                    lv_label_set_text(rec_delete_label_, "再点确认");
                }
                if (rec_delete_btn_ != nullptr) {
                    lv_obj_set_style_bg_color(rec_delete_btn_, lv_color_hex(kRecAccentDeep), 0);
                    lv_obj_set_style_text_color(rec_delete_label_, lv_color_hex(kRecText), 0);
                }
                break;
            }
            const std::string id = rec_detail_id_;
            DisarmRecorderDelete();
            VoiceRecorder::GetInstance().Delete(id);
            rec_detail_id_.clear();
            ShowRecorderListLocked();
            break;
        }
        case kActRecBack:
            VoiceRecorder::GetInstance().StopPlayback();
            ShowRecorderListLocked();
            break;
        case kActRecNameCancel:
            VoiceRecorder::GetInstance().CancelNaming();
            ShowRecorderDetailLocked(rec_detail_id_);
            break;
        case kActRecNameMid: {
            VoiceRecorder& vr = VoiceRecorder::GetInstance();
            const auto st = vr.NamingState();
            if (st == VoiceRecorder::NameState::kResult ||
                st == VoiceRecorder::NameState::kFailed) {
                vr.RetryNaming();
                UpdateRecorderNamingUi();
            }
            break;
        }
        case kActRecNamePrimary: {
            VoiceRecorder& vr = VoiceRecorder::GetInstance();
            const auto st = vr.NamingState();
            if (st == VoiceRecorder::NameState::kListening) {
                vr.StopNaming();
                UpdateRecorderNamingUi();
            } else if (st == VoiceRecorder::NameState::kResult) {
                vr.ConfirmNaming();
                if (vr.NamingState() == VoiceRecorder::NameState::kIdle) {
                    ShowRecorderDetailLocked(rec_detail_id_);
                } else {
                    UpdateRecorderNamingUi();
                }
            }
            break;
        }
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

// ======================= Clock app: alarms =======================
// Same warm cream palette as the clock face. Up to kMaxAlarms alarms live in
// NVS (namespace "alarm"). The list and editor are ordinary app pages; the
// ringing page is a full-screen overlay that keeps the panel awake (through
// IsClockActive / CanEnterSleepMode) and replays the local chime until it is
// dismissed or snoozed. Wall-clock checks only run once the clock has been set
// by the server (year >= 2024), otherwise an unsynced board could ring at a
// random moment after a reboot.

void HomeUI::LoadAlarms() {
    Settings settings("alarm", false);
    alarm_count_ = std::clamp(static_cast<int>(settings.GetInt("n", 0)), 0, kMaxAlarms);
    for (int i = 0; i < kMaxAlarms; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "h%d", i);
        alarms_[i].hour = static_cast<uint8_t>(std::clamp(static_cast<int>(settings.GetInt(key, 7)), 0, 23));
        snprintf(key, sizeof(key), "m%d", i);
        alarms_[i].minute = static_cast<uint8_t>(std::clamp(static_cast<int>(settings.GetInt(key, 0)), 0, 59));
        snprintf(key, sizeof(key), "e%d", i);
        alarms_[i].enabled = settings.GetInt(key, 1) ? 1 : 0;
        snprintf(key, sizeof(key), "r%d", i);
        alarms_[i].repeat = static_cast<uint8_t>(std::clamp(static_cast<int>(settings.GetInt(key, 1)), 0, 2));
    }
}

void HomeUI::SaveAlarms() {
    Settings settings("alarm", true);
    settings.SetInt("n", alarm_count_);
    for (int i = 0; i < kMaxAlarms; ++i) {
        char key[8];
        snprintf(key, sizeof(key), "h%d", i);
        settings.SetInt(key, alarms_[i].hour);
        snprintf(key, sizeof(key), "m%d", i);
        settings.SetInt(key, alarms_[i].minute);
        snprintf(key, sizeof(key), "e%d", i);
        settings.SetInt(key, alarms_[i].enabled);
        snprintf(key, sizeof(key), "r%d", i);
        settings.SetInt(key, alarms_[i].repeat);
    }
}

void HomeUI::BuildAlarms() {
    // ---------------- alarm list page ----------------
    alarm_list_screen_ = CreateScreen();
    lv_obj_set_style_text_font(alarm_list_screen_, &rec_ui_14, 0);
    lv_obj_set_style_bg_color(alarm_list_screen_, lv_color_hex(kClockBg), 0);

    alarm_list_eyes_ = new MiniEyesBar();
    alarm_list_eyes_->Build(alarm_list_screen_, kClockInk, kClockBg, kClockCardRim);

    MakeLabel(alarm_list_screen_, "闹钟", &rec_ui_14, kClockInk, 14, 9);

    // Compact warning in the header, kept right of the mini eyes and left of
    // the "+" disc so it never collides with the first row.
    alarm_warn_label_ = MakeLabel(alarm_list_screen_, "未同步", &rec_ui_14,
                                  kAlarmWarn, 150, 9);

    // "+" add button, top-right: orange disc with two white bars.
    lv_obj_t* add_btn = MakeBox(alarm_list_screen_, 198, 1, 30, 30, 15, kClockAccent);
    MakeBox(add_btn, 8, 14, 14, 2, 1, 0xFFFFFF);
    MakeBox(add_btn, 14, 8, 2, 14, 1, 0xFFFFFF);
    RegisterHotspot(add_btn, kActAlarmAdd, Page::kAlarmList, 0, 8, 6);

    for (int i = 0; i < kMaxAlarms; ++i) {
        const int y = kAlarmListRowY + i * kAlarmListRowPitch;
        lv_obj_t* row = MakeRimBox(alarm_list_screen_, kAlarmListRowX, y, kAlarmListRowW,
                                   kAlarmListRowH, 16, kAlarmRowBg, kAlarmRowRim);
        // "07:30" is 86 px wide in the 32 px digits font (x=12..98); the repeat
        // label starts at 106 so the two never touch, and both are centred in
        // the 46 px row on their own line heights (23 px / 17 px).
        lv_obj_t* time_label =
            MakeLabel(row, "07:30", &font_launcher_time_32, kClockInk, 12, 11);
        lv_obj_t* repeat_label = MakeLabel(row, "每天", &rec_ui_14, kAlarmMuted, 106, 14);
        // Switch: 34x20 pill with a 16x16 white knob (knob x set in refresh).
        lv_obj_t* sw = MakeBox(row, 168, 13, 34, 20, 10, kAlarmSwitchOff);
        lv_obj_t* knob = MakeBox(sw, 2, 2, 16, 16, 8, 0xFFFFFF);
        alarm_row_[i] = row;
        alarm_row_time_[i] = time_label;
        alarm_row_repeat_[i] = repeat_label;
        alarm_row_switch_[i] = sw;
        alarm_row_knob_[i] = knob;
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(sw, LV_OBJ_FLAG_HIDDEN);
        RegisterHotspot(row, kActAlarmEdit, Page::kAlarmList, i, 0, 1);
        RegisterHotspot(sw, kActAlarmToggle, Page::kAlarmList, i, 8, 6);
    }

    alarm_empty_label_ = MakeLabel(alarm_list_screen_, "点右上角 + 新建闹钟", &rec_ui_14,
                                   kAlarmMuted, 0, 110);
    lv_obj_set_width(alarm_empty_label_, 240);
    lv_obj_set_style_text_align(alarm_empty_label_, LV_TEXT_ALIGN_CENTER, 0);
    AddSwipeUpLayer(alarm_list_screen_, kHintPink);

    // ---------------- alarm editor page ----------------
    alarm_edit_screen_ = CreateScreen();
    lv_obj_set_style_text_font(alarm_edit_screen_, &rec_ui_14, 0);
    lv_obj_set_style_bg_color(alarm_edit_screen_, lv_color_hex(kClockBg), 0);

    alarm_edit_eyes_ = new MiniEyesBar();
    alarm_edit_eyes_->Build(alarm_edit_screen_, kClockInk, kClockBg, kClockCardRim);

    lv_obj_t* back_btn =
        MakeRimBox(alarm_edit_screen_, 10, 2, 28, 28, 14, kAlarmRowBg, kAlarmRowRim);
    MakeCenteredLabel(back_btn, MATERIAL_SYMBOLS_ARROW_BACK, &font_material_symbols_20_4,
                      kClockInk);
    RegisterHotspot(back_btn, kActAlarmBack, Page::kAlarmEdit, 0, 10, 8);
    MakeLabel(alarm_edit_screen_, "编辑闹钟", &rec_ui_14, kClockInk, 44, 9);

    // Vertical plan (240 px tall, swipe hint at 230..234):
    //   header 6..36 | step-up 41..67 | digits 70..120 | step-down 123..149
    //   repeat pills 152..180 | delete/done 188..220
    alarm_edit_hour_label_ =
        MakeLabel(alarm_edit_screen_, "07", &clock_digits_68, kClockAccent, 27, 70);
    lv_obj_set_width(alarm_edit_hour_label_, 86);
    lv_obj_set_style_text_align(alarm_edit_hour_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t* colon = MakeLabel(alarm_edit_screen_, ":", &clock_digits_68, 0xC9A896, 77, 70);
    lv_obj_set_width(colon, 86);
    lv_obj_set_style_text_align(colon, LV_TEXT_ALIGN_CENTER, 0);
    alarm_edit_min_label_ =
        MakeLabel(alarm_edit_screen_, "30", &clock_digits_68, kClockInk, 127, 70);
    lv_obj_set_width(alarm_edit_min_label_, 86);
    lv_obj_set_style_text_align(alarm_edit_min_label_, LV_TEXT_ALIGN_CENTER, 0);

    // Stepper bubbles: white face with a warm rim (the old peach fill vanished
    // against the lower half of the background); the glyph is centred inside.
    auto add_step = [this](int x, int y, const char* icon, int data) {
        lv_obj_t* btn = MakeRimBox(alarm_edit_screen_, x, y, 72, 26, 13, kAlarmStepBg,
                                   kAlarmRowRim);
        MakeCenteredLabel(btn, icon, &font_material_symbols_20_4, kClockAccent);
        RegisterHotspot(btn, kActAlarmStep, Page::kAlarmEdit, data, 8, 4);
    };
    add_step(34, 41, MATERIAL_SYMBOLS_KEYBOARD_ARROW_UP, 1);     // hour +
    add_step(34, 123, MATERIAL_SYMBOLS_KEYBOARD_ARROW_DOWN, 0);  // hour -
    add_step(134, 41, MATERIAL_SYMBOLS_KEYBOARD_ARROW_UP, 3);    // minute +
    add_step(134, 123, MATERIAL_SYMBOLS_KEYBOARD_ARROW_DOWN, 2); // minute -

    for (int i = 0; i < 3; ++i) {
        const int px = 12 + i * 74;  // 68 wide, 6 px gaps, 12 px margins
        lv_obj_t* pill = MakeRimBox(alarm_edit_screen_, px, 152, 68, 28, 14,
                                    kAlarmRowBg, kAlarmPillOffRim);
        lv_obj_t* label = MakeCenteredLabel(pill, kAlarmRepeatNames[i], &rec_ui_14,
                                            kAlarmMuted);
        alarm_edit_pill_[i] = pill;
        alarm_edit_pill_label_[i] = label;
        RegisterHotspot(pill, kActAlarmRepeat, Page::kAlarmEdit, i, 2, 3);
    }

    // Delete: a real bubble (white face, soft red rim, red text) matching the
    // Done pill; hidden for new alarms.
    alarm_edit_delete_ = MakeRimBox(alarm_edit_screen_, 14, 188, 100, 32, 16,
                                    kAlarmRowBg, kAlarmDeleteRim);
    MakeCenteredLabel(alarm_edit_delete_, "删除", &rec_ui_14, kAlarmDanger);
    RegisterHotspot(alarm_edit_delete_, kActAlarmDelete, Page::kAlarmEdit, 0, 4, 4);

    lv_obj_t* done_btn = MakeBox(alarm_edit_screen_, 126, 188, 100, 32, 16, kClockAccent);
    MakeCenteredLabel(done_btn, "完成", &rec_ui_14, 0xFFFFFF);
    RegisterHotspot(done_btn, kActAlarmDone, Page::kAlarmEdit, 0, 4, 4);

    // ---------------- ringing page ----------------
    alarm_ring_screen_ = CreateScreen();
    lv_obj_set_style_text_font(alarm_ring_screen_, &rec_ui_14, 0);
    lv_obj_set_style_bg_color(alarm_ring_screen_, lv_color_hex(kRingBg), 0);

    alarm_ring_halo_ = MakeBox(alarm_ring_screen_, 74, 12, 92, 92, 46, kRingHalo);
    lv_obj_t* disc = MakeBox(alarm_ring_screen_, 89, 27, 62, 62, 31, kClockAccent);
    MakeCenteredLabel(disc, MATERIAL_SYMBOLS_ALARM, &font_material_symbols_30_4, 0xFFFFFF);

    alarm_ring_time_ = MakeLabel(alarm_ring_screen_, "07:30", &clock_digits_68, kClockInk,
                                 0, 108);
    lv_obj_set_width(alarm_ring_time_, 240);
    lv_obj_set_style_text_align(alarm_ring_time_, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* ring_sub = MakeLabel(alarm_ring_screen_, "闹钟响了", &rec_ui_14, kAlarmMuted,
                                   0, 160);
    lv_obj_set_width(ring_sub, 240);
    lv_obj_set_style_text_align(ring_sub, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* snooze_btn =
        MakeRimBox(alarm_ring_screen_, 14, 184, 104, 34, 17, kAlarmRowBg, kAlarmRowRim);
    MakeCenteredLabel(snooze_btn, "稍后再响", &rec_ui_14, kClockPillText);
    RegisterHotspot(snooze_btn, kActAlarmSnooze, Page::kRing, 0, 6, 4);

    lv_obj_t* dismiss_btn = MakeBox(alarm_ring_screen_, 128, 184, 96, 34, 17, kClockAccent);
    MakeCenteredLabel(dismiss_btn, "关闭", &rec_ui_14, 0xFFFFFF);
    RegisterHotspot(dismiss_btn, kActAlarmDismiss, Page::kRing, 0, 6, 4);

    AddSwipeUpLayer(alarm_ring_screen_, kHintPink);
}

void HomeUI::RefreshAlarmListLocked() {
    for (int i = 0; i < kMaxAlarms; ++i) {
        lv_obj_t* row = alarm_row_[i];
        if (row == nullptr) {
            continue;
        }
        if (i < alarm_count_) {
            const Alarm& a = alarms_[i];
            char buf[16];
            snprintf(buf, sizeof(buf), "%02d:%02d", a.hour, a.minute);
            lv_label_set_text(alarm_row_time_[i], buf);
            lv_label_set_text(alarm_row_repeat_[i], kAlarmRepeatNames[a.repeat % 3]);
            const uint32_t tcolor = a.enabled ? kClockInk : kAlarmDisabled;
            const uint32_t rcolor = a.enabled ? kAlarmMuted : kAlarmDisabled;
            lv_obj_set_style_text_color(alarm_row_time_[i], lv_color_hex(tcolor), 0);
            lv_obj_set_style_text_color(alarm_row_repeat_[i], lv_color_hex(rcolor), 0);
            lv_obj_set_style_bg_color(alarm_row_switch_[i],
                                      lv_color_hex(a.enabled ? kClockAccent : kAlarmSwitchOff),
                                      0);
            lv_obj_set_x(alarm_row_knob_[i], a.enabled ? 16 : 2);
            lv_obj_remove_flag(row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(alarm_row_switch_[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(alarm_row_switch_[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (alarm_empty_label_ != nullptr) {
        if (alarm_count_ == 0) {
            lv_obj_remove_flag(alarm_empty_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(alarm_empty_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (alarm_warn_label_ != nullptr) {
        if (AlarmTimeSynced()) {
            lv_obj_add_flag(alarm_warn_label_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(alarm_warn_label_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void HomeUI::UpdateAlarmEditUi() {
    if (alarm_edit_screen_ == nullptr) {
        return;
    }
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d", alarm_edit_hour_);
    lv_label_set_text(alarm_edit_hour_label_, buf);
    snprintf(buf, sizeof(buf), "%02d", alarm_edit_min_);
    lv_label_set_text(alarm_edit_min_label_, buf);
    for (int i = 0; i < 3; ++i) {
        const bool on = (i == alarm_edit_repeat_);
        lv_obj_t* pill = alarm_edit_pill_[i];
        lv_obj_t* label = alarm_edit_pill_label_[i];
        if (pill == nullptr || label == nullptr) {
            continue;
        }
        lv_obj_set_style_bg_color(pill, lv_color_hex(on ? kClockAccent : kAlarmRowBg), 0);
        lv_obj_set_style_border_width(pill, on ? 0 : 1, 0);
        lv_obj_set_style_border_color(pill, lv_color_hex(kAlarmPillOffRim), 0);
        lv_obj_set_style_text_color(label, lv_color_hex(on ? 0xFFFFFF : kAlarmMuted), 0);
    }
    if (alarm_edit_delete_ != nullptr) {
        if (alarm_edit_is_new_) {
            lv_obj_add_flag(alarm_edit_delete_, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_flag(alarm_edit_delete_, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

void HomeUI::ShowAlarmListLocked() {
    StopAlarmHold();
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kAlarmList;
    if (on_wake_) {
        on_wake_();
    }
    RefreshAlarmListLocked();
    if (alarm_list_screen_ != nullptr) {
        lv_screen_load(alarm_list_screen_);
        if (alarm_list_eyes_ != nullptr) {
            alarm_list_eyes_->eyes().React("happy", 650);
        }
    }
}

void HomeUI::ShowAlarmEditLocked(int index, bool is_new) {
    StopAlarmHold();
    active_page_ = Page::kAlarmEdit;
    if (on_wake_) {
        on_wake_();
    }
    alarm_edit_index_ = index;
    alarm_edit_is_new_ = is_new;
    if (is_new || index < 0 || index >= alarm_count_) {
        alarm_edit_is_new_ = true;
        alarm_edit_hour_ = 7;
        alarm_edit_min_ = 0;
        alarm_edit_repeat_ = 1;  // daily is the sane default for an alarm
    } else {
        alarm_edit_hour_ = alarms_[index].hour;
        alarm_edit_min_ = alarms_[index].minute;
        alarm_edit_repeat_ = alarms_[index].repeat % 3;
    }
    UpdateAlarmEditUi();
    if (alarm_edit_screen_ != nullptr) {
        lv_screen_load(alarm_edit_screen_);
        if (alarm_edit_eyes_ != nullptr) {
            alarm_edit_eyes_->eyes().React("happy", 650);
        }
    }
}

void HomeUI::ShowAlarmRingLocked() {
    StopAlarmHold();
    active_page_ = Page::kRing;
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", alarm_ring_hour_, alarm_ring_min_);
    if (alarm_ring_time_ != nullptr) {
        lv_label_set_text(alarm_ring_time_, buf);
    }
    if (alarm_ring_screen_ != nullptr) {
        lv_screen_load(alarm_ring_screen_);
    }
    if (alarm_ring_halo_ != nullptr) {
        lv_anim_delete(alarm_ring_halo_, OnRingPulseAnim);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, alarm_ring_halo_);
        lv_anim_set_exec_cb(&a, OnRingPulseAnim);
        lv_anim_set_values(&a, 255, 96);
        lv_anim_set_duration(&a, 650);
        lv_anim_set_reverse_duration(&a, 650);
        lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
        lv_anim_start(&a);
    }
}

void HomeUI::StopAlarmPulseLocked() {
    if (alarm_ring_halo_ != nullptr) {
        lv_anim_delete(alarm_ring_halo_, OnRingPulseAnim);
        lv_obj_set_style_bg_opa(alarm_ring_halo_, LV_OPA_COVER, 0);
    }
}

void HomeUI::OnRingPulseAnim(void* var, int32_t value) {
    lv_obj_t* halo = static_cast<lv_obj_t*>(var);
    if (halo != nullptr) {
        lv_obj_set_style_bg_opa(halo, static_cast<lv_opa_t>(value), 0);
    }
}

void HomeUI::CommitAlarmEditLocked() {
    if (alarm_edit_is_new_) {
        if (alarm_count_ < kMaxAlarms) {
            Alarm& a = alarms_[alarm_count_];
            a.hour = static_cast<uint8_t>(alarm_edit_hour_);
            a.minute = static_cast<uint8_t>(alarm_edit_min_);
            a.enabled = 1;
            a.repeat = static_cast<uint8_t>(alarm_edit_repeat_);
            alarm_count_++;
        }
    } else if (alarm_edit_index_ >= 0 && alarm_edit_index_ < alarm_count_) {
        Alarm& a = alarms_[alarm_edit_index_];
        a.hour = static_cast<uint8_t>(alarm_edit_hour_);
        a.minute = static_cast<uint8_t>(alarm_edit_min_);
        a.enabled = 1;  // editing an alarm arms it, like a phone alarm clock
        a.repeat = static_cast<uint8_t>(alarm_edit_repeat_);
    }
    SaveAlarms();
}

void HomeUI::ToggleAlarmLocked(int index) {
    if (index < 0 || index >= alarm_count_) {
        return;
    }
    alarms_[index].enabled = alarms_[index].enabled ? 0 : 1;
    SaveAlarms();
    RefreshAlarmListLocked();
}

bool HomeUI::AlarmTimeSynced() const {
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    return (t.tm_year + 1900) >= 2024;
}

// Next wall-clock instant at or after `from` for this alarm (strictly after),
// looking up to 8 days ahead so a weekday alarm always finds Monday..Friday.
bool HomeUI::AlarmNextOccurrence(const Alarm& alarm, time_t from, time_t* out) const {
    struct tm base;
    localtime_r(&from, &base);
    for (int d = 0; d < 8; ++d) {
        struct tm c = base;
        c.tm_mday += d;
        c.tm_hour = alarm.hour;
        c.tm_min = alarm.minute;
        c.tm_sec = 0;
        c.tm_isdst = -1;
        time_t cand = mktime(&c);
        if (cand == static_cast<time_t>(-1) || cand <= from) {
            continue;
        }
        if (alarm.repeat == 2 && (c.tm_wday == 0 || c.tm_wday == 6)) {
            continue;
        }
        *out = cand;
        return true;
    }
    return false;
}

void HomeUI::CheckAlarmsTick() {
    if (alarm_ringing_ || !AlarmTimeSynced()) {
        return;
    }
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);

    // Pending snooze first.
    if (alarm_snooze_deadline_ > 0 && static_cast<int64_t>(now) >= alarm_snooze_deadline_) {
        alarm_snooze_deadline_ = 0;
        FireAlarm(-1, true);
        return;
    }

    const int64_t minute_key = static_cast<int64_t>(t.tm_year + 1900) * 1000000 +
                               static_cast<int64_t>(t.tm_yday) * 1440 + t.tm_hour * 60 +
                               t.tm_min;
    if (minute_key == alarm_last_fire_key_) {
        return;
    }
    for (int i = 0; i < alarm_count_; ++i) {
        const Alarm& a = alarms_[i];
        if (!a.enabled || a.hour != t.tm_hour || a.minute != t.tm_min) {
            continue;
        }
        if (a.repeat == 2 && (t.tm_wday == 0 || t.tm_wday == 6)) {
            continue;  // weekday alarm, no ring on Saturday / Sunday
        }
        alarm_last_fire_key_ = minute_key;
        alarm_snooze_count_ = 0;
        alarm_snooze_deadline_ = 0;
        FireAlarm(i, false);
        return;
    }
}

void HomeUI::FireAlarm(int index, bool is_snooze) {
    if (index >= 0 && index < alarm_count_) {
        if (alarms_[index].repeat == 0) {
            // "仅一次" fires a single time, then switches itself off.
            alarms_[index].enabled = 0;
            SaveAlarms();
        }
        alarm_ring_hour_ = alarms_[index].hour;
        alarm_ring_min_ = alarms_[index].minute;
    } else if (!is_snooze) {
        return;
    }
    alarm_ringing_ = true;
    alarm_ring_start_us_ = esp_timer_get_time();
    alarm_ring_chime_tick_ = 0;
    if (active_page_ != Page::kRing) {
        alarm_return_page_ = active_page_;
    }
    if (on_wake_) {
        on_wake_();
    }
    ShowAlarmRingLocked();
    if (on_alarm_sound_) {
        on_alarm_sound_();
    }
    ESP_LOGI(TAG, "alarm ringing idx=%d snooze=%d time=%02d:%02d", index,
             is_snooze ? 1 : 0, alarm_ring_hour_, alarm_ring_min_);
}

void HomeUI::DismissAlarmLocked(bool restore_page) {
    alarm_ringing_ = false;
    alarm_snooze_deadline_ = 0;
    alarm_snooze_count_ = 0;
    StopAlarmPulseLocked();
    if (restore_page) {
        RestorePageAfterAlarmLocked();
    }
    if (restore_page && active_page_ == Page::kLauncher && stage_ != nullptr) {
        stage_->Emit(StageManager::kPriHigh, "起床啦，早安～", 2600, "happy");
    }
}

void HomeUI::SnoozeAlarmLocked() {
    if (!alarm_ringing_) {
        return;
    }
    alarm_ringing_ = false;
    alarm_snooze_count_++;
    alarm_snooze_deadline_ =
        static_cast<int64_t>(time(nullptr)) + kAlarmSnoozeMinutes * 60;
    StopAlarmPulseLocked();
    ESP_LOGI(TAG, "alarm snoozed (%d/%d)", alarm_snooze_count_, kAlarmSnoozeMax);
    RestorePageAfterAlarmLocked();
    if (active_page_ == Page::kLauncher && stage_ != nullptr) {
        char buf[32];
        snprintf(buf, sizeof(buf), "再眯 %d 分钟…", kAlarmSnoozeMinutes);
        stage_->Emit(StageManager::kPriNormal, buf, 2200);
    }
}

void HomeUI::RestorePageAfterAlarmLocked() {
    StopAlarmHold();
    switch (alarm_return_page_) {
        case Page::kAi:
            ShowAiLocked();
            break;
        case Page::kClock:
            ShowClockLocked();
            break;
        case Page::kAlarmList:
            ShowAlarmListLocked();
            break;
        case Page::kAlarmEdit:
            active_page_ = Page::kAlarmEdit;
            UpdateAlarmEditUi();
            if (alarm_edit_screen_ != nullptr) {
                lv_screen_load(alarm_edit_screen_);
            }
            break;
        case Page::kPomodoro:
            ShowPomodoroLocked();
            break;
        case Page::kPomoSettings:
            ShowPomoSettingsLocked();
            break;
        case Page::kWater:
            ShowWaterLocked();
            break;
        case Page::kAlbum:
            ShowAlbumLocked();
            break;
        case Page::kRecorderList:
            ShowRecorderListLocked();
            break;
        case Page::kRecorderRecording:
            ShowRecorderRecordingLocked();
            break;
        case Page::kRecorderDetail:
            ShowRecorderDetailLocked(rec_detail_id_);
            break;
        case Page::kRecorderName:
            ShowRecorderNameLocked();
            break;
        case Page::kLauncher:
        case Page::kRing:
        default:
            ShowLauncherLocked();
            break;
    }
}

void HomeUI::StopAlarmHold() {
    if (alarm_hold_delay_ != nullptr) {
        lv_timer_delete(alarm_hold_delay_);
        alarm_hold_delay_ = nullptr;
    }
    if (alarm_hold_repeat_ != nullptr) {
        lv_timer_delete(alarm_hold_repeat_);
        alarm_hold_repeat_ = nullptr;
    }
    alarm_hold_fired_ = false;
}

void HomeUI::OnAlarmHoldDelay(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    // One-shot timer: LVGL deletes it after this callback returns.
    self.alarm_hold_delay_ = nullptr;
    if (self.active_page_ != Page::kAlarmEdit) {
        return;
    }
    self.alarm_hold_fired_ = true;
    self.DispatchHotspot(kActAlarmStep, self.alarm_hold_data_);
    if (self.alarm_hold_repeat_ == nullptr) {
        self.alarm_hold_repeat_ =
            lv_timer_create(OnAlarmHoldRepeat, kAlarmHoldRepeatMs, nullptr);
    }
}

void HomeUI::OnAlarmHoldRepeat(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    if (self.active_page_ != Page::kAlarmEdit) {
        return;
    }
    self.DispatchHotspot(kActAlarmStep, self.alarm_hold_data_);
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
    lv_obj_set_style_bg_color(pomo_screen_, lv_color_hex(kClockBg), 0);
    lv_obj_set_style_text_font(pomo_screen_, &pomo_ui_12, 0);

    pomo_eyes_ = new MiniEyesBar();
    pomo_eyes_->Build(pomo_screen_, kClockInk, kClockBg, kClockCardRim);

    // Title in the 32px mini-eyes header (rec_ui_14 covers the shared hanzi).
    lv_obj_t* title = lv_label_create(pomo_screen_);
    lv_label_set_text(title, "专注");
    lv_obj_set_style_text_font(title, &rec_ui_14, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kClockInk), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 9);

    // Settings pill, top-right (cream face, rim, 2px deep side underneath).
    // Kept inside the 32px header band (y 3..27, side to 29) so it stays
    // clear of the MiniEyesBar divider at y=31 and of the disc below (y=34).
    MakeBox(pomo_screen_, 180, 5, 46, 24, 12, kClockCardSide);
    lv_obj_t* settings_btn = lv_btn_create(pomo_screen_);
    lv_obj_set_size(settings_btn, 46, 24);
    lv_obj_set_style_radius(settings_btn, 12, 0);
    lv_obj_set_style_bg_color(settings_btn, lv_color_hex(kClockCardFace), 0);
    lv_obj_set_style_border_width(settings_btn, 1, 0);
    lv_obj_set_style_border_color(settings_btn, lv_color_hex(kClockCardRim), 0);
    lv_obj_set_style_pad_all(settings_btn, 0, 0);
    // Enlarge the invisible hit area so the small pill is easy to tap.
    lv_obj_align(settings_btn, LV_ALIGN_TOP_RIGHT, -14, 3);
    RegisterHotspot(settings_btn, kActPomoSettings, Page::kPomodoro, 0, 10, 6);
    lv_obj_t* settings_label = lv_label_create(settings_btn);
    lv_label_set_text(settings_label, "设置");
    lv_obj_set_style_text_font(settings_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(settings_label, lv_color_hex(kClockInk), 0);
    lv_obj_center(settings_label);

    // Round cream card disc at the centre, with a deep side below. The progress
    // ring sits inside it (270-degree sweep, NORMAL mode, 0..100 range).
    MakeBox(pomo_screen_, 52, 37, 136, 136, LV_RADIUS_CIRCLE, kClockCardSide);
    MakeRimBox(pomo_screen_, 52, 34, 136, 136, LV_RADIUS_CIRCLE,
               kClockCardFace, kClockCardRim);

    pomo_arc_ = lv_arc_create(pomo_screen_);
    lv_obj_set_size(pomo_arc_, 120, 120);
    lv_obj_align(pomo_arc_, LV_ALIGN_CENTER, 0, -18);
    lv_arc_set_range(pomo_arc_, 0, 100);
    lv_arc_set_bg_angles(pomo_arc_, 135, 405);
    lv_arc_set_mode(pomo_arc_, LV_ARC_MODE_NORMAL);
    lv_arc_set_value(pomo_arc_, 100);
    lv_obj_remove_style(pomo_arc_, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(pomo_arc_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(pomo_arc_, 9, LV_PART_MAIN);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kClockCardRim), LV_PART_MAIN);
    lv_obj_set_style_arc_width(pomo_arc_, 9, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kClockAccent), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(pomo_arc_, true, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(pomo_arc_, 0, 0);

    // Big time label centred inside the disc (digits use the board font).
    pomo_time_ = lv_label_create(pomo_screen_);
    lv_label_set_text(pomo_time_, "25:00");
    lv_obj_set_style_text_font(pomo_time_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_color(pomo_time_, lv_color_hex(kClockInk), 0);
    lv_obj_align(pomo_time_, LV_ALIGN_CENTER, 0, -32);

    // Phase pill below the time. Both sit inside the ring's inner circle
    // (radius 51 around (120,102)): the pill is 88x18 at y 111..129, so its
    // rounded corners stay clear of the 9px ring stroke on both sides.
    lv_obj_t* phase_pill = MakeBox(pomo_screen_, 76, 111, 88, 18, 9, kClockPillBg);
    pomo_phase_ = lv_label_create(phase_pill);
    lv_label_set_text(pomo_phase_, "专注 1/4 轮");
    lv_obj_set_style_text_font(pomo_phase_, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(pomo_phase_, lv_color_hex(kClockPillText), 0);
    lv_obj_center(pomo_phase_);

    // Bottom round keys: reset / pause-play / skip. Cream keys with a rim and
    // deep side; the primary key is orange with a deeper orange side.
    struct BtnDef {
        const char* icon;
        int x, y, size;
        uint32_t face, rim, side, icon_color;
        int action;
    };
    const BtnDef defs[3] = {
        {MATERIAL_SYMBOLS_REFRESH, 39, 180, 38, kClockCardFace, kClockCardRim,
         kClockCardSide, kClockInk, kActPomoReset},
        {MATERIAL_SYMBOLS_PLAY_ARROW, 95, 176, 50, kClockAccent, kClockAccent,
         kClockAccentDeep, kClockCardFace, kActPomoToggle},
        {MATERIAL_SYMBOLS_SKIP_NEXT, 163, 180, 38, kClockCardFace, kClockCardRim,
         kClockCardSide, kClockInk, kActPomoSkip},
    };
    for (int i = 0; i < 3; ++i) {
        const BtnDef& d = defs[i];
        MakeBox(pomo_screen_, d.x, d.y + 3, d.size, d.size, LV_RADIUS_CIRCLE, d.side);
        lv_obj_t* btn = lv_btn_create(pomo_screen_);
        lv_obj_set_size(btn, d.size, d.size);
        lv_obj_set_pos(btn, d.x, d.y);
        lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(d.face), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(d.rim), 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        RegisterHotspot(btn, d.action, Page::kPomodoro, 0, 12, 12);
        lv_obj_t* icon = lv_label_create(btn);
        lv_label_set_text(icon, d.icon);
        lv_obj_set_style_text_font(icon, &font_material_symbols_20_4, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(d.icon_color), 0);
        lv_obj_center(icon);
        if (i == 1) pomo_toggle_icon_ = icon;
    }

    // Keep the settings pill above all siblings too.
    lv_obj_move_foreground(settings_btn);
    AddSwipeUpLayer(pomo_screen_, kHintPink);
    UpdatePomodoroUi();
}

void HomeUI::BuildPomoSettings() {
    pomo_settings_ = CreateScreen();
    lv_obj_set_style_bg_color(pomo_settings_, lv_color_hex(kClockBg), 0);
    lv_obj_set_style_text_font(pomo_settings_, &pomo_ui_12, 0);

    pomo_settings_eyes_ = new MiniEyesBar();
    pomo_settings_eyes_->Build(pomo_settings_, kClockInk, kClockBg, kClockCardRim);

    lv_obj_t* title = lv_label_create(pomo_settings_);
    lv_label_set_text(title, "时长设置");
    lv_obj_set_style_text_font(title, &rec_ui_14, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kClockInk), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 9);

    // Orange "完成" pill with a deep side below, inside the 32px header band
    // (y 3..27, side to 29) so it clears the divider at y=31.
    MakeBox(pomo_settings_, 180, 5, 46, 24, 12, kClockAccentDeep);
    lv_obj_t* done_btn = lv_btn_create(pomo_settings_);
    lv_obj_set_size(done_btn, 46, 24);
    lv_obj_set_style_radius(done_btn, 12, 0);
    lv_obj_set_style_bg_color(done_btn, lv_color_hex(kClockAccent), 0);
    lv_obj_set_style_border_width(done_btn, 0, 0);
    lv_obj_set_style_pad_all(done_btn, 0, 0);
    lv_obj_align(done_btn, LV_ALIGN_TOP_RIGHT, -14, 3);
    // Small vertical expansion only: a taller hit area here used to overlap the
    // top of the first row's "+" and win the nearest-centre tie-break, so taps
    // aimed at that button landed on 完成 and bounced back to the timer.
    RegisterHotspot(done_btn, kActPomoDone, Page::kPomoSettings, 0, 10, 6);
    lv_obj_t* done_label = lv_label_create(done_btn);
    lv_label_set_text(done_label, "完成");
    lv_obj_set_style_text_font(done_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(done_label, lv_color_hex(kClockCardFace), 0);
    lv_obj_center(done_label);

    // Row definitions: label, subtitle, which duration field (0..3).
    struct RowDef { const char* name; const char* hint; int field; };
    RowDef rows[4] = {
        {"专注时长", "每次专注", 0},
        {"短休息",   "每轮后",   1},
        {"长休息",   "第4轮后",  2},
        {"长休间隔", "几轮后长休", 3},
    };
    // 42px cards at 46px pitch: last card + side ends at y=222, clear of the
    // swipe hint (230..234) and the first card clears the header pill.
    const int ys[4] = {40, 86, 132, 178};

    for (int i = 0; i < 4; ++i) {
        // Cream card with a 2px deep side beneath it.
        MakeBox(pomo_settings_, 12, ys[i] + 2, 216, 42, 12, kClockCardSide);
        lv_obj_t* card = lv_obj_create(pomo_settings_);
        lv_obj_set_size(card, 216, 42);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(kClockCardFace), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(kClockCardRim), 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(card, LV_ALIGN_TOP_MID, 0, ys[i]);

        lv_obj_t* name = lv_label_create(card);
        lv_label_set_text(name, rows[i].name);
        lv_obj_set_style_text_font(name, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(kClockInk), 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 10, -8);
        lv_obj_remove_flag(name, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* hint = lv_label_create(card);
        lv_label_set_text(hint, rows[i].hint);
        lv_obj_set_style_text_font(hint, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(kClockMuted), 0);
        lv_obj_align(hint, LV_ALIGN_LEFT_MID, 10, 9);
        lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);

        // Row layout, left to right: name/hint, value, minus, plus.
        //   value right edge 139, minus 145..181, plus 185..221 (card is
        //   12..228). user_data encodes field*2 (minus) or field*2+1 (plus).
        const int step_inset = 6;

        lv_obj_t* minus = lv_btn_create(card);
        lv_obj_set_size(minus, 36, 36);
        lv_obj_set_style_radius(minus, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(minus, lv_color_hex(kClockPillBg), 0);
        lv_obj_set_style_border_width(minus, 1, 0);
        lv_obj_set_style_border_color(minus, lv_color_hex(kClockPillRim), 0);
        lv_obj_set_style_pad_all(minus, 0, 0);
        lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -(step_inset + 36 + 4), 0);
        RegisterHotspot(minus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2, 10, 11);
        CreateBar(minus, 14, 2, 0, kClockPillText);

        pomo_setting_labels_[i] = lv_label_create(card);
        lv_obj_set_style_text_font(pomo_setting_labels_[i], &pomo_ui_12, 0);
        lv_obj_set_style_text_color(pomo_setting_labels_[i], lv_color_hex(kClockAccent), 0);
        lv_obj_align(pomo_setting_labels_[i], LV_ALIGN_RIGHT_MID, -88, 0);
        lv_obj_remove_flag(pomo_setting_labels_[i], LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* plus = lv_btn_create(card);
        lv_obj_set_size(plus, 36, 36);
        lv_obj_set_style_radius(plus, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(plus, lv_color_hex(kClockPillBg), 0);
        lv_obj_set_style_border_width(plus, 1, 0);
        lv_obj_set_style_border_color(plus, lv_color_hex(kClockPillRim), 0);
        lv_obj_set_style_pad_all(plus, 0, 0);
        lv_obj_align(plus, LV_ALIGN_RIGHT_MID, -step_inset, 0);
        RegisterHotspot(plus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2 + 1, 10, 11);
        CreateBar(plus, 14, 2, 0, kClockPillText);
        CreateBar(plus, 2, 14, 0, kClockPillText);

        lv_obj_move_foreground(plus);
        lv_obj_move_foreground(minus);
    }

    lv_obj_move_foreground(done_btn);
    AddSwipeUpLayer(pomo_settings_, kHintPink);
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
        // Round within the current cycle; wrapping with % keeps the number
        // from growing past long_interval (e.g. "5/4") and overflowing the pill.
        const int interval = std::max(1, durations_.long_interval);
        snprintf(buf, sizeof(buf), "%s %d/%d 轮", PhaseLabel(),
                 pomo_completed_focus_ % interval + 1, interval);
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
                             ? kClockAccent : kPomoBreak;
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
    const Phase finished = pomo_phase_state_;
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
    // If the desk happens to be visible while a phase ends, celebrate here;
    // when the pomodoro page is on screen its own UI and chime already cover it.
    if (active_page_ == Page::kLauncher && stage_ != nullptr) {
        if (finished == Phase::kFocus) {
            stage_->Emit(StageManager::kPriHigh, "专注完成啦，休息一下", 3000, "happy");
        } else {
            stage_->Emit(StageManager::kPriHigh, "休息结束，继续专注", 3000);
        }
    }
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
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kPomodoro;
    if (pomo_screen_ != nullptr) {
        lv_screen_load(pomo_screen_);
        UpdatePomodoroUi();
        if (pomo_eyes_ != nullptr) {
            pomo_eyes_->eyes().React("happy", 650);
        }
    }
}

void HomeUI::ShowPomoSettingsLocked() {
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kPomoSettings;
    if (pomo_settings_ != nullptr) {
        lv_screen_load(pomo_settings_);
        UpdatePomoSettingsUi();
        if (pomo_settings_eyes_ != nullptr) {
            pomo_settings_eyes_->eyes().React("happy", 650);
        }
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

// ======================= Liquid water =======================

void HomeUI::BuildWater() {
    const int cells = kWaterGrid * kWaterGrid;
    const size_t px_bytes =
        static_cast<size_t>(kWaterCanvasSize) * kWaterCanvasSize * 2;
    water_buf_ = heap_caps_malloc(px_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    // Two 60x60 float fields: the ring rasterisation and its blur partner. They
    // are read several times per frame, so they live in internal SRAM.
    water_mask_ = static_cast<float*>(heap_caps_malloc(
        cells * sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    water_mask_tmp_ = static_cast<float*>(heap_caps_malloc(
        cells * sizeof(float), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    // One byte of coverage per canvas pixel. Written and read once per frame,
    // so PSRAM is good enough and it keeps internal SRAM free.
    water_cov_ = static_cast<uint8_t*>(
        heap_caps_malloc(px_bytes / 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (water_buf_ == nullptr || water_mask_ == nullptr ||
        water_mask_tmp_ == nullptr || water_cov_ == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate water buffers");
        return;
    }
    memset(water_buf_, 0xFF, px_bytes);
    memset(water_mask_, 0, cells * sizeof(float));
    memset(water_mask_tmp_, 0, cells * sizeof(float));
    memset(water_cov_, 0, px_bytes / 2);

    // Colour tables. Memo: the three channels are kept apart as bytes so the
    // per-pixel path is a table lookup plus integer adds -- unpacking RGB565 and
    // repacking it for every pixel was measurably slower.
    water_bg_ = lv_color_to_u16(lv_color_hex(kClockCardFace));
    water_bg_r_ = static_cast<uint8_t>((water_bg_ >> 11) & 0x1F);
    water_bg_g_ = static_cast<uint8_t>((water_bg_ >> 5) & 0x3F);
    water_bg_b_ = static_cast<uint8_t>(water_bg_ & 0x1F);
    for (int i = 0; i < 256; ++i) {
        const float t = static_cast<float>(i) / 255.0f;
        // t is distance-from-edge normalised by kWaterDepthFull: 0 at the
        // outline, 1 once the body is "deep". Dark enough to hold contrast on
        // the white card, which the old pale-lagoon palette did not.
        float k = t * t * (3.0f - 2.0f * t);
        // A dark contour, not a bright one: the brighter outline this palette
        // used to have left a white crescent wherever it met the drop shadow.
        // The body is deliberately pale and only lightly tinted, because a thin
        // film of water is translucent -- what the eye reads as "water" is the
        // white card showing through plus the darker meniscus at the rim. The
        // previous mid-saturated body (74,170,226) was a flat opaque fill and
        // read as blue paint rather than liquid.
        water_rlut_[i] = static_cast<uint8_t>(48.0f + (170.0f - 48.0f) * k);
        water_glut_[i] = static_cast<uint8_t>(125.0f + (228.0f - 125.0f) * k);
        water_blut_[i] = static_cast<uint8_t>(118.0f + (221.0f - 118.0f) * k);
    }

    water_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(water_screen_, lv_color_hex(kClockBg), 0);
    lv_obj_set_style_text_font(water_screen_, &font_noto_sans_basic_20_4, 0);

    water_eyes_ = new MiniEyesBar();
    water_eyes_->Build(water_screen_, kClockInk, kClockBg, kClockCardRim);

    lv_obj_t* title = lv_label_create(water_screen_);
    lv_label_set_text(title, "喝水");
    lv_obj_set_style_text_font(title, &rec_ui_14, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kClockInk), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 14, 9);

    // Reset pill, top-right, same look as the other warm header pills; kept
    // inside the 32px header band (y 3..27) so it clears the divider at y=31.
    lv_obj_t* reset_btn = MakeRimBox(water_screen_, 180, 3, 46, 24, 12,
                                     kClockCardFace, kClockCardRim);
    MakeCenteredLabel(reset_btn, "重置", &rec_ui_14, kClockPillText);
    RegisterHotspot(reset_btn, kActWaterReset, Page::kWater, 0, 6, 6);

    lv_obj_t* hint = lv_label_create(water_screen_);
    lv_label_set_text(hint, "倾斜机身 · 双击重置");
    lv_obj_set_style_text_font(hint, &rec_ui_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(kClockMuted), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);

    // Cream card with a deep side under it (same raised look as the clock).
    const int frame_x = (240 - (kWaterCanvasSize + 8)) / 2;
    const int frame_y = kWaterCanvasY - 4;
    // Radius 13 keeps the square canvas corners tucked inside the rounded rim
    // (the canvas sits 4px in, so any radius above 13 would let a corner poke
    // out over the page background).
    MakeBox(water_screen_, frame_x, frame_y + 2, kWaterCanvasSize + 8,
            kWaterCanvasSize + 8, 13, kClockCardSide);
    MakeRimBox(water_screen_, frame_x, frame_y,
               kWaterCanvasSize + 8, kWaterCanvasSize + 8, 13,
               kClockCardFace, kClockCardRim);

    water_canvas_ = lv_canvas_create(water_screen_);
    lv_obj_set_size(water_canvas_, kWaterCanvasSize, kWaterCanvasSize);
    lv_canvas_set_buffer(water_canvas_, water_buf_, kWaterCanvasSize,
                         kWaterCanvasSize, LV_COLOR_FORMAT_RGB565);
    lv_obj_align(water_canvas_, LV_ALIGN_TOP_MID, 0, kWaterCanvasY);
    lv_obj_remove_flag(water_canvas_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(water_canvas_, LV_OBJ_FLAG_SCROLLABLE);
    // NOTE: do NOT read lv_obj_get_coords() here. LVGL resolves positions
    // lazily during the first refresh, so a freshly built object still reports
    // (0,0). RenderWater refreshes water_ox_/water_oy_ under the display lock
    // every frame instead.

    AddSwipeUpLayer(water_screen_, kHintPink);
    ResetWater();
    RenderWater();
}

void HomeUI::ResetWater() {
    memset(water_mask_, 0, kWaterGrid * kWaterGrid * sizeof(float));
    memset(water_mask_tmp_, 0, kWaterGrid * kWaterGrid * sizeof(float));
    const float r = sqrtf(kWaterArea / 3.14159265f);
    water_ring_r0_ = r;
    water_ring_l0_ = 2.0f * 3.14159265f * r / static_cast<float>(kWaterRingPoints);
    const float cx = kWaterGrid * 0.5f;
    const float cy = kWaterGrid * 0.70f;
    for (int k = 0; k < kWaterRingPoints; ++k) {
        const float a = 2.0f * 3.14159265f * static_cast<float>(k) /
                        static_cast<float>(kWaterRingPoints);
        water_ring_x_[k] = cx + r * cosf(a);
        water_ring_y_[k] = cy + r * sinf(a);
        water_ring_vx_[k] = 0.0f;
        water_ring_vy_[k] = 0.0f;
    }
    water_gx_ = 0.0f;
    water_gy_ = 0.0f;
    // Deliberately NOT resetting water_prev_valid_: the previous frame's box is
    // still on screen, and the normal "current union previous" rule repaints the
    // old puddle together with the new one. Forcing water_full_redraw_ here used
    // to blit the whole 160x160 canvas on every double tap, which cost a visible
    // 300ms stall (6.7fps in the probe log).
    if (water_canvas_ != nullptr) {
        RenderWater();
    }
}

void HomeUI::StirWater(int x, int y) {
    if (water_canvas_ == nullptr) {
        return;
    }
    lv_area_t coords;
    lv_obj_get_coords(water_canvas_, &coords);
    const float sx = static_cast<float>(x - coords.x1);
    const float sy = static_cast<float>(y - coords.y1);
    if (sx < -8.0f || sy < -8.0f || sx > kWaterCanvasSize + 8.0f ||
        sy > kWaterCanvasSize + 8.0f) {
        return;
    }
    const float gx = sx * kWaterGrid / static_cast<float>(kWaterCanvasSize);
    const float gy = sy * kWaterGrid / static_cast<float>(kWaterCanvasSize);
    // Push the nearest boundary points outward: the ring takes the hit, the
    // pressure term turns the local dent into a wobble that travels around.
    for (int k = 0; k < kWaterRingPoints; ++k) {
        const float dx = water_ring_x_[k] - gx;
        const float dy = water_ring_y_[k] - gy;
        const float d2 = dx * dx + dy * dy;
        if (d2 < 90.0f) {
            const float f = 1.0f - d2 / 90.0f;
            water_ring_vx_[k] += dx * f * 5.0f;
            water_ring_vy_[k] += dy * f * 5.0f;
        }
    }
}

void HomeUI::StepWater(float dt) {
    if (water_mask_ == nullptr) {
        return;
    }
    const int m = kWaterRingPoints;

    // Enclosed area by the shoelace formula.
    float a2 = 0.0f;
    for (int k = 0; k < m; ++k) {
        const int n = (k + 1) % m;
        a2 += water_ring_x_[k] * water_ring_y_[n] - water_ring_x_[n] * water_ring_y_[k];
    }
    float area = fabsf(a2) * 0.5f;
    // A ring folded over itself would report a tiny area and then be blown apart
    // by the pressure term; clamp it instead.
    if (area < 0.5f * kWaterArea) {
        area = 0.5f * kWaterArea;
    } else if (area > 1.6f * kWaterArea) {
        area = 1.6f * kWaterArea;
    }
    const float press =
        kWaterPressK * (kWaterArea - area) / kWaterArea * water_ring_r0_;

    float fx[kWaterRingPoints];
    float fy[kWaterRingPoints];
    for (int k = 0; k < m; ++k) {
        const int kp = (k + 1) % m;
        const int km = (k + m - 1) % m;
        float sx = 0.0f;
        float sy = 0.0f;

        // Perimeter springs to both neighbours.
        for (int pass = 0; pass < 2; ++pass) {
            const int j = (pass == 0) ? kp : km;
            const float dx = water_ring_x_[j] - water_ring_x_[k];
            const float dy = water_ring_y_[j] - water_ring_y_[k];
            const float d = sqrtf(dx * dx + dy * dy) + 1e-4f;
            const float f = kWaterEdgeK * (d - water_ring_l0_) / d;
            sx += f * dx;
            sy += f * dy;
        }
        // Bending: pull toward the neighbour midpoint so the outline stays round
        // instead of turning into a polygon with sharp corners.
        sx += kWaterBendK * (0.5f * (water_ring_x_[kp] + water_ring_x_[km]) -
                             water_ring_x_[k]);
        sy += kWaterBendK * (0.5f * (water_ring_y_[kp] + water_ring_y_[km]) -
                             water_ring_y_[k]);

        // Outward normal of the local tangent, for the pressure.
        const float tx = water_ring_x_[kp] - water_ring_x_[km];
        const float ty = water_ring_y_[kp] - water_ring_y_[km];
        const float tl = sqrtf(tx * tx + ty * ty) + 1e-4f;
        sx += press * (ty / tl);
        sy += press * (-tx / tl);

        sx += kWaterGravAcc * water_gx_;
        sy += kWaterGravAcc * water_gy_;
        fx[k] = sx;
        fy[k] = sy;
    }

    for (int k = 0; k < m; ++k) {
        float vx = (water_ring_vx_[k] + fx[k] * dt) * kWaterDamp;
        float vy = (water_ring_vy_[k] + fy[k] * dt) * kWaterDamp;
        const float v2 = vx * vx + vy * vy;
        if (v2 > kWaterVmax * kWaterVmax) {
            const float s = kWaterVmax / sqrtf(v2);
            vx *= s;
            vy *= s;
        }
        water_ring_vx_[k] = vx;
        water_ring_vy_[k] = vy;
        float px = water_ring_x_[k] + vx * dt;
        float py = water_ring_y_[k] + vy * dt;
        if (px < 0.0f) {
            px = 0.0f;
            water_ring_vx_[k] = -vx * kWaterBounce;
        } else if (px > kWaterGrid - 1.0f) {
            px = kWaterGrid - 1.0f;
            water_ring_vx_[k] = -vx * kWaterBounce;
        }
        if (py < 0.0f) {
            py = 0.0f;
            water_ring_vy_[k] = -vy * kWaterBounce;
        } else if (py > kWaterGrid - 1.0f) {
            py = kWaterGrid - 1.0f;
            water_ring_vy_[k] = -vy * kWaterBounce;
        }
        water_ring_x_[k] = px;
        water_ring_y_[k] = py;
    }
}

void HomeUI::RenderWater() {
    if (water_buf_ == nullptr || water_mask_ == nullptr ||
        water_mask_tmp_ == nullptr || water_cov_ == nullptr ||
        water_canvas_ == nullptr) {
        return;
    }
    const int n = kWaterGrid;

    const int S = kWaterCanvasSize;
    uint8_t* cov = water_cov_;
    const float up = static_cast<float>(S) / static_cast<float>(n);

    // 1. Smooth outline. The physics ring is a 26-gon: at rest a chord sags
    //    0.26px and nobody can see it, but a stretched puddle concentrates
    //    curvature on a few spans and the chords start to read as facets. One
    //    centripetal Catmull-Rom point per span doubles the outline for ~26
    //    evaluations a frame. Centripetal (alpha 0.5) rather than uniform:
    //    uniform parameterisation overshoots into loops on unevenly spaced
    //    points, and a loop makes the scanline crossing count odd -- which
    //    shows up as a hole in the fill.
    int m = 0;
    for (int k = 0; k < kWaterRingPoints; ++k) {
        const int k0 = (k + kWaterRingPoints - 1) % kWaterRingPoints;
        const int k1 = (k + 1) % kWaterRingPoints;
        const int k2 = (k + 2) % kWaterRingPoints;
        const float x0 = water_ring_x_[k0];
        const float y0 = water_ring_y_[k0];
        const float x1 = water_ring_x_[k];
        const float y1 = water_ring_y_[k];
        const float x2 = water_ring_x_[k1];
        const float y2 = water_ring_y_[k1];
        const float x3 = water_ring_x_[k2];
        const float y3 = water_ring_y_[k2];
        water_out_x_[m] = x1 * up;
        water_out_y_[m] = y1 * up;
        ++m;

        // Barry-Goldman evaluation at the midpoint of span [P1,P2]. The knots
        // are the square root of the chord length, which is what makes the
        // parameterisation centripetal.
        const float t1 = sqrtf(sqrtf((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0) +
                                     1e-4f));
        const float t2 = t1 + sqrtf(sqrtf((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1) +
                                          1e-4f));
        const float t3 = t2 + sqrtf(sqrtf((x2 - x3) * (x2 - x3) + (y2 - y3) * (y2 - y3) +
                                          1e-4f));
        const float t = 0.5f * (t1 + t2);
        const float a10 = (t1 - t) / t1;
        const float a20 = (t2 - t) / t2;
        const float a21 = (t2 - t) / (t2 - t1);
        const float a31 = (t3 - t) / (t3 - t1);
        const float ax1 = a10 * x0 + (1.0f - a10) * x1;
        const float ay1 = a10 * y0 + (1.0f - a10) * y1;
        const float ax2 = a21 * x1 + (1.0f - a21) * x2;
        const float ay2 = a21 * y1 + (1.0f - a21) * y2;
        const float ax3 = a31 * x2 + (1.0f - a31) * x3;
        const float ay3 = a31 * y2 + (1.0f - a31) * y3;
        const float bx1 = a20 * ax1 + (1.0f - a20) * ax2;
        const float by1 = a20 * ay1 + (1.0f - a20) * ay2;
        const float bx2 = a31 * ax2 + (1.0f - a31) * ax3;
        const float by2 = a31 * ay2 + (1.0f - a31) * ay3;
        water_out_x_[m] = (a21 * bx1 + (1.0f - a21) * bx2) * up;
        water_out_y_[m] = (a21 * by1 + (1.0f - a21) * by2) * up;
        ++m;
    }

    // 2. Bounding box of the outline, in canvas pixels.
    float mnx = 1e9f;
    float mny = 1e9f;
    float mxx = -1e9f;
    float mxy = -1e9f;
    for (int i = 0; i < m; ++i) {
        const float x = water_out_x_[i];
        const float y = water_out_y_[i];
        if (x < mnx) mnx = x;
        if (x > mxx) mxx = x;
        if (y < mny) mny = y;
        if (y > mxy) mxy = y;
    }
    int px0 = static_cast<int>(floorf(mnx)) - kWaterDirtyPad;
    int py0 = static_cast<int>(floorf(mny)) - kWaterDirtyPad;
    int px1 = static_cast<int>(ceilf(mxx)) + kWaterDirtyPad;
    int py1 = static_cast<int>(ceilf(mxy)) + kWaterDirtyPad;
    if (water_full_redraw_) {
        water_full_redraw_ = false;
        px0 = 0;
        py0 = 0;
        px1 = S - 1;
        py1 = S - 1;
    }
    if (px0 < 0) px0 = 0;
    if (py0 < 0) py0 = 0;
    if (px1 > S - 1) px1 = S - 1;
    if (py1 > S - 1) py1 = S - 1;

    // Damage = this frame's box united with the previous frame's, so the pixels
    // the water just left are restored to background -- otherwise a trail stays
    // behind. The STORED box must stay the current one: folding the union back
    // into it turns the rect into a ratchet that can only grow, and after the
    // first full redraw it stayed pinned to the whole canvas (21ms/frame, and
    // the lower half flickered because a 51KB blit outran the panel flush).
    int dx0 = px0;
    int dy0 = py0;
    int dx1 = px1;
    int dy1 = py1;
    if (water_prev_valid_) {
        if (dx0 > water_prev_x0_) dx0 = water_prev_x0_;
        if (dy0 > water_prev_y0_) dy0 = water_prev_y0_;
        if (dx1 < water_prev_x1_) dx1 = water_prev_x1_;
        if (dy1 < water_prev_y1_) dy1 = water_prev_y1_;
    }
    water_prev_x0_ = px0;
    water_prev_y0_ = py0;
    water_prev_x1_ = px1;
    water_prev_y1_ = py1;
    water_prev_valid_ = true;

    // 3. Clear coverage slightly wider than the damage rect: the shadow pass
    //    samples it at (-2,-3), so the outermost damage pixels must read a
    //    cleared value instead of last frame's water.
    int cx0 = dx0 - kWaterClearPad;
    int cy0 = dy0 - kWaterClearPad;
    int cx1 = dx1 + kWaterClearPad;
    int cy1 = dy1 + kWaterClearPad;
    if (cx0 < 0) cx0 = 0;
    if (cy0 < 0) cy0 = 0;
    if (cx1 > S - 1) cx1 = S - 1;
    if (cy1 > S - 1) cy1 = S - 1;
    for (int y = cy0; y <= cy1; ++y) {
        memset(cov + y * S + cx0, 0, static_cast<size_t>(cx1 - cx0 + 1));
    }

    uint16_t* pixels = static_cast<uint16_t*>(water_buf_);
    for (int py = dy0; py <= dy1; ++py) {
        uint16_t* out = pixels + py * S;
        for (int px = dx0; px <= dx1; ++px) {
            out[px] = water_bg_;
        }
    }

    // 4. Rasterise the outline keeping the span ends as floats, so a pixel that
    //    straddles the outline gets its true share of coverage. This replaces
    //    the old "binary fill + two blurs + 4.55x alpha ramp" chain: the edge
    //    goes from about 7px of fog to 1px of antialiasing.
    for (int py = py0; py <= py1; ++py) {
        const float yc = static_cast<float>(py) + 0.5f;
        int count = 0;
        int8_t dirs[kWaterRingPoints * 2 + 2];
        for (int k = 0; k < m; ++k) {
            const int k1 = (k + 1) % m;
            const float y0 = water_out_y_[k];
            const float y1 = water_out_y_[k1];
            if ((y0 <= yc && yc < y1) || (y1 <= yc && yc < y0)) {
                const float tt = (yc - y0) / (y1 - y0);
                water_xs_[count] =
                    water_out_x_[k] + tt * (water_out_x_[k1] - water_out_x_[k]);
                // Keep the crossing direction: a folded outline reverses the
                // winding number, which is what lets the fill distinguish a
                // fold from a genuine hole.
                dirs[count] = (y1 > y0) ? 1 : -1;
                ++count;
            }
        }
        for (int i = 1; i < count; ++i) {
            const float v = water_xs_[i];
            const int8_t dv = dirs[i];
            int j = i - 1;
            while (j >= 0 && water_xs_[j] > v) {
                water_xs_[j + 1] = water_xs_[j];
                dirs[j + 1] = dirs[j];
                --j;
            }
            water_xs_[j + 1] = v;
            dirs[j + 1] = dv;
        }
        uint8_t* crow = cov + py * S;
        // Nonzero winding, not even-odd. Driven into a corner the ring folds
        // over itself; even-odd counts the overlap as "outside" and the fold
        // becomes a white wedge cutting into the water -- the "sphere with air
        // trapped inside" the user reported. Summing signed crossings keeps
        // folded-over area filled, so the puddle reads as one solid pool.
        int wind = 0;
        for (int i = 0; i + 1 < count; ++i) {
            wind += dirs[i];
            if (wind == 0) {
                continue;
            }
            const float xl = water_xs_[i];
            const float xr = water_xs_[i + 1];
            if (xr <= xl) {
                continue;
            }
            int a = static_cast<int>(floorf(xl));
            if (a < 0) a = 0;
            int b = static_cast<int>(ceilf(xr)) - 1;
            if (b > S - 1) b = S - 1;
            for (int x = a; x <= b; ++x) {
                const float xf = static_cast<float>(x);
                const float lo = (xl > xf) ? (xl - xf) : 0.0f;
                const float hi = (xr < xf + 1.0f) ? (xr - xf) : 1.0f;
                float c = hi - lo;
                if (c <= 0.0f) {
                    continue;
                }
                if (c > 1.0f) c = 1.0f;
                const uint8_t v = static_cast<uint8_t>(c * 255.0f + 0.5f);
                if (v > crow[x]) crow[x] = v;
            }
        }
    }

    // 5. Thickness. The old code reused the blurred coverage as thickness, so
    //    the body colour faded across the whole interior. A chamfer (3-4)
    //    distance transform on the 60x60 grid answers "how many cells from the
    //    edge am I" instead: only the last couple of cells vary, so the interior
    //    becomes flat colour and the meniscus a thin line. Two passes over 3600
    //    cells -- cheaper than one of the two blur passes it replaces.
    for (int y = 0; y < n; ++y) {
        const int sy = static_cast<int>((static_cast<float>(y) + 0.5f) * up);
        const uint8_t* row = cov + sy * S;
        for (int x = 0; x < n; ++x) {
            const int sx = static_cast<int>((static_cast<float>(x) + 0.5f) * up);
            water_mask_tmp_[y * n + x] = (row[sx] > 127) ? 1.0f : 0.0f;
        }
    }
    constexpr float kFar = 1000.0f;
    // Seeds are the NON-water cells. The passes then grow inward, so an inside
    // cell ends up holding its distance to the outline. Seeding the inside
    // instead (the obvious-looking way round) makes every interior cell 0 and
    // the colour gradient collapses onto the edge colour.
    for (int i = 0; i < n * n; ++i) {
        water_mask_[i] = (water_mask_tmp_[i] > 0.5f) ? kFar : 0.0f;
    }
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            const int i = y * n + x;
            float d = water_mask_[i];
            if (d == 0.0f) {
                continue;
            }
            if (y > 0) {
                const float* r = water_mask_ + (y - 1) * n;
                if (r[x] + 3.0f < d) d = r[x] + 3.0f;
                if (x > 0 && r[x - 1] + 4.0f < d) d = r[x - 1] + 4.0f;
                if (x < n - 1 && r[x + 1] + 4.0f < d) d = r[x + 1] + 4.0f;
            }
            if (x > 0 && water_mask_[i - 1] + 3.0f < d) {
                d = water_mask_[i - 1] + 3.0f;
            }
            water_mask_[i] = d;
        }
    }
    for (int y = n - 1; y >= 0; --y) {
        for (int x = n - 1; x >= 0; --x) {
            const int i = y * n + x;
            float d = water_mask_[i];
            if (d == 0.0f) {
                continue;
            }
            if (y < n - 1) {
                const float* r = water_mask_ + (y + 1) * n;
                if (r[x] + 3.0f < d) d = r[x] + 3.0f;
                if (x > 0 && r[x - 1] + 4.0f < d) d = r[x - 1] + 4.0f;
                if (x < n - 1 && r[x + 1] + 4.0f < d) d = r[x + 1] + 4.0f;
            }
            if (x < n - 1 && water_mask_[i + 1] + 3.0f < d) {
                d = water_mask_[i + 1] + 3.0f;
            }
            water_mask_[i] = d;
        }
    }

    // 6. Shading. Coverage answers "is there water here", the distance field
    //    answers "how deep", and the palette alone answers "what colour". The
    //    old pipeline drove all of that from one blurred value, so the body
    //    faded across the whole interior and a round specular disc made a flat
    //    film read as a shaded ball. There is deliberately no interior gradient
    //    here: a broad highlight sweeping across the body is the single strongest
    //    "sphere" cue, so the only lighting is the contour pair.
    const float down = static_cast<float>(n) / static_cast<float>(S);

    for (int py = dy0; py <= dy1; ++py) {
        const float gy = (static_cast<float>(py) + 0.5f) * down;
        int gyi = static_cast<int>(gy);
        if (gyi > n - 2) gyi = n - 2;
        if (gyi < 0) gyi = 0;
        const float fy = gy - gyi;
        const float* rowA = water_mask_ + gyi * n;
        const float* rowB = rowA + n;
        const uint8_t* covrow = water_cov_ + py * S;
        const uint8_t* shrow =
            (py >= kWaterShadowDY) ? (water_cov_ + (py - kWaterShadowDY) * S) : nullptr;
        uint16_t* out = pixels + py * S;
        for (int px = dx0; px <= dx1; ++px) {
            const uint8_t a = covrow[px];
            if (a == 0) {
                // Outside the puddle: nothing but the drop shadow. The dirty box
                // was cleared to background already, so pixels with no shadow
                // need no write at all -- a third of the box takes this path.
                const int sxq = px - kWaterShadowDX;
                if (shrow != nullptr && sxq >= 0) {
                    const uint8_t s = shrow[sxq];
                    if (s != 0) {
                        const float f = 1.0f -
                                        (static_cast<float>(s) * (1.0f / 255.0f)) *
                                            kWaterShadowStrength;
                        const int sr = static_cast<int>(water_bg_r_ * f + 0.5f);
                        const int sg = static_cast<int>(water_bg_g_ * f + 0.5f);
                        const int sb = static_cast<int>(water_bg_b_ * f + 0.5f);
                        out[px] = static_cast<uint16_t>((sr << 11) | (sg << 5) | sb);
                    }
                }
                continue;
            }
            const float gx = (static_cast<float>(px) + 0.5f) * down;
            int gxi = static_cast<int>(gx);
            if (gxi > n - 2) gxi = n - 2;
            if (gxi < 0) gxi = 0;
            const float fx = gx - gxi;
            const float dA = rowA[gxi] + (rowA[gxi + 1] - rowA[gxi]) * fx;
            const float dB = rowB[gxi] + (rowB[gxi + 1] - rowB[gxi]) * fx;
            // The chamfer stores 3 units per cell, so /3 yields cells.
            const float dcell = (dA + (dB - dA) * fy) * (1.0f / 3.0f);
            const float depth = dcell * (1.0f / kWaterDepthFull);
            float idxf = depth * 255.0f;
            if (idxf > 255.0f) idxf = 255.0f;
            if (idxf < 0.0f) idxf = 0.0f;
            const int idx = static_cast<int>(idxf);
            int r = water_rlut_[idx];
            int g = water_glut_[idx];
            int b = water_blut_[idx];

            // Contour pair: the palette already darkens toward the outline, and
            // this adds the thin bright line one cell inside it.
            const float glint = 1.0f - fabsf(dcell - kWaterGlintAt) / kWaterGlintWidth;
            if (glint > 0.0f) {
                const float gw = glint * glint * kWaterGlintAmp;
                r += static_cast<int>(gw * 0.55f);
                g += static_cast<int>(gw * 0.90f);
                b += static_cast<int>(gw);
            }

            // Composite the 8-bit colour onto the card, weighted by coverage.
            // Coverage is 1 across the interior, so the edge is the only place
            // where the background shows through.
            const float af = static_cast<float>(a) * (1.0f / 255.0f);
            r = static_cast<int>(water_bg_r_ + (r * 0.125f - water_bg_r_) * af);
            g = static_cast<int>(water_bg_g_ + (g * 0.25f - water_bg_g_) * af);
            b = static_cast<int>(water_bg_b_ + (b * 0.125f - water_bg_b_) * af);
            if (r < 0) r = 0;
            if (r > 31) r = 31;
            if (g < 0) g = 0;
            if (g > 63) g = 63;
            if (b < 0) b = 0;
            if (b > 31) b = 31;
            out[px] = static_cast<uint16_t>((r << 11) | (g << 5) | b);
        }
    }

    DisplayLockGuard lock(display_);
    if (lock) {
        // lv_obj_invalidate_area() takes SCREEN coordinates: internally it
        // intersects the rect with obj->coords (also absolute) and hands the
        // result straight to the display. Passing the canvas-local box here
        // made the rect intersect the canvas as if it sat at (0,0), so only
        // the top-left 120x104 strip of the canvas was ever repainted and the
        // water froze the moment it moved out of that strip.
        lv_area_t obj_coords;
        lv_obj_get_coords(water_canvas_, &obj_coords);
        water_ox_ = obj_coords.x1;
        water_oy_ = obj_coords.y1;
        // LVGL resolves geometry lazily, so the canvas still reports a
        // degenerate rect while BuildWater() draws its first frame. There is
        // nothing to invalidate yet -- ask for a full repaint instead, which
        // the next frame after lv_screen_load() turns into a whole-canvas blit.
        if (obj_coords.x2 <= obj_coords.x1 || obj_coords.y2 <= obj_coords.y1) {
            water_full_redraw_ = true;
            water_prev_valid_ = false;
            return;
        }
        lv_area_t area;
        area.x1 = static_cast<lv_coord_t>(obj_coords.x1 + dx0);
        area.y1 = static_cast<lv_coord_t>(obj_coords.y1 + dy0);
        area.x2 = static_cast<lv_coord_t>(obj_coords.x1 + dx1);
        area.y2 = static_cast<lv_coord_t>(obj_coords.y1 + dy1);
        lv_obj_invalidate_area(water_canvas_, &area);
    }
}

void HomeUI::ShowWaterLocked() {
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kWater;
    if (on_wake_) {
        on_wake_();
    }
    if (water_screen_ != nullptr) {
        lv_screen_load(water_screen_);
        water_full_redraw_ = true;
        water_visible_ = true;
        if (water_eyes_ != nullptr) {
            water_eyes_->eyes().React("happy", 650);
        }
    }
}

void HomeUI::OnWaterClicked(lv_event_t*) {
    HomeUI::GetInstance().ShowWaterLocked();
}

void HomeUI::OnWaterTouchCb(lv_event_t*) {
    lv_indev_t* indev = lv_indev_active();
    if (indev == nullptr) {
        return;
    }
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    HomeUI::GetInstance().StirWater(p.x, p.y);
}

// Dedicated frame loop. Running this in a task instead of an esp_timer callback
// keeps the simulation off the shared timer task, lets render and SPI transfer
// overlap (the pixels are written outside the LVGL lock), and paces itself from
// real elapsed time so a slow frame cannot make the water run in slow motion.
void HomeUI::WaterTask(void* arg) {
    auto* self = static_cast<HomeUI*>(arg);
    static float last_ax = 0.0f;  // raw sensor, reported by the probe
    static float last_ay = 0.0f;
    static float last_az = 0.0f;
    constexpr int64_t kFrameUs = 1000000 / kWaterFps;
    int64_t next_us = esp_timer_get_time();

    while (true) {
        if (!self->water_visible_ || self->active_page_ != Page::kWater) {
            self->water_last_frame_us_ = 0;
            vTaskDelay(pdMS_TO_TICKS(50));
            next_us = esp_timer_get_time();
            continue;
        }

        const int64_t now = esp_timer_get_time();
        float dt = (self->water_last_frame_us_ != 0)
                       ? static_cast<float>(now - self->water_last_frame_us_) * 1e-6f
                       : 1.0f / kWaterFps;
        dt = std::clamp(dt, 0.004f, 0.05f);
        self->water_last_frame_us_ = now;

        const int64_t t_accel0 = esp_timer_get_time();
        float ax = 0.0f;
        float ay = 0.0f;
        float az = 0.0f;
        if (Board::GetInstance().ReadAccelerometer(ax, ay, az)) {
            last_ax = ax;
            last_ay = ay;
            last_az = az;
            const float mag = sqrtf(ax * ax + ay * ay + az * az);
            if (mag > 1.0f) {
                // Bias-corrected and normalised by the full magnitude, so gx/gy
                // are sin(tilt) along each screen axis: a 30 degree tilt reads
                // 0.5 no matter how the board is held.
                float tx = kWaterAxisXSign * (ax - kWaterBiasX) / mag;
                float ty = kWaterAxisYSign * (ay - kWaterBiasY) / mag;
                if (fabsf(tx) < kWaterDeadzone) {
                    tx = 0.0f;
                }
                if (fabsf(ty) < kWaterDeadzone) {
                    ty = 0.0f;
                }
                self->water_gx_ += kWaterFilterAlpha * (tx - self->water_gx_);
                self->water_gy_ += kWaterFilterAlpha * (ty - self->water_gy_);
            }
        }
        const int64_t t_accel1 = esp_timer_get_time();

        // Fixed substep: the springs are stiff enough that letting the step
        // follow the frame time would go unstable the moment a frame runs long.
        constexpr float kFixedStep = 1.0f / 240.0f;
        int steps = static_cast<int>(dt / kFixedStep + 0.5f);
        if (steps < kWaterSubsteps) steps = kWaterSubsteps;
        if (steps > 10) steps = 10;
        const int64_t t_step0 = t_accel1;
        for (int i = 0; i < steps; ++i) {
            self->StepWater(kFixedStep);
        }
        const int64_t t_render0 = esp_timer_get_time();
        self->RenderWater();
        const int64_t t_end = esp_timer_get_time();

        // Frame-rate probe: logs measured fps plus the split between physics and
        // rasterisation every two seconds, so tuning is not done by guesswork.
        static int probe_frames = 0;
        static int64_t probe_start = 0;
        static int64_t probe_step_us = 0;
        static int64_t probe_render_us = 0;
        static int64_t probe_accel_us = 0;
        if (probe_start == 0) {
            probe_start = t_end;
        }
        ++probe_frames;
        probe_accel_us += t_accel1 - t_accel0;
        probe_step_us += t_render0 - t_step0;
        probe_render_us += t_end - t_render0;
        if (t_end - probe_start >= 2000000) {
            const float span = static_cast<float>(t_end - probe_start) * 1e-6f;
            ESP_LOGI(TAG,
                     "water fps=%.1f acc=%.2fms step=%.2fms render=%.2fms "
                     "g=(%.2f,%.2f) raw=(%.2f,%.2f,%.2f) "
                     "bbox_screen=(%d,%d)-(%d,%d)",
                     probe_frames / span,
                     probe_accel_us / 1000.0f / probe_frames,
                     probe_step_us / 1000.0f / probe_frames,
                     probe_render_us / 1000.0f / probe_frames,
                     self->water_gx_, self->water_gy_, last_ax, last_ay, last_az,
                     self->water_ox_ + self->water_prev_x0_,
                     self->water_oy_ + self->water_prev_y0_,
                     self->water_ox_ + self->water_prev_x1_,
                     self->water_oy_ + self->water_prev_y1_);
            probe_frames = 0;
            probe_step_us = 0;
            probe_render_us = 0;
            probe_accel_us = 0;
            probe_start = t_end;
        }

        next_us += kFrameUs;
        int64_t wait_ms = (next_us - esp_timer_get_time()) / 1000;
        if (wait_ms < 1) {
            wait_ms = 1;
            next_us = esp_timer_get_time();
        }
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
}

// ======================= Album / desk standee =======================
//
// One full-bleed 240x240 canvas painted straight from PSRAM; a dark pill that
// shows the position ("3 / 12", or "DEMO 1 / 3" for the built-in set) on entry
// and on tap, then hides itself so the board reads as a plain photo frame.
//
// P1 interaction: horizontal flick = next/previous photo (wraps around);
// tap = show the pill; bottom-edge swipe up = back to the launcher (handled by
// the shared gesture before the album branch in HandleGlobalRelease).
//
// Standee behaviour: while the album page is active IsAlbumActive() makes
// Application::CanEnterSleepMode() return false, and ShowAlbumLocked() wakes
// the panel, so the board neither dims after 60 s nor powers off after 300 s.
// Leaving the album releases that hold and normal power saving resumes.

void HomeUI::BuildAlbum() {
    const size_t bytes = static_cast<size_t>(PhotoAlbum::kOutW) * PhotoAlbum::kOutH * 2;
    album_buf_ = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (album_buf_ == nullptr) {
        ESP_LOGE(TAG, "album: no PSRAM for the %u-byte canvas", static_cast<unsigned>(bytes));
        return;
    }
    memset(album_buf_, 0, bytes);

    album_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(album_screen_, lv_color_hex(kAlbumBackdrop), 0);

    album_canvas_ = lv_canvas_create(album_screen_);
    lv_obj_set_size(album_canvas_, PhotoAlbum::kOutW, PhotoAlbum::kOutH);
    lv_canvas_set_buffer(album_canvas_, album_buf_, PhotoAlbum::kOutW, PhotoAlbum::kOutH,
                         LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(album_canvas_, 0, 0);
    lv_obj_remove_flag(album_canvas_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(album_canvas_, LV_OBJ_FLAG_SCROLLABLE);

    album_chip_ = lv_obj_create(album_screen_);
    lv_obj_set_size(album_chip_, kAlbumChipW, kAlbumChipH);
    lv_obj_set_style_radius(album_chip_, kAlbumChipH / 2, 0);
    lv_obj_set_style_bg_color(album_chip_, lv_color_hex(kAlbumChipBg), 0);
    lv_obj_set_style_bg_opa(album_chip_, kAlbumChipBgOpa, 0);
    lv_obj_set_style_border_width(album_chip_, 0, 0);
    lv_obj_set_style_shadow_width(album_chip_, 0, 0);
    lv_obj_set_style_outline_width(album_chip_, 0, 0);
    lv_obj_set_style_pad_all(album_chip_, 0, 0);
    lv_obj_align(album_chip_, LV_ALIGN_BOTTOM_MID, 0, kAlbumChipY);
    lv_obj_remove_flag(album_chip_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(album_chip_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(album_chip_, LV_OBJ_FLAG_HIDDEN);

    album_chip_label_ = lv_label_create(album_chip_);
    lv_label_set_text(album_chip_label_, "");
    lv_obj_set_style_text_font(album_chip_label_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(album_chip_label_, lv_color_hex(kAlbumChipText), 0);
    lv_obj_center(album_chip_label_);
    lv_obj_remove_flag(album_chip_label_, LV_OBJ_FLAG_CLICKABLE);

    // ---- upload overlay (hidden until a long-press enters upload mode) ----
    album_upload_panel_ = lv_obj_create(album_screen_);
    lv_obj_set_size(album_upload_panel_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_pos(album_upload_panel_, 0, 0);
    lv_obj_set_style_bg_color(album_upload_panel_, lv_color_hex(kAlbumUploadBg), 0);
    lv_obj_set_style_bg_opa(album_upload_panel_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(album_upload_panel_, 0, 0);
    lv_obj_set_style_radius(album_upload_panel_, 0, 0);
    lv_obj_set_style_pad_all(album_upload_panel_, 0, 0);
    lv_obj_set_style_shadow_width(album_upload_panel_, 0, 0);
    lv_obj_set_style_outline_width(album_upload_panel_, 0, 0);
    lv_obj_remove_flag(album_upload_panel_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(album_upload_panel_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(album_upload_panel_, LV_OBJ_FLAG_HIDDEN);

    album_upload_title_ = lv_label_create(album_upload_panel_);
    lv_label_set_text(album_upload_title_, "传图模式");
    lv_obj_set_style_text_font(album_upload_title_, &album_ui_14, 0);
    lv_obj_set_style_text_color(album_upload_title_, lv_color_hex(kAlbumUploadText), 0);
    lv_obj_align(album_upload_title_, LV_ALIGN_TOP_MID, 0, 26);

    album_upload_url_ = lv_label_create(album_upload_panel_);
    lv_label_set_text(album_upload_url_, "http://--");
    lv_obj_set_style_text_font(album_upload_url_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(album_upload_url_, lv_color_hex(kAlbumUploadUrl), 0);
    lv_obj_align(album_upload_url_, LV_ALIGN_TOP_MID, 0, 56);

    album_upload_hint_ = lv_label_create(album_upload_panel_);
    lv_label_set_text(album_upload_hint_, "");
    lv_obj_set_style_text_font(album_upload_hint_, &album_ui_14, 0);
    lv_obj_set_style_text_color(album_upload_hint_, lv_color_hex(kAlbumUploadMuted), 0);
    lv_obj_set_style_text_align(album_upload_hint_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(album_upload_hint_, 220);
    lv_label_set_long_mode(album_upload_hint_, LV_LABEL_LONG_WRAP);
    lv_obj_align(album_upload_hint_, LV_ALIGN_TOP_MID, 0, 82);

    album_upload_status_ = lv_label_create(album_upload_panel_);
    lv_label_set_text(album_upload_status_, "");
    lv_obj_set_style_text_font(album_upload_status_, &album_ui_14, 0);
    lv_obj_set_style_text_color(album_upload_status_, lv_color_hex(kAlbumUploadText), 0);
    lv_obj_align(album_upload_status_, LV_ALIGN_TOP_MID, 0, 138);

    album_upload_done_ = lv_obj_create(album_upload_panel_);
    lv_obj_set_size(album_upload_done_, kAlbumUploadDoneW, kAlbumUploadDoneH);
    lv_obj_set_style_radius(album_upload_done_, kAlbumUploadDoneH / 2, 0);
    lv_obj_set_style_bg_color(album_upload_done_, lv_color_hex(kAlbumUploadDoneBg), 0);
    lv_obj_set_style_bg_opa(album_upload_done_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(album_upload_done_, 0, 0);
    lv_obj_set_style_shadow_width(album_upload_done_, 0, 0);
    lv_obj_set_style_outline_width(album_upload_done_, 0, 0);
    lv_obj_set_style_pad_all(album_upload_done_, 0, 0);
    lv_obj_align(album_upload_done_, LV_ALIGN_BOTTOM_MID, 0, kAlbumUploadDoneY);
    lv_obj_remove_flag(album_upload_done_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(album_upload_done_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* done_label = lv_label_create(album_upload_done_);
    lv_label_set_text(done_label, "完成");
    lv_obj_set_style_text_font(done_label, &album_ui_14, 0);
    lv_obj_set_style_text_color(done_label, lv_color_hex(kAlbumUploadText), 0);
    lv_obj_center(done_label);
    lv_obj_remove_flag(done_label, LV_OBJ_FLAG_CLICKABLE);
}

void HomeUI::StopAlbumChipTimer() {
    if (album_chip_timer_ != nullptr) {
        lv_timer_delete(album_chip_timer_);
        album_chip_timer_ = nullptr;
    }
}

void HomeUI::OnAlbumChipTimer(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    // One-shot timer: LVGL deletes it right after this callback returns.
    self.album_chip_timer_ = nullptr;
    if (self.album_chip_ != nullptr) {
        lv_obj_add_flag(self.album_chip_, LV_OBJ_FLAG_HIDDEN);
    }
}

void HomeUI::UpdateAlbumChip() {
    if (album_chip_label_ == nullptr) {
        return;
    }
    char buf[32];
    if (album_count_ <= 0 || album_index_ < 0) {
        snprintf(buf, sizeof(buf), "-- / --");
    } else if (PhotoAlbum::GetInstance().UsingDemo()) {
        snprintf(buf, sizeof(buf), "DEMO %d / %d", album_index_ + 1, album_count_);
    } else {
        snprintf(buf, sizeof(buf), "%d / %d", album_index_ + 1, album_count_);
    }
    lv_label_set_text(album_chip_label_, buf);
}

void HomeUI::ShowAlbumChip(bool auto_hide) {
    if (album_chip_ == nullptr) {
        return;
    }
    UpdateAlbumChip();
    lv_obj_remove_flag(album_chip_, LV_OBJ_FLAG_HIDDEN);
    StopAlbumChipTimer();
    if (auto_hide) {
        album_chip_timer_ = lv_timer_create(OnAlbumChipTimer, kAlbumChipHoldMs, nullptr);
        if (album_chip_timer_ != nullptr) {
            lv_timer_set_repeat_count(album_chip_timer_, 1);
        }
    }
}

void HomeUI::ShowAlbumPhoto(int index) {
    if (album_count_ <= 0 || album_buf_ == nullptr) {
        return;
    }
    int next = index % album_count_;
    if (next < 0) {
        next += album_count_;
    }
    album_index_ = next;
    PhotoAlbum::GetInstance().Render(album_index_, album_buf_);
    UpdateAlbumChip();
    if (active_page_ == Page::kAlbum && album_canvas_ != nullptr) {
        // The canvas source buffer changed in place; repaint the whole frame.
        lv_obj_invalidate(album_canvas_);
    }
}

void HomeUI::ShowAlbumLocked() {
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kAlbum;
    // Album is the desk-standee mode: undo a previous dim right away.
    if (on_wake_) {
        on_wake_();
    }
    if (album_screen_ == nullptr || album_buf_ == nullptr) {
        return;
    }
    StopAlbumChipTimer();

    PhotoAlbum& album = PhotoAlbum::GetInstance();
    album.Refresh();
    album_count_ = album.Count();
    album_index_ = 0;

    // Decode the first photo BEFORE loading the screen so its very first frame
    // already shows the image instead of flashing black.
    if (album_count_ > 0) {
        album.Render(0, album_buf_);
    } else {
        memset(album_buf_, 0, static_cast<size_t>(PhotoAlbum::kOutW) * PhotoAlbum::kOutH * 2);
    }
    UpdateAlbumChip();
    lv_screen_load(album_screen_);
    ShowAlbumChip(true);
}

// ---- Album upload mode (M2) ---------------------------------------------
//
// Holding the photo for one second toggles the Wi-Fi photo manager: a dark
// panel covers the photo and shows the browser address. Uploads, deletes and
// reorders done there bump PhotoAlbum::Revision(); a 400 ms LVGL timer follows
// that revision, but only to refresh the counter text, using the non-blocking
// TrySnapshot() so a flash write on the HTTP task never stalls the UI loop.
// The canvas behind the opaque panel is not re-decoded while it is hidden:
// leaving upload mode hides the panel, stops the HTTP server, reloads the
// index and shows the newest photo. Any other route out of the album also
// exits upload mode through LeaveAlbumIfNeededLocked().

void HomeUI::StopAlbumLongTimer() {
    if (album_long_timer_ != nullptr) {
        lv_timer_delete(album_long_timer_);
        album_long_timer_ = nullptr;
    }
}

void HomeUI::UpdateAlbumUploadStatusLocked() {
    if (album_upload_status_ == nullptr) {
        return;
    }
    // Never block the LVGL task on the album mutex: if the HTTP task is in the
    // middle of a flash write, keep the previous counter and retry next tick.
    int n = 0;
    bool demo = true;
    if (!PhotoAlbum::GetInstance().TrySnapshot(&n, &demo)) {
        return;
    }
    if (demo) {
        n = 0;
    }
    char buf[48];
    snprintf(buf, sizeof(buf), "已上传 %d / %d 张", n, PhotoAlbum::kMaxPhotos);
    lv_label_set_text(album_upload_status_, buf);
}

void HomeUI::EnterAlbumUploadLocked() {
    if (album_upload_panel_ == nullptr || album_upload_) {
        return;
    }
    std::string url;
    const bool ok = AlbumUpload::GetInstance().Start(&url);
    album_upload_ = true;
    StopAlbumChipTimer();
    if (album_chip_ != nullptr) {
        lv_obj_add_flag(album_chip_, LV_OBJ_FLAG_HIDDEN);
    }
    if (ok) {
        lv_label_set_text(album_upload_url_, url.c_str());
        lv_label_set_text(album_upload_hint_, "手机或电脑浏览器打开");
    } else {
        lv_label_set_text(album_upload_url_, "--");
        lv_label_set_text(album_upload_hint_, "未连接网络，请先配网");
    }
    album_rev_seen_ = PhotoAlbum::GetInstance().Revision();
    UpdateAlbumUploadStatusLocked();
    lv_obj_remove_flag(album_upload_panel_, LV_OBJ_FLAG_HIDDEN);
    if (album_poll_timer_ == nullptr) {
        album_poll_timer_ = lv_timer_create(OnAlbumUploadPoll, kAlbumUploadPollMs, nullptr);
    }
}

void HomeUI::ExitAlbumUploadLocked() {
    const bool was_upload = album_upload_;
    album_upload_ = false;
    if (album_poll_timer_ != nullptr) {
        lv_timer_delete(album_poll_timer_);
        album_poll_timer_ = nullptr;
    }
    if (album_upload_panel_ != nullptr) {
        lv_obj_add_flag(album_upload_panel_, LV_OBJ_FLAG_HIDDEN);
    }
    if (!was_upload) {
        return;
    }
    AlbumUpload::GetInstance().Stop();

    // The library may have changed while the panel was up: reload the index
    // and show the newest photo if anything was uploaded, deleted or moved.
    PhotoAlbum& album = PhotoAlbum::GetInstance();
    album.Refresh();
    const uint32_t rev_now = album.Revision();
    album_count_ = album.Count();
    if (rev_now != album_rev_seen_) {
        album_rev_seen_ = rev_now;
        album_index_ = album_count_ - 1;
    }
    if (album_index_ < 0 || album_index_ >= album_count_) {
        album_index_ = album_count_ - 1;
    }
    if (album_count_ > 0) {
        ShowAlbumPhoto(album_index_);
        ShowAlbumChip(true);
    }
}

void HomeUI::LeaveAlbumIfNeededLocked() {
    StopAlbumLongTimer();
    album_long_press_fired_ = false;
    if (album_upload_) {
        ExitAlbumUploadLocked();
    }
}

bool HomeUI::AlbumDoneHit(int x, int y) const {
    if (album_upload_done_ == nullptr) {
        return false;
    }
    lv_area_t a;
    lv_obj_get_coords(album_upload_done_, &a);
    return x >= a.x1 - kAlbumDoneSlopPx && x <= a.x2 + kAlbumDoneSlopPx &&
           y >= a.y1 - kAlbumDoneSlopPx && y <= a.y2 + kAlbumDoneSlopPx;
}

void HomeUI::OnAlbumLongPress(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    // One-shot timer: LVGL deletes it after this callback returns.
    self.album_long_timer_ = nullptr;
    if (self.active_page_ != Page::kAlbum) {
        return;
    }
    self.album_long_press_fired_ = true;
    if (self.album_upload_) {
        self.ExitAlbumUploadLocked();
    } else {
        self.EnterAlbumUploadLocked();
    }
}

void HomeUI::OnAlbumUploadPoll(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    if (!self.album_upload_) {
        return;
    }
    PhotoAlbum& album = PhotoAlbum::GetInstance();
    const uint32_t rev = album.Revision();
    if (rev == self.album_rev_seen_) {
        return;
    }
    self.album_rev_seen_ = rev;
    // The panel hides the photo, so decoding and repainting it now would only
    // burn CPU and flash time: just follow the count, and let
    // ExitAlbumUploadLocked() show the newest photo once the panel is gone.
    int n = 0;
    bool demo = true;
    if (album.TrySnapshot(&n, &demo)) {
        self.album_count_ = n;
    }
    self.UpdateAlbumUploadStatusLocked();
}

// ======================= Voice recorder app =======================
// Dark "phone recorder" look on the same 240x240 panel:
//   list -> recording -> detail -> voice naming
// The list scrolls through all memos (vertical drag inside the viewport; a
// recycled 6-row pool keeps memory flat for any count); tapping the red mic
// starts recording, stopping lands on the detail page where playback, voice
// naming and delete live. Bottom-edge swipe goes back one level (naming ->
// detail -> list -> launcher), matching the pomodoro settings page.

namespace {

std::string RecClockText(uint32_t ms) {
    const uint32_t sec = ms / 1000;
    char buf[16];
    if (sec >= 3600) {
        snprintf(buf, sizeof(buf), "%u:%02u:%02u", static_cast<unsigned>(sec / 3600),
                 static_cast<unsigned>((sec / 60) % 60), static_cast<unsigned>(sec % 60));
    } else {
        snprintf(buf, sizeof(buf), "%02u:%02u", static_cast<unsigned>(sec / 60),
                 static_cast<unsigned>(sec % 60));
    }
    return buf;
}

std::string RecDateText(uint32_t ts) {
    time_t t = static_cast<time_t>(ts);
    struct tm tm_now;
    localtime_r(&t, &tm_now);
    char buf[32];
    snprintf(buf, sizeof(buf), "%02d-%02d %02d:%02d", tm_now.tm_mon + 1, tm_now.tm_mday,
             tm_now.tm_hour, tm_now.tm_min);
    return buf;
}

lv_obj_t* RecLabel(lv_obj_t* parent, const char* text, uint32_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, &rec_ui_14, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_remove_flag(label, LV_OBJ_FLAG_CLICKABLE);
    return label;
}

lv_obj_t* RecPill(lv_obj_t* parent, int x, int y, int w, int h, uint32_t bg,
                  uint32_t rim = 0, uint32_t side = 0, int side_px = 2) {
    if (side != 0 && side_px > 0) {
        MakeBox(parent, x, y + side_px, w, h, h / 2, side);
    }
    lv_obj_t* obj = lv_obj_create(parent);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_style_radius(obj, h / 2, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, rim != 0 ? 1 : 0, 0);
    if (rim != 0) {
        lv_obj_set_style_border_color(obj, lv_color_hex(rim), 0);
    }
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

void RecSetHidden(lv_obj_t* obj, bool hidden) {
    if (obj == nullptr) {
        return;
    }
    if (hidden) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

}  // namespace

void HomeUI::BuildRecorder() {
    // ---------------- list page ----------------
    rec_list_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_list_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_list_screen_, &rec_ui_14, 0);

    rec_list_eyes_ = new MiniEyesBar();
    rec_list_eyes_->Build(rec_list_screen_, kRecText, kRecBg, kRecLine);

    lv_obj_t* title = RecLabel(rec_list_screen_, "录音机", kRecText);
    lv_obj_set_pos(title, 14, 9);

    rec_storage_label_ = RecLabel(rec_list_screen_, "临时内存（重启清空）", kRecMuted);
    lv_obj_set_pos(rec_storage_label_, 14, 34);
    lv_obj_set_width(rec_storage_label_, 214);
    lv_label_set_long_mode(rec_storage_label_, LV_LABEL_LONG_DOT);

    // Scrollable list viewport (rows live on a content slab whose height is
    // n * kRecRowH, so LVGL's own scroll/momentum handles the range).
    rec_list_view_ = lv_obj_create(rec_list_screen_);
    lv_obj_set_size(rec_list_view_, 240, kRecListViewH);
    lv_obj_set_pos(rec_list_view_, 0, kRecListY);
    lv_obj_set_style_bg_opa(rec_list_view_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rec_list_view_, 0, 0);
    lv_obj_set_style_shadow_width(rec_list_view_, 0, 0);
    lv_obj_set_style_outline_width(rec_list_view_, 0, 0);
    lv_obj_set_style_radius(rec_list_view_, 0, 0);
    lv_obj_set_style_pad_all(rec_list_view_, 0, 0);
    lv_obj_set_scroll_dir(rec_list_view_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(rec_list_view_, LV_SCROLLBAR_MODE_ON);
    lv_obj_set_style_width(rec_list_view_, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(rec_list_view_, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(rec_list_view_, lv_color_hex(kRecLine), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(rec_list_view_, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(rec_list_view_, 2, LV_PART_SCROLLBAR);

    rec_list_content_ = lv_obj_create(rec_list_view_);
    lv_obj_set_size(rec_list_content_, 240, 1);
    lv_obj_set_pos(rec_list_content_, 0, 0);
    lv_obj_set_style_bg_opa(rec_list_content_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rec_list_content_, 0, 0);
    lv_obj_set_style_shadow_width(rec_list_content_, 0, 0);
    lv_obj_set_style_outline_width(rec_list_content_, 0, 0);
    lv_obj_set_style_radius(rec_list_content_, 0, 0);
    lv_obj_set_style_pad_all(rec_list_content_, 0, 0);
    lv_obj_remove_flag(rec_list_content_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(rec_list_content_, LV_OBJ_FLAG_SCROLLABLE);

    for (int i = 0; i < kRecPoolRows; ++i) {
        // Cream row card: small waveform badge on the left, name, duration.
        lv_obj_t* row = lv_obj_create(rec_list_content_);
        lv_obj_set_size(row, 220, kRecRowH - 4);
        lv_obj_set_pos(row, 10, i * kRecRowH);
        lv_obj_set_style_radius(row, 11, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(kRecCard), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(kRecLine), 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_outline_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t* badge = MakeBox(row, 6, (kRecRowH - 4 - 25) / 2, 25, 25,
                                  LV_RADIUS_CIRCLE, kClockPillBg);
        static const int kBadgeBars[3] = {8, 14, 10};
        for (int b = 0; b < 3; ++b) {
            MakeBox(badge, 5 + b * 5, (25 - kBadgeBars[b]) / 2, 4, kBadgeBars[b], 2,
                    kRecAccent);
        }

        lv_obj_t* name = RecLabel(row, "", kRecText);
        lv_obj_set_width(name, 118);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 38, 0);

        lv_obj_t* meta = RecLabel(row, "", kRecMuted);
        lv_obj_set_width(meta, 58);
        lv_label_set_long_mode(meta, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(meta, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_align(meta, LV_ALIGN_RIGHT_MID, -8, 0);

        rec_row_[i] = row;
        rec_row_name_[i] = name;
        rec_row_meta_[i] = meta;
        rec_row_pool_idx_[i] = -1;
    }
    lv_obj_add_event_cb(rec_list_view_, OnRecListScroll, LV_EVENT_SCROLL, this);

    rec_empty_label_ = RecLabel(rec_list_screen_, "还没有录音\n点右下角的按钮开始", kRecMuted);
    lv_obj_set_style_text_align(rec_empty_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(rec_empty_label_, 200);
    lv_obj_set_pos(rec_empty_label_, 20, 92);

    // Orange record key with a deep side, cream mic glyph.
    rec_btn_record_ = MakeRaisedDisc(rec_list_screen_, 176, 172, 52, kRecAccent,
                                     kRecAccent, kRecAccentDeep);
    rec_btn_record_icon_ = lv_label_create(rec_btn_record_);
    lv_label_set_text(rec_btn_record_icon_, MATERIAL_SYMBOLS_MIC);
    lv_obj_set_style_text_font(rec_btn_record_icon_, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(rec_btn_record_icon_, lv_color_hex(kRecCard), 0);
    lv_obj_center(rec_btn_record_icon_);
    lv_obj_remove_flag(rec_btn_record_icon_, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(rec_btn_record_, kActRecRecord, Page::kRecorderList, 0, 8, 8);

    rec_count_label_ = RecLabel(rec_list_screen_, "", kRecMuted);
    lv_obj_set_pos(rec_count_label_, 14, 186);
    lv_obj_set_style_text_line_space(rec_count_label_, 2, 0);
    AddSwipeUpLayer(rec_list_screen_, kRecHint);

    // ---------------- recording page ----------------
    rec_rec_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_rec_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_rec_screen_, &rec_ui_14, 0);

    rec_rec_eyes_ = new MiniEyesBar();
    rec_rec_eyes_->Build(rec_rec_screen_, kRecText, kRecBg, kRecLine);

    lv_obj_t* rec_title = RecLabel(rec_rec_screen_, "正在录音", kRecText);
    lv_obj_set_pos(rec_title, 14, 9);

    rec_elapsed_label_ = lv_label_create(rec_rec_screen_);
    lv_label_set_text(rec_elapsed_label_, "00:00");
    lv_obj_set_style_text_font(rec_elapsed_label_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_color(rec_elapsed_label_, lv_color_hex(kRecText), 0);
    lv_obj_align(rec_elapsed_label_, LV_ALIGN_TOP_MID, 0, 42);
    lv_obj_remove_flag(rec_elapsed_label_, LV_OBJ_FLAG_CLICKABLE);

    // Cream card holding the live waveform.
    MakeRaisedBox(rec_rec_screen_, 22, 88, 196, 58, 16, kRecCard, kRecLine,
                  kClockCardSide, 3);

    for (int i = 0; i < kRecWaveBars; ++i) {
        lv_obj_t* bar = MakeBox(rec_rec_screen_, 57 + (i * 64) / 10,
                                kRecWaveCenterY - 2, 4, 4, 2, kRecAccent);
        rec_wave_bar_[i] = bar;
    }

    lv_obj_t* stop_hint = RecLabel(rec_rec_screen_, "再点一下停止并保存", kRecMuted);
    lv_obj_align(stop_hint, LV_ALIGN_TOP_MID, 0, 152);

    // 52px key at y=172 (side to 227) keeps 3px clear of the swipe bar (230).
    rec_stop_btn_ = MakeRaisedDisc(rec_rec_screen_, 94, 172, 52, kRecAccent,
                                   kRecAccent, kRecAccentDeep);
    lv_obj_t* stop_icon = lv_label_create(rec_stop_btn_);
    lv_label_set_text(stop_icon, MATERIAL_SYMBOLS_STOP);
    lv_obj_set_style_text_font(stop_icon, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(stop_icon, lv_color_hex(kRecCard), 0);
    lv_obj_center(stop_icon);
    lv_obj_remove_flag(stop_icon, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(rec_stop_btn_, kActRecStopRecord, Page::kRecorderRecording, 0, 10, 10);
    AddSwipeUpLayer(rec_rec_screen_, kRecHint);

    // ---------------- detail page ----------------
    rec_detail_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_detail_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_detail_screen_, &rec_ui_14, 0);

    rec_detail_eyes_ = new MiniEyesBar();
    rec_detail_eyes_->Build(rec_detail_screen_, kRecText, kRecBg, kRecLine);

    // y=1 so the 2px side box ends at row 30, above the divider at y=31.
    lv_obj_t* back_btn = MakeRaisedDisc(rec_detail_screen_, 10, 1, 28, kRecCard,
                                        kRecLine, kClockCardSide, 2);
    lv_obj_t* back_icon = lv_label_create(back_btn);
    lv_label_set_text(back_icon, MATERIAL_SYMBOLS_ARROW_BACK);
    lv_obj_set_style_text_font(back_icon, &font_material_symbols_20_4, 0);
    lv_obj_set_style_text_color(back_icon, lv_color_hex(kRecText), 0);
    lv_obj_center(back_icon);
    lv_obj_remove_flag(back_icon, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(back_btn, kActRecBack, Page::kRecorderDetail, 0, 8, 8);

    lv_obj_t* detail_title = RecLabel(rec_detail_screen_, "录音详情", kRecText);
    lv_obj_set_pos(detail_title, 42, 9);

    rec_detail_name_ = RecLabel(rec_detail_screen_, "--", kRecText);
    lv_obj_set_pos(rec_detail_name_, 16, 42);
    lv_obj_set_width(rec_detail_name_, 208);
    lv_label_set_long_mode(rec_detail_name_, LV_LABEL_LONG_DOT);

    rec_detail_meta_ = RecLabel(rec_detail_screen_, "", kRecMuted);
    lv_obj_set_pos(rec_detail_meta_, 16, 64);

    // Cream progress card (86..136, side to 139): track at 101..106 and the
    // elapsed/total row at 113..130, both with breathing room inside the rim.
    MakeRaisedBox(rec_detail_screen_, 14, 86, 212, 50, 15, kRecCard, kRecLine,
                  kClockCardSide, 3);
    lv_obj_t* track = MakeBox(rec_detail_screen_, 28, 101, kRecDetailTrackW, 5, 3,
                              kClockCardRim);
    rec_progress_fill_ = MakeBox(track, 0, 0, 0, 5, 3, kRecAccent);

    rec_pos_label_ = RecLabel(rec_detail_screen_, "00:00", kRecMuted);
    lv_obj_set_pos(rec_pos_label_, 28, 113);
    rec_dur_label_ = RecLabel(rec_detail_screen_, "00:00", kRecMuted);
    lv_obj_set_width(rec_dur_label_, 60);
    lv_obj_set_style_text_align(rec_dur_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(rec_dur_label_, 152, 113);

    // Play key 142..188 (side to 191): 3px below the card side, 3px above the
    // bottom pills at 194.
    lv_obj_t* play_btn = MakeRaisedDisc(rec_detail_screen_, 97, 142, 46, kRecAccent,
                                        kRecAccent, kRecAccentDeep);
    rec_play_icon_ = lv_label_create(play_btn);
    lv_label_set_text(rec_play_icon_, MATERIAL_SYMBOLS_PLAY_ARROW);
    lv_obj_set_style_text_font(rec_play_icon_, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(rec_play_icon_, lv_color_hex(kRecCard), 0);
    lv_obj_center(rec_play_icon_);
    lv_obj_remove_flag(rec_play_icon_, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(play_btn, kActRecPlayPause, Page::kRecorderDetail, 0, 10, 10);

    lv_obj_t* rename_btn = RecPill(rec_detail_screen_, 16, 194, 96, 32, kRecCard,
                                   kRecLine, kClockCardSide, 2);
    lv_obj_t* rename_label = RecLabel(rename_btn, "语音命名", kRecText);
    lv_obj_center(rename_label);
    RegisterHotspot(rename_btn, kActRecRename, Page::kRecorderDetail, 0, 4, 6);

    rec_delete_btn_ = RecPill(rec_detail_screen_, 128, 194, 96, 32, kRecDangerBg,
                              kRecDangerRim, kRecDangerSide, 2);
    rec_delete_label_ = RecLabel(rec_delete_btn_, "删除", kRecDangerText);
    lv_obj_center(rec_delete_label_);
    RegisterHotspot(rec_delete_btn_, kActRecDelete, Page::kRecorderDetail, 0, 4, 6);
    AddSwipeUpLayer(rec_detail_screen_, kRecHint);

    // ---------------- voice naming page ----------------
    rec_name_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_name_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_name_screen_, &rec_ui_14, 0);

    rec_name_eyes_ = new MiniEyesBar();
    rec_name_eyes_->Build(rec_name_screen_, kRecText, kRecBg, kRecLine);

    lv_obj_t* name_title = RecLabel(rec_name_screen_, "语音命名", kRecText);
    lv_obj_set_pos(name_title, 14, 9);

    // Listening halo (thin rim ring + soft peach disc) around the cream mic key.
    lv_obj_t* halo = lv_obj_create(rec_name_screen_);
    lv_obj_set_pos(halo, 81, 35);
    lv_obj_set_size(halo, 78, 78);
    lv_obj_set_style_radius(halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(halo, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(halo, 1, 0);
    lv_obj_set_style_border_color(halo, lv_color_hex(kClockPillRim), 0);
    lv_obj_set_style_shadow_width(halo, 0, 0);
    lv_obj_set_style_outline_width(halo, 0, 0);
    lv_obj_set_style_pad_all(halo, 0, 0);
    lv_obj_remove_flag(halo, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(halo, LV_OBJ_FLAG_SCROLLABLE);
    MakeBox(rec_name_screen_, 85, 39, 70, 70, LV_RADIUS_CIRCLE, kClockPillBg);
    rec_name_disc_ = MakeRaisedDisc(rec_name_screen_, 88, 42, 64, kRecCard,
                                    kRecLine, kClockCardSide, 3);
    lv_obj_t* name_mic = lv_label_create(rec_name_disc_);
    lv_label_set_text(name_mic, MATERIAL_SYMBOLS_MIC);
    lv_obj_set_style_text_font(name_mic, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(name_mic, lv_color_hex(kRecAccent), 0);
    lv_obj_center(name_mic);
    lv_obj_remove_flag(name_mic, LV_OBJ_FLAG_CLICKABLE);

    rec_name_status_ = RecLabel(rec_name_screen_, "请说出录音名称", kRecText);
    lv_obj_set_width(rec_name_status_, 220);
    lv_obj_set_style_text_align(rec_name_status_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(rec_name_status_, 10, 116);

    rec_name_result_ = RecLabel(rec_name_screen_, "", kRecMuted);
    lv_obj_set_width(rec_name_result_, 216);
    lv_obj_set_style_text_align(rec_name_result_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(rec_name_result_, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(rec_name_result_, 12, 138);

    rec_name_cancel_btn_ = RecPill(rec_name_screen_, 12, 192, 64, 34, kRecCard,
                                   kRecLine, kClockCardSide, 2);
    lv_obj_t* cancel_label = RecLabel(rec_name_cancel_btn_, "取消", kRecMuted);
    lv_obj_center(cancel_label);
    RegisterHotspot(rec_name_cancel_btn_, kActRecNameCancel, Page::kRecorderName, 0, 6, 6);

    rec_name_mid_btn_ = RecPill(rec_name_screen_, 86, 192, 68, 34, kRecCard,
                                kRecLine, kClockCardSide, 2);
    rec_name_mid_label_ = RecLabel(rec_name_mid_btn_, "重说", kRecText);
    lv_obj_center(rec_name_mid_label_);
    lv_obj_add_flag(rec_name_mid_btn_, LV_OBJ_FLAG_HIDDEN);
    RegisterHotspot(rec_name_mid_btn_, kActRecNameMid, Page::kRecorderName, 0, 6, 6);

    rec_name_primary_btn_ = RecPill(rec_name_screen_, 160, 192, 68, 34, kRecAccent,
                                    kRecAccent, kRecAccentDeep, 2);
    rec_name_primary_label_ = RecLabel(rec_name_primary_btn_, "说完了", kRecCard);
    lv_obj_center(rec_name_primary_label_);
    RegisterHotspot(rec_name_primary_btn_, kActRecNamePrimary, Page::kRecorderName, 0, 6, 6);
    AddSwipeUpLayer(rec_name_screen_, kRecHint);
}

void HomeUI::StartRecorderUiTimer() {
    if (rec_ui_timer_ == nullptr) {
        rec_ui_timer_ = lv_timer_create(OnRecorderUiTimer, 150, nullptr);
    }
}

void HomeUI::StopRecorderUiTimer() {
    if (rec_ui_timer_ != nullptr) {
        lv_timer_delete(rec_ui_timer_);
        rec_ui_timer_ = nullptr;
    }
}

void HomeUI::OnRecorderUiTimer(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    vr.Tick();
    if (self.active_page_ == Page::kRecorderList) {
        // Auto-retry a TF-card mount that failed due to the boot-time memory
        // peak (see VoiceRecorder::SdRetrying()).
        if (vr.SdRetrying() && vr.RetrySdMount()) {
            self.RefreshRecorderListLocked();
            return;
        }
        self.UpdateRecorderStorageLocked();
    } else if (self.active_page_ == Page::kRecorderRecording) {
        self.UpdateRecorderRecordingUi();
    } else if (self.active_page_ == Page::kRecorderDetail) {
        self.UpdateRecorderDetailUi();
    } else if (self.active_page_ == Page::kRecorderName) {
        self.UpdateRecorderNamingUi();
    }
}

void HomeUI::ShowRecorderLocked() {
    LeaveAlbumIfNeededLocked();
    DisarmRecorderDelete();
    rec_detail_id_.clear();
    active_page_ = Page::kRecorderList;
    if (on_wake_) {
        on_wake_();
    }
    if (on_recorder_enter_) {
        on_recorder_enter_();
    }
    VoiceRecorder::GetInstance().BeginSession();
    RefreshRecorderListLocked();
    if (rec_list_view_ != nullptr) {
        lv_obj_scroll_to_y(rec_list_view_, 0, LV_ANIM_OFF);
        UpdateRecorderListRowsLocked();
    }
    if (rec_list_screen_ != nullptr) {
        lv_screen_load(rec_list_screen_);
    }
    StartRecorderUiTimer();
}

void HomeUI::LeaveRecorderIfNeededLocked() {
    if (!IsRecorderActive()) {
        return;
    }
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    vr.StopPlayback();
    vr.CancelNaming();
    if (vr.IsRecording()) {
        vr.StopRecording();
    }
    DisarmRecorderDelete();
    StopRecorderUiTimer();
    if (on_recorder_exit_) {
        on_recorder_exit_();
    }
}

void HomeUI::ShowRecorderListLocked() {
    VoiceRecorder::GetInstance().StopPlayback();
    DisarmRecorderDelete();
    active_page_ = Page::kRecorderList;
    RefreshRecorderListLocked();
    if (rec_list_screen_ != nullptr) {
        lv_screen_load(rec_list_screen_);
        if (rec_list_eyes_ != nullptr) {
            rec_list_eyes_->eyes().React("happy", 650);
        }
    }
    StartRecorderUiTimer();
}

void HomeUI::ShowRecorderRecordingLocked() {
    active_page_ = Page::kRecorderRecording;
    if (rec_elapsed_label_ != nullptr) {
        lv_label_set_text(rec_elapsed_label_, "00:00");
    }
    for (int i = 0; i < kRecWaveBars; ++i) {
        if (rec_wave_bar_[i] != nullptr) {
            lv_obj_set_height(rec_wave_bar_[i], 4);
            lv_obj_set_y(rec_wave_bar_[i], kRecWaveCenterY - 2);
        }
    }
    if (rec_rec_screen_ != nullptr) {
        lv_screen_load(rec_rec_screen_);
    }
    StartRecorderUiTimer();
    UpdateRecorderRecordingUi();
}

void HomeUI::ShowRecorderDetailLocked(const std::string& id) {
    if (id.empty()) {
        ShowRecorderListLocked();
        return;
    }
    rec_detail_id_ = id;
    DisarmRecorderDelete();
    active_page_ = Page::kRecorderDetail;
    RefreshRecorderDetailLocked();
    if (rec_detail_screen_ != nullptr) {
        lv_screen_load(rec_detail_screen_);
        if (rec_detail_eyes_ != nullptr) {
            rec_detail_eyes_->eyes().React("happy", 650);
        }
    }
    StartRecorderUiTimer();
}

void HomeUI::ShowRecorderNameLocked() {
    active_page_ = Page::kRecorderName;
    rec_name_last_state_ = VoiceRecorder::NameState::kIdle;
    rec_name_pulse_ = 0;
    if (rec_name_screen_ != nullptr) {
        lv_screen_load(rec_name_screen_);
        if (rec_name_eyes_ != nullptr) {
            rec_name_eyes_->eyes().React("happy", 650);
        }
    }
    StartRecorderUiTimer();
    UpdateRecorderNamingUi();
}

void HomeUI::StartRecorderNamingForDetail() {
    if (rec_detail_id_.empty()) {
        return;
    }
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    vr.StopPlayback();
    DisarmRecorderDelete();
    vr.StartNaming(rec_detail_id_);
    ShowRecorderNameLocked();
}

void HomeUI::FinishRecordingLocked() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    const bool saved = vr.StopRecording();
    if (saved && !vr.LastSavedId().empty()) {
        rec_detail_id_ = vr.LastSavedId();
        DisarmRecorderDelete();
        active_page_ = Page::kRecorderDetail;
        RefreshRecorderDetailLocked();
        if (rec_detail_screen_ != nullptr) {
            lv_screen_load(rec_detail_screen_);
        }
    } else {
        active_page_ = Page::kRecorderList;
        RefreshRecorderListLocked();
        if (rec_list_screen_ != nullptr) {
            lv_screen_load(rec_list_screen_);
        }
    }
    StartRecorderUiTimer();
    if (saved && stage_ != nullptr) {
        // Queued while the detail page is showing; plays once back on the desk.
        const int secs = std::max(1, static_cast<int>((rec_detail_duration_ms_ + 500) / 1000));
        char buf[32];
        snprintf(buf, sizeof(buf), "记下了，%d 秒", secs);
        stage_->Emit(StageManager::kPriNormal, buf, 2800);
    }
}

void HomeUI::DisarmRecorderDelete() {
    rec_delete_armed_ = false;
    rec_delete_arm_us_ = 0;
    if (rec_delete_label_ != nullptr) {
        lv_label_set_text(rec_delete_label_, "删除");
        lv_obj_set_style_text_color(rec_delete_label_, lv_color_hex(kRecDangerText), 0);
    }
    if (rec_delete_btn_ != nullptr) {
        lv_obj_set_style_bg_color(rec_delete_btn_, lv_color_hex(kRecDangerBg), 0);
    }
}

void HomeUI::UpdateRecorderStorageLocked() {
    if (rec_storage_label_ == nullptr) {
        return;
    }
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    uint64_t total = 0;
    uint64_t free_bytes = 0;
    vr.GetStorageBytes(&total, &free_bytes);
    char buf[64];
    if (vr.UsingSd()) {
        const unsigned long long free_mb = free_bytes / (1024ULL * 1024ULL);
        if (free_mb >= 1) {
            snprintf(buf, sizeof(buf), "TF卡 剩余 %lluMB", free_mb);
        } else {
            snprintf(buf, sizeof(buf), "TF卡 剩余 %lluKB",
                     static_cast<unsigned long long>(free_bytes / 1024ULL));
        }
    } else if (vr.SdRetrying()) {
        snprintf(buf, sizeof(buf), "TF卡连接中，请稍候…");
    } else if (vr.SdMountFailedLowMem()) {
        snprintf(buf, sizeof(buf), "TF卡识别失败 · 临时内存");
    } else {
        snprintf(buf, sizeof(buf), "未插卡 · 临时内存（重启清空）");
    }
    if (std::string(lv_label_get_text(rec_storage_label_)) != buf) {
        lv_label_set_text(rec_storage_label_, buf);
    }
    // Keep the empty-list hint honest about the storage state, so a pending
    // card mount never looks like an ordinary empty list (and warns before a
    // recording could end up in the volatile PSRAM pool).
    if (rec_empty_label_ != nullptr) {
        if (!rec_list_items_.empty()) {
            rec_empty_hint_kind_ = -1;
        } else {
            int kind = 0;
            const char* hint = "还没有录音\n点右下角的按钮开始";
            if (vr.SdRetrying()) {
                kind = 1;
                hint = "正在连接 TF 卡…";
            } else if (vr.SdMountFailedLowMem()) {
                kind = 2;
                hint = "TF卡识别失败\n当前为临时内存，重启会清空";
            }
            if (kind != rec_empty_hint_kind_) {
                rec_empty_hint_kind_ = kind;
                lv_label_set_text(rec_empty_label_, hint);
            }
        }
    }
}

void HomeUI::OnRecListScroll(lv_event_t* e) {
    HomeUI& self = GetInstance();
    self.UpdateRecorderListRowsLocked();
}

// Maps a screen point to the recording index under it (scroll-aware), or -1.
// Only the visible viewport counts, so the record button band below is never
// mistaken for a row.
int HomeUI::RecorderRowAt(int x, int y) const {
    if (rec_list_view_ == nullptr || rec_list_items_.empty()) {
        return -1;
    }
    if (x < 4 || x > 236) {
        return -1;
    }
    if (y < kRecListY || y >= kRecListY + kRecListViewH) {
        return -1;
    }
    const int scroll = lv_obj_get_scroll_y(rec_list_view_);
    const int content_y = (y - kRecListY) + scroll;
    if (content_y < 0) {
        return -1;
    }
    const int idx = content_y / kRecRowH;
    if (idx < 0 || idx >= static_cast<int>(rec_list_items_.size())) {
        return -1;
    }
    return idx;
}

// Repositions the pooled rows over the visible slice of the list. Called on
// every scroll event and whenever the snapshot changes.
void HomeUI::UpdateRecorderListRowsLocked() {
    if (rec_list_view_ == nullptr || rec_list_content_ == nullptr) {
        return;
    }
    const int n = static_cast<int>(rec_list_items_.size());
    const int scroll = lv_obj_get_scroll_y(rec_list_view_);
    const int first = scroll > 0 ? scroll / kRecRowH : 0;
    for (int k = 0; k < kRecPoolRows; ++k) {
        lv_obj_t* row = rec_row_[k];
        if (row == nullptr) {
            continue;
        }
        const int idx = first + k;
        if (idx < n) {
            const RecordingItem& it = rec_list_items_[idx];
            lv_obj_set_pos(row, 10, idx * kRecRowH);
            if (rec_row_name_[k] != nullptr) {
                lv_label_set_text(rec_row_name_[k], it.name.c_str());
            }
            if (rec_row_meta_[k] != nullptr) {
                lv_label_set_text(rec_row_meta_[k], RecClockText(it.duration_ms).c_str());
            }
            lv_obj_set_style_bg_color(
                row, lv_color_hex(idx == rec_row_pressed_ ? kRecCardHi : kRecCard), 0);
            RecSetHidden(row, false);
            rec_row_pool_idx_[k] = idx;
        } else {
            RecSetHidden(row, true);
            rec_row_pool_idx_[k] = -1;
        }
    }
}

void HomeUI::RefreshRecorderListLocked() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    int keep_scroll = 0;
    if (rec_list_view_ != nullptr) {
        keep_scroll = lv_obj_get_scroll_y(rec_list_view_);
    }
    rec_list_items_ = vr.Snapshot();
    UpdateRecorderStorageLocked();
    const int n = static_cast<int>(rec_list_items_.size());
    if (rec_list_content_ != nullptr && rec_list_view_ != nullptr) {
        const int content_h = n > 0 ? n * kRecRowH : 1;
        lv_obj_set_height(rec_list_content_, content_h);
        lv_obj_update_layout(rec_list_view_);
        const int max_scroll = content_h > kRecListViewH ? content_h - kRecListViewH : 0;
        const int target = std::clamp(keep_scroll, 0, max_scroll);
        lv_obj_scroll_to_y(rec_list_view_, target, LV_ANIM_OFF);
        UpdateRecorderListRowsLocked();
    }
    RecSetHidden(rec_empty_label_, n != 0);
    if (rec_count_label_ != nullptr) {
        char buf[64];
        if (n == 0) {
            buf[0] = '\0';
        } else if (n > 5) {
            snprintf(buf, sizeof(buf), "共 %d 条\n上下滑动查看全部", n);
        } else {
            snprintf(buf, sizeof(buf), "共 %d 条", n);
        }
        lv_label_set_text(rec_count_label_, buf);
    }
}

void HomeUI::RefreshRecorderDetailLocked() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    RecordingItem item;
    const bool ok = vr.GetItem(rec_detail_id_, &item);
    if (rec_detail_name_ != nullptr) {
        lv_label_set_text(rec_detail_name_, ok ? item.name.c_str() : "--");
    }
    if (rec_detail_meta_ != nullptr) {
        if (ok) {
            std::string meta = RecDateText(item.created_ts) + " · " + RecClockText(item.duration_ms);
            lv_label_set_text(rec_detail_meta_, meta.c_str());
        } else {
            lv_label_set_text(rec_detail_meta_, "");
        }
    }
    rec_detail_duration_ms_ = ok ? item.duration_ms : 0;
    DisarmRecorderDelete();
    UpdateRecorderDetailUi();
}

void HomeUI::UpdateRecorderDetailUi() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    if (rec_detail_id_.empty()) {
        return;
    }
    if (rec_delete_armed_ && (esp_timer_get_time() - rec_delete_arm_us_) > 3000 * 1000) {
        DisarmRecorderDelete();
    }
    const bool mine = vr.PlayingId() == rec_detail_id_;
    const bool playing = mine && vr.IsPlaying();
    const bool paused = playing && vr.IsPaused();
    uint32_t dur = mine ? vr.PlaybackDurationMs() : 0;
    if (dur == 0) {
        dur = rec_detail_duration_ms_;
    }
    uint32_t pos = mine ? vr.PlaybackPositionMs() : 0;
    if (pos > dur) {
        pos = dur;
    }
    if (rec_play_icon_ != nullptr) {
        lv_label_set_text(rec_play_icon_,
                          (playing && !paused) ? MATERIAL_SYMBOLS_PAUSE : MATERIAL_SYMBOLS_PLAY_ARROW);
    }
    if (rec_progress_fill_ != nullptr) {
        const int w = dur > 0 ? static_cast<int>((static_cast<uint64_t>(pos) * kRecDetailTrackW) / dur) : 0;
        lv_obj_set_width(rec_progress_fill_, w);
    }
    if (rec_pos_label_ != nullptr) {
        lv_label_set_text(rec_pos_label_, RecClockText(pos).c_str());
    }
    if (rec_dur_label_ != nullptr) {
        lv_label_set_text(rec_dur_label_, RecClockText(dur).c_str());
    }
}

void HomeUI::UpdateRecorderRecordingUi() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    if (!vr.IsRecording()) {
        if (active_page_ == Page::kRecorderRecording) {
            active_page_ = Page::kRecorderList;
            RefreshRecorderListLocked();
            if (rec_list_screen_ != nullptr) {
                lv_screen_load(rec_list_screen_);
            }
        }
        return;
    }
    const uint32_t elapsed = vr.RecordingElapsedMs();
    const uint32_t limit = vr.RecordingLimitMs();
    if (rec_elapsed_label_ != nullptr) {
        lv_label_set_text(rec_elapsed_label_, RecClockText(elapsed).c_str());
    }
    if (limit > 0 && elapsed >= limit) {
        FinishRecordingLocked();
        return;
    }
    uint8_t levels[kRecWaveBars];
    vr.GetRecordingLevels(levels, kRecWaveBars);
    for (int i = 0; i < kRecWaveBars; ++i) {
        if (rec_wave_bar_[i] == nullptr) {
            continue;
        }
        const int h = 4 + static_cast<int>(levels[i]) * (kRecWaveMaxH - 4) / 100;
        lv_obj_set_height(rec_wave_bar_[i], h);
        lv_obj_set_y(rec_wave_bar_[i], kRecWaveCenterY - h / 2);
    }
}

void HomeUI::UpdateRecorderNamingUi() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    const VoiceRecorder::NameState st = vr.NamingState();
    if (st == VoiceRecorder::NameState::kIdle) {
        return;
    }
    if (rec_name_disc_ != nullptr) {
        const bool pulsing = (st == VoiceRecorder::NameState::kListening ||
                              st == VoiceRecorder::NameState::kRecognizing);
        if (pulsing) {
            rec_name_pulse_ ^= 1;
            lv_obj_set_style_bg_color(rec_name_disc_,
                                      lv_color_hex(rec_name_pulse_ ? kRecCardHi : kRecCard), 0);
        } else {
            lv_obj_set_style_bg_color(rec_name_disc_, lv_color_hex(kRecCard), 0);
        }
    }
    if (st == rec_name_last_state_) {
        return;
    }
    rec_name_last_state_ = st;

    const char* status = "";
    const char* mid = "重说";
    const char* primary = "说完了";
    bool mid_visible = false;
    bool primary_visible = false;
    std::string result;
    switch (st) {
        case VoiceRecorder::NameState::kListening:
            status = "请说出录音名称";
            primary = "说完了";
            primary_visible = true;
            break;
        case VoiceRecorder::NameState::kRecognizing:
            status = "正在识别…";
            break;
        case VoiceRecorder::NameState::kResult:
            status = "识别结果";
            result = vr.NamingText();
            mid = "重说";
            mid_visible = true;
            primary = "确定";
            primary_visible = true;
            break;
        case VoiceRecorder::NameState::kFailed:
            status = "没听清，再说一次";
            mid = "重试";
            mid_visible = true;
            break;
        default:
            break;
    }
    if (rec_name_status_ != nullptr) {
        lv_label_set_text(rec_name_status_, status);
    }
    if (rec_name_result_ != nullptr) {
        lv_label_set_text(rec_name_result_, result.c_str());
    }
    if (rec_name_mid_label_ != nullptr) {
        lv_label_set_text(rec_name_mid_label_, mid);
    }
    if (rec_name_primary_label_ != nullptr) {
        lv_label_set_text(rec_name_primary_label_, primary);
    }
    RecSetHidden(rec_name_mid_btn_, !mid_visible);
    RecSetHidden(rec_name_primary_btn_, !primary_visible);
}
