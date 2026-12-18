#include "home_ui.h"

#include "display.h"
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

// Clock dial. The page is a watch face rather than a card: a ring of 60 dots at
// radius 98 (one per second), the elapsed seconds of the current minute filled
// in the app accent, and a 68px digits-only font for the time. The board fonts
// stop at 30px, which is why the previous version read as empty.
constexpr uint32_t kClockBgTop = 0xFBFCFE;
constexpr uint32_t kClockBgBottom = 0xE7EDF7;
constexpr uint32_t kClockInk = 0x0F172A;
constexpr uint32_t kClockDateColor = 0x64748B;
constexpr uint32_t kClockDotMinorColor = 0xADBACA;  // 59 minute/second marks
constexpr uint32_t kClockDotMajorColor = 0x7B8BA1;  // every fifth one
constexpr uint32_t kClockDotPassedColor = 0x8B5CF6; // same purple as the app
constexpr int kClockDialCx = 120;
constexpr int kClockDialCy = 116;
constexpr int kClockDialR = 98;
constexpr int kClockDotMinorPx = 3;
constexpr int kClockDotMajorPx = 5;
// Label centres relative to the screen centre (120,120). The time sits a little
// above the dial centre so the date line and the bottom of the ring balance.
constexpr int kClockTimeYOffset = -12;
constexpr int kClockDateYOffset = 32;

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
constexpr int64_t kAiTapWindowUs = 1200 * 1000;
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

// Launcher: peach-cream theme. Warm cream-to-peach wash background with deep
// warm-brown ink, and four candy tiles (pink / lavender / peach / mint) drawn
// as soft 3D blocks: vertical light->base gradient on the face plus a 5px
// deeper side showing at the bottom. Discs are warm white with a faint ring in
// the tile's own deep colour.
constexpr uint32_t kLauncherBgTop = 0xFFF6EA;
constexpr uint32_t kLauncherBgBottom = 0xFFD3B8;
constexpr uint32_t kLauncherInk = 0x432A20;
constexpr uint32_t kLauncherSubtle = 0xA0745C;
constexpr uint32_t kTileLabelColor = 0x4E3025;
constexpr uint32_t kAccentPink = 0xE25F22;   // heart glyph (peach-orange)
constexpr uint32_t kPinkSoft = 0xFFB792;     // heart badge fill
constexpr uint32_t kHintPink = 0xE7B392;
constexpr uint32_t kDiscFill = 0xFFF7F0;
// tile base / face-top highlight / bottom side
constexpr uint32_t kTilePink = 0xFFB2CE;
constexpr uint32_t kTilePinkLight = 0xFFD3E3;
constexpr uint32_t kTilePinkDeep = 0xF58CB3;
constexpr uint32_t kTilePinkIcon = 0xE1367A;
constexpr uint32_t kTileLavender = 0xC8B2FF;
constexpr uint32_t kTileLavenderLight = 0xE0D3FF;
constexpr uint32_t kTileLavenderDeep = 0xAE93F5;
constexpr uint32_t kTileLavenderIcon = 0x6949D6;
constexpr uint32_t kTilePeach = 0xFFBE95;
constexpr uint32_t kTilePeachLight = 0xFFDCC0;
constexpr uint32_t kTilePeachDeep = 0xF29E6F;
constexpr uint32_t kTilePeachIcon = 0xE25F22;
constexpr uint32_t kTileMint = 0x9FE3D2;
constexpr uint32_t kTileMintLight = 0xC7F2E8;
constexpr uint32_t kTileMintDeep = 0x7CD3BE;
constexpr uint32_t kTileMintIcon = 0x0E987C;
// 5th tile (Album): sea-salt blue, distinct from the four candy tiles.
constexpr uint32_t kTileSky = 0xA9D9F7;
constexpr uint32_t kTileSkyLight = 0xD3ECFD;
constexpr uint32_t kTileSkyDeep = 0x7FC0EA;
constexpr uint32_t kTileSkyIcon = 0x1B7FBF;
// 6th tile (Recorder): coral red, matches the record button accent.
constexpr uint32_t kTileCoral = 0xFFB0B0;
constexpr uint32_t kTileCoralLight = 0xFFD6D0;
constexpr uint32_t kTileCoralDeep = 0xF2838F;
constexpr uint32_t kTileCoralIcon = 0xD93B46;
constexpr int kTileSidePx = 5; // visible "thickness" at the tile bottom

// Voice recorder app: dark "phone recorder" palette, red record accent.
constexpr uint32_t kRecBg = 0x11151B;
constexpr uint32_t kRecCard = 0x1B222C;
constexpr uint32_t kRecCardHi = 0x2A3442;
constexpr uint32_t kRecLine = 0x2C3746;
constexpr uint32_t kRecText = 0xF2F6FB;
constexpr uint32_t kRecMuted = 0x8FA0B2;
constexpr uint32_t kRecAccent = 0xFF5D5D;
constexpr uint32_t kRecAccentDeep = 0xD93B46;
constexpr uint32_t kRecDangerBg = 0x3A2026;
constexpr uint32_t kRecDangerText = 0xFF9B9B;
constexpr uint32_t kRecHint = 0x3B4655;
constexpr int kRecDetailTrackW = 200;
constexpr int kRecRowH = 26;
constexpr int kRecListY = 42;
constexpr int kRecWaveBaseY = 142;
constexpr int kRecWaveMaxH = 40;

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
// Extra scroll room under the last launcher row so the 5th tile clears the
// bottom edge when the grid is scrolled down.
constexpr int kLauncherGridPadBottom = 12;

// Launcher micro-interactions. Everything here only invalidates tile-sized
// regions (<= 98x88 each), so it stays smooth well above 30 fps on SPI 60MHz.
// Set kEnableUiAnim to false to fall back to a fully static launcher.
constexpr bool kEnableUiAnim = true;
constexpr int kPressDownMs = 70;      // face flatten time on touch-down
constexpr int kPressUpMs = 130;       // bounce back on release / cancel
constexpr int kPressCancelMs = 90;    // faster restore when the finger slides off
constexpr lv_opa_t kPressDarken = 26; // ~10% darker face while held
constexpr int kEnterMs = 90;          // per-tile entrance duration
// Deliberately sequential (stagger ~= duration): two tiles animating at once
// measured 23ms/frame on hardware, one tile is ~13ms. Same total duration,
// roughly double the frame rate.
constexpr int kEnterStaggerMs = 88;
constexpr int kEnterOffsetY = 10;     // tile starts this many px lower
constexpr int kOpenDelayMs = 110;     // bounce time before the app opens
constexpr int kLauncherCancelSlopPx = 10; // moving farther than this cancels the press
constexpr int kHintBreathMs = 800;    // one direction of the hint pulse
constexpr lv_opa_t kHintOpaLow = 100; // ~40%
constexpr lv_opa_t kHintOpaHigh = 178; // ~70%
constexpr int kLauncherViewY = 57;
constexpr int kLauncherViewH = 183;
constexpr int kLauncherTileW = 98;
constexpr int kLauncherTileH = 78;
constexpr int kLauncherGap = 10;
constexpr int kLauncherColX[2] = {16, 126};
constexpr int kLauncherDiscSize = 42;
constexpr int kTileFaceH = kLauncherTileH - kTileSidePx;

// Weekday / month names shared by the clock face and the launcher header.
const char* const kWeekdays[7] = {"SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"};
const char* const kMonths[12] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                 "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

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
constexpr int kWaterCanvasSize = 160;
constexpr int kWaterCanvasY = 56;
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
    kActOpenPomo,
    kActOpenWater,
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

// One launcher tile: a candy-style block. The tile itself is painted in the
// deep colour; a child "face" (5px shorter) carries the light->base vertical
// gradient so the bottom 5px read as the block's side. The icon disc is warm
// white with a faint ring, and the label sits over the face near the bottom.
// Tiles have no click callback on purpose: activation goes through the global
// coordinate router so a scroll drag never opens the app under the finger
// (see HandleGlobalRelease).
lv_obj_t* CreateTile(lv_obj_t* parent, LauncherTileParts* parts, const char* icon,
                     uint32_t tile_color, uint32_t tile_light, uint32_t tile_deep,
                     uint32_t accent_color, const char* title,
                     const lv_font_t* label_font, const lv_font_t* icon_font) {
    lv_obj_t* tile = lv_obj_create(parent);
    lv_obj_set_size(tile, kLauncherTileW, kLauncherTileH);
    lv_obj_set_style_radius(tile, 22, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(tile_deep), 0);
    lv_obj_set_style_bg_opa(tile, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(tile, 0, 0);
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_outline_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, 0, 0);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(tile, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);

    // Face: light at the top, base colour at the bottom, leaving the deep
    // bottom strip (kTileSidePx) uncovered.
    lv_obj_t* face = lv_obj_create(tile);
    lv_obj_set_size(face, kLauncherTileW, kLauncherTileH - kTileSidePx);
    lv_obj_set_pos(face, 0, 0);
    lv_obj_set_style_radius(face, 22, 0);
    lv_obj_set_style_bg_color(face, lv_color_hex(tile_light), 0);
    lv_obj_set_style_bg_grad_color(face, lv_color_hex(tile_color), 0);
    lv_obj_set_style_bg_grad_dir(face, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(face, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(face, 0, 0);
    lv_obj_set_style_shadow_width(face, 0, 0);
    lv_obj_set_style_outline_width(face, 0, 0);
    lv_obj_set_style_pad_all(face, 0, 0);
    lv_obj_remove_flag(face, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(face, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* disc = lv_obj_create(face);
    lv_obj_set_size(disc, kLauncherDiscSize, kLauncherDiscSize);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(disc, lv_color_hex(kDiscFill), 0);
    lv_obj_set_style_bg_opa(disc, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(disc, 2, 0);
    lv_obj_set_style_border_color(disc, lv_color_hex(tile_deep), 0);
    lv_obj_set_style_border_opa(disc, LV_OPA_50, 0);
    lv_obj_set_style_shadow_width(disc, 0, 0);
    lv_obj_set_style_outline_width(disc, 0, 0);
    lv_obj_set_style_pad_all(disc, 0, 0);
    lv_obj_align(disc, LV_ALIGN_TOP_MID, 0, 7);
    lv_obj_remove_flag(disc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(disc, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* icon_label = lv_label_create(disc);
    lv_label_set_text(icon_label, icon);
    lv_obj_set_style_text_font(icon_label, icon_font, 0);
    lv_obj_set_style_text_color(icon_label, lv_color_hex(accent_color), 0);
    lv_obj_center(icon_label);
    lv_obj_remove_flag(icon_label, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* title_label = lv_label_create(face);
    lv_label_set_text(title_label, title);
    lv_obj_set_style_text_font(title_label, label_font, 0);
    lv_obj_set_style_text_color(title_label, lv_color_hex(kTileLabelColor), 0);
    // Anchored to the face's bottom so it sinks with the face when pressed.
    lv_obj_align(title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
    lv_obj_remove_flag(title_label, LV_OBJ_FLAG_CLICKABLE);

    if (parts != nullptr) {
        parts->tile = tile;
        parts->face = face;
        parts->disc = disc;
        parts->icon_label = icon_label;
        parts->title_label = title_label;
        parts->light_color = tile_light;
        parts->base_color = tile_color;
    }
    return tile;
}

// A solid rounded bar, used to draw the +/- glyphs of a stepper button.
//
// These are shapes rather than text on purpose: pomo_ui_12 is a hand-subset
// font whose character list contains '+' (U+002B) but not '-' (U+002D), so a
// label holding "-" renders as nothing at all -- an invisible button. Drawing
// the glyph keeps the two buttons symmetric and immune to the font subset.
lv_obj_t* CreateBar(lv_obj_t* parent, int w, int h, int y_ofs) {
    lv_obj_t* bar = lv_obj_create(parent);
    lv_obj_set_size(bar, w, h);
    lv_obj_set_style_radius(bar, (h < w ? h : w) / 2, 0);
    lv_obj_set_style_bg_color(bar, lv_color_hex(kTextColor), 0);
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

// ======================= Clock face =======================
// The old clock page was a hollow circle with a 30px time in the middle, which
// on a 240px panel left ~80% of the dial empty. It is redrawn as a watch dial:
//
//   * a ring of 60 dots (one per second, every fifth one larger) at r=98
//   * the elapsed seconds of the current minute are filled in the app accent,
//     so the dial visibly fills once a minute -- that is the only animation
//   * the time is rendered with a dedicated 68px digits-only font; the board
//     fonts top out at 30px, which is what made the page look empty
//   * weekday + day + month sit under the time like a watch date window
//
// The dots are 60 tiny LVGL objects rather than one canvas because only two of
// them change per second: a canvas would have to be repainted as a whole (and
// a 240x240 RGB565 canvas does not even fit the internal RAM budget).
void HomeUI::BuildClock() {
    clock_screen_ = CreateScreen();
    lv_obj_set_style_text_font(clock_screen_, &font_noto_sans_basic_20_4, 0);
    // Very shallow vertical wash: it lifts the dial off the background without
    // costing anything per second (the gradient is only painted on full redraw).
    lv_obj_set_style_bg_color(clock_screen_, lv_color_hex(kClockBgTop), 0);
    lv_obj_set_style_bg_grad_color(clock_screen_, lv_color_hex(kClockBgBottom), 0);
    lv_obj_set_style_bg_grad_dir(clock_screen_, LV_GRAD_DIR_VER, 0);

    for (int i = 0; i < kClockDotCount; ++i) {
        const bool major = (i % 5) == 0;
        const int size = major ? kClockDotMajorPx : kClockDotMinorPx;
        const float ang = (-90.0f + 6.0f * i) * 3.14159265f / 180.0f;
        const int x = kClockDialCx + lroundf(kClockDialR * cosf(ang)) - size / 2;
        const int y = kClockDialCy + lroundf(kClockDialR * sinf(ang)) - size / 2;

        lv_obj_t* dot = lv_obj_create(clock_screen_);
        lv_obj_set_size(dot, size, size);
        lv_obj_set_pos(dot, x, y);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(
            dot, lv_color_hex(major ? kClockDotMajorColor : kClockDotMinorColor), 0);
        lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(dot, 0, 0);
        lv_obj_set_style_pad_all(dot, 0, 0);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(dot, LV_OBJ_FLAG_SCROLLABLE);
        clock_dots_[i] = dot;
    }

    clock_time_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_time_, "--:--");
    lv_obj_set_style_text_font(clock_time_, &clock_digits_68, 0);
    lv_obj_set_style_text_color(clock_time_, lv_color_hex(kClockInk), 0);
    lv_obj_align(clock_time_, LV_ALIGN_CENTER, 0, kClockTimeYOffset);

    clock_date_ = lv_label_create(clock_screen_);
    lv_label_set_text(clock_date_, "--- -- ---");
    lv_obj_set_style_text_font(clock_date_, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(clock_date_, lv_color_hex(kClockDateColor), 0);
    lv_obj_set_style_text_letter_space(clock_date_, 2, 0);
    lv_obj_align(clock_date_, LV_ALIGN_CENTER, 0, kClockDateYOffset);

    AddSwipeUpLayer(clock_screen_, kHintColorLight);
}

void HomeUI::Build() {
    // Built after assets are applied, so the display fonts are stable.
    const lv_font_t* label_font = &lv_font_montserrat_14;
    const lv_font_t* tile_icon_font = &font_material_symbols_30_4;

    // The xiaozhi chat UI was built on the currently active screen.
    ai_screen_ = lv_screen_active();
    if (ai_screen_ == nullptr) {
        return;
    }
    AddSwipeUpLayer(ai_screen_);

    // ---- Level 1: launcher ----
    launcher_screen_ = CreateScreen();
    lv_obj_set_style_text_font(launcher_screen_, &font_noto_sans_basic_20_4, 0);
    lv_obj_set_style_bg_color(launcher_screen_, lv_color_hex(kLauncherBgTop), 0);
    lv_obj_set_style_bg_grad_color(launcher_screen_, lv_color_hex(kLauncherBgBottom), 0);
    lv_obj_set_style_bg_grad_dir(launcher_screen_, LV_GRAD_DIR_VER, 0);

    // Header: live time + date instead of a static title.
    launcher_time_ = lv_label_create(launcher_screen_);
    lv_label_set_text(launcher_time_, "--:--");
    lv_obj_set_style_text_font(launcher_time_, &font_launcher_time_32, 0);
    lv_obj_set_style_text_color(launcher_time_, lv_color_hex(kLauncherInk), 0);
    lv_obj_set_pos(launcher_time_, 18, 7);

    launcher_date_ = lv_label_create(launcher_screen_);
    lv_label_set_text(launcher_date_, "--- \xc2\xb7 --- --");
    lv_obj_set_style_text_font(launcher_date_, label_font, 0);
    lv_obj_set_style_text_color(launcher_date_, lv_color_hex(kLauncherSubtle), 0);
    lv_obj_set_style_text_letter_space(launcher_date_, 1, 0);
    lv_obj_set_pos(launcher_date_, 18, 34);

    // Small heart badge in the top-right corner.
    lv_obj_t* heart = lv_obj_create(launcher_screen_);
    lv_obj_set_size(heart, 27, 27);
    lv_obj_set_style_radius(heart, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(heart, lv_color_hex(kPinkSoft), 0);
    lv_obj_set_style_bg_opa(heart, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(heart, 0, 0);
    lv_obj_set_style_shadow_width(heart, 0, 0);
    lv_obj_set_style_pad_all(heart, 0, 0);
    lv_obj_align(heart, LV_ALIGN_TOP_RIGHT, -16, 10);
    lv_obj_remove_flag(heart, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(heart, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* heart_icon = lv_label_create(heart);
    lv_label_set_text(heart_icon, MATERIAL_SYMBOLS_FAVORITE);
    lv_obj_set_style_text_font(heart_icon, &font_material_symbols_20_4, 0);
    lv_obj_set_style_text_color(heart_icon, lv_color_hex(kAccentPink), 0);
    lv_obj_center(heart_icon);
    lv_obj_remove_flag(heart_icon, LV_OBJ_FLAG_CLICKABLE);

    // Tile grid viewport. The 2x2 grid fits without scrolling today; vertical
    // scrolling stays enabled so more apps can simply append to the next row.
    launcher_view_ = lv_obj_create(launcher_screen_);
    lv_obj_set_size(launcher_view_, 240, kLauncherViewH);
    lv_obj_set_pos(launcher_view_, 0, kLauncherViewY);
    lv_obj_set_style_bg_opa(launcher_view_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(launcher_view_, 0, 0);
    lv_obj_set_style_shadow_width(launcher_view_, 0, 0);
    lv_obj_set_style_outline_width(launcher_view_, 0, 0);
    lv_obj_set_style_pad_all(launcher_view_, 0, 0);
    lv_obj_set_style_radius(launcher_view_, 0, 0);
    lv_obj_set_style_pad_bottom(launcher_view_, kLauncherGridPadBottom, 0);
    lv_obj_set_scroll_dir(launcher_view_, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(launcher_view_, LV_SCROLLBAR_MODE_OFF);

    const int row1 = 0;
    const int row2 = kLauncherTileH + kLauncherGap;
    const int row3 = 2 * (kLauncherTileH + kLauncherGap);

    // Tile order matches LauncherTileParts indices: 0 Assistant, 1 Clock,
    // 2 Focus, 3 Water, 4 Album. Positions are also recorded for the entrance
    // animation. The third row scrolls into view inside the viewport.
    const int tile_x[6] = {kLauncherColX[0], kLauncherColX[1], kLauncherColX[0],
                           kLauncherColX[1], kLauncherColX[0], kLauncherColX[1]};
    const int tile_y[6] = {row1, row1, row2, row2, row3, row3};
    for (int i = 0; i < kLauncherTileCount; ++i) {
        launcher_tiles_[i].base_x = tile_x[i];
        launcher_tiles_[i].base_y = tile_y[i];
    }

    lv_obj_t* ai_tile = CreateTile(launcher_view_, &launcher_tiles_[0],
                                   MATERIAL_SYMBOLS_CHAT_BUBBLE, kTilePink,
                                   kTilePinkLight, kTilePinkDeep, kTilePinkIcon,
                                   "Assistant", label_font, tile_icon_font);
    lv_obj_set_pos(ai_tile, kLauncherColX[0], row1);
    RegisterHotspot(ai_tile, kActOpenAi, Page::kLauncher, 0, 4, 4);

    lv_obj_t* clock_tile = CreateTile(launcher_view_, &launcher_tiles_[1],
                                      MATERIAL_SYMBOLS_SCHEDULE, kTileLavender,
                                      kTileLavenderLight, kTileLavenderDeep,
                                      kTileLavenderIcon, "Clock", label_font,
                                      tile_icon_font);
    lv_obj_set_pos(clock_tile, kLauncherColX[1], row1);
    RegisterHotspot(clock_tile, kActOpenClock, Page::kLauncher, 0, 4, 4);

    lv_obj_t* pomo_tile = CreateTile(launcher_view_, &launcher_tiles_[2],
                                     MATERIAL_SYMBOLS_ALARM, kTilePeach,
                                     kTilePeachLight, kTilePeachDeep, kTilePeachIcon,
                                     "Focus", label_font, tile_icon_font);
    lv_obj_set_pos(pomo_tile, kLauncherColX[0], row2);
    RegisterHotspot(pomo_tile, kActOpenPomo, Page::kLauncher, 0, 4, 4);

    lv_obj_t* water_tile = CreateTile(launcher_view_, &launcher_tiles_[3],
                                      MATERIAL_SYMBOLS_ARROW_DOWNWARD, kTileMint,
                                      kTileMintLight, kTileMintDeep, kTileMintIcon,
                                      "Water", label_font, tile_icon_font);
    lv_obj_set_pos(water_tile, kLauncherColX[1], row2);
    RegisterHotspot(water_tile, kActOpenWater, Page::kLauncher, 0, 4, 4);

    lv_obj_t* album_tile = CreateTile(launcher_view_, &launcher_tiles_[4],
                                      MATERIAL_SYMBOLS_IMAGE, kTileSky, kTileSkyLight,
                                      kTileSkyDeep, kTileSkyIcon, "Album", label_font,
                                      tile_icon_font);
    lv_obj_set_pos(album_tile, kLauncherColX[0], row3);
    RegisterHotspot(album_tile, kActOpenAlbum, Page::kLauncher, 0, 4, 4);

    lv_obj_t* rec_tile = CreateTile(launcher_view_, &launcher_tiles_[5],
                                    MATERIAL_SYMBOLS_MIC, kTileCoral, kTileCoralLight,
                                    kTileCoralDeep, kTileCoralIcon, "Recorder",
                                    label_font, tile_icon_font);
    lv_obj_set_pos(rec_tile, kLauncherColX[1], row3);
    RegisterHotspot(rec_tile, kActOpenRecorder, Page::kLauncher, 0, 4, 4);

    // Pink hint bar to match the new theme; kept for the breathing animation.
    launcher_hint_ = AddSwipeUpLayer(launcher_screen_, kHintPink);

    // ---- Level 2: clock ----
    BuildClock();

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

void HomeUI::SetWakeCallback(std::function<void()> cb) {
    on_wake_ = std::move(cb);
}

// Remember where the launcher list was scrolled to before leaving for an app,
// so coming back restores that position instead of jumping to the top.
void HomeUI::RememberLauncherScroll() {
    if (active_page_ == Page::kLauncher && launcher_view_ != nullptr) {
        launcher_saved_scroll_ = lv_obj_get_scroll_y(launcher_view_);
    }
}

void HomeUI::SetLauncherScroll(int offset) {
    if (launcher_view_ == nullptr) {
        return;
    }
    lv_obj_scroll_to_y(launcher_view_, offset, LV_ANIM_OFF);
}

void HomeUI::ShowLauncherLocked() {
    LeaveAlbumIfNeededLocked();
    LeaveRecorderIfNeededLocked();
    const bool from_app = (active_page_ != Page::kLauncher);
    active_page_ = Page::kLauncher;
    water_visible_ = false;
    StopAlbumChipTimer();
    if (launcher_screen_ != nullptr) {
        // Park the tiles at their entrance start state BEFORE loading the
        // screen: the invalidation then merges into the full-screen redraw
        // that lv_screen_load() causes anyway, instead of costing an extra
        // four-tile repaint on the first animation frame.
        PrepareLauncherTilesHidden();
        lv_screen_load(launcher_screen_);
        if (from_app) {
            SetLauncherScroll(launcher_saved_scroll_);
        }
        UpdateLauncherClock();
        StartLauncherEntrance();
    }
}

// ---- Launcher micro-interactions -------------------------------------------
//
// Press: the tile face flattens from kTileFaceH to the full tile height (the
// 5px deep bottom strip is covered) so the block reads as a pressed key, and
// the face colours darken slightly. Release animates the face back; a valid
// tap waits kOpenDelayMs so the bounce is visible before the page switches.
// Entrance: tiles start kEnterOffsetY lower with zero opacity and fade/slide
// in one after another (kEnterStaggerMs apart). Hint: the swipe-up bar slowly
// breathes between 70% and 40% opacity. Every animated region is one tile or
// the 56x4 hint bar, so the SPI bus stays far from saturated.

namespace {

void SetLauncherTileOpacity(const LauncherTileParts& p, lv_opa_t opa) {
    lv_obj_set_style_bg_opa(p.tile, opa, 0);
    lv_obj_set_style_bg_opa(p.face, opa, 0);
    lv_obj_set_style_bg_opa(p.disc, opa, 0);
    lv_obj_set_style_border_opa(p.disc, static_cast<lv_opa_t>((opa * LV_OPA_50) / 255), 0);
    lv_obj_set_style_text_opa(p.icon_label, opa, 0);
    lv_obj_set_style_text_opa(p.title_label, opa, 0);
}

}  // namespace

int HomeUI::TileIndexForAction(int action) const {
    switch (action) {
        case kActOpenAi:
            return 0;
        case kActOpenClock:
            return 1;
        case kActOpenPomo:
            return 2;
        case kActOpenWater:
            return 3;
        case kActOpenAlbum:
            return 4;
        default:
            return -1;
    }
}

int HomeUI::LauncherTileIndexFromVar(void* var) {
    HomeUI& self = GetInstance();
    for (int i = 0; i < kLauncherTileCount; ++i) {
        if (var == static_cast<void*>(&self.launcher_tiles_[i])) {
            return i;
        }
    }
    return -1;
}

void HomeUI::OnLauncherPressAnim(void* var, int32_t value) {
    const int idx = LauncherTileIndexFromVar(var);
    if (idx < 0) return;
    LauncherTileParts& p = GetInstance().launcher_tiles_[idx];
    if (p.face == nullptr) return;
    lv_obj_set_height(p.face, value);
    // LVGL does not re-run child alignment on a parent resize, so re-anchor
    // the label by hand: it rides the face down and back up.
    lv_obj_align(p.title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
}

void HomeUI::OnLauncherEnterAnim(void* var, int32_t value) {
    const int idx = LauncherTileIndexFromVar(var);
    if (idx < 0) return;
    LauncherTileParts& p = GetInstance().launcher_tiles_[idx];
    if (p.tile == nullptr) return;
    const int v = std::clamp(static_cast<int>(value), 0, 100);
    lv_obj_set_y(p.tile, p.base_y + (kEnterOffsetY * (100 - v) + 50) / 100);
    SetLauncherTileOpacity(p, static_cast<lv_opa_t>((v * 255 + 50) / 100));
}

void HomeUI::OnLauncherHintAnim(void* var, int32_t value) {
    lv_obj_t* hint = static_cast<lv_obj_t*>(var);
    if (hint == nullptr) return;
    lv_obj_set_style_bg_opa(hint, static_cast<lv_opa_t>(value), 0);
}

void HomeUI::OnLauncherOpenTimer(lv_timer_t* timer) {
    (void)timer;
    HomeUI& self = GetInstance();
    self.launcher_open_timer_ = nullptr;
    const int action = self.launcher_pending_action_;
    const int data = self.launcher_pending_data_;
    self.DispatchHotspot(action, data);
}

void HomeUI::FinishLauncherEntrance() {
    for (int i = 0; i < kLauncherTileCount; ++i) {
        LauncherTileParts& p = launcher_tiles_[i];
        if (p.tile == nullptr) continue;
        lv_anim_delete(&p, OnLauncherEnterAnim);
        lv_anim_delete(&p, OnLauncherPressAnim);
        lv_obj_set_pos(p.tile, p.base_x, p.base_y);
        lv_obj_set_height(p.face, kTileFaceH);
        lv_obj_align(p.title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
        lv_obj_set_style_bg_color(p.face, lv_color_hex(p.light_color), 0);
        lv_obj_set_style_bg_grad_color(p.face, lv_color_hex(p.base_color), 0);
        SetLauncherTileOpacity(p, LV_OPA_COVER);
    }
    launcher_pressed_tile_ = -1;
    launcher_tiles_hidden_ = false;
}

// Puts every tile back into the entrance start state (parked kEnterOffsetY
// lower and fully transparent) without animations. Safe to call at any time;
// it is a no-op when there is nothing to animate.
void HomeUI::PrepareLauncherTilesHidden() {
    if (!kEnableUiAnim) return;
    for (int i = 0; i < kLauncherTileCount; ++i) {
        LauncherTileParts& p = launcher_tiles_[i];
        if (p.tile == nullptr) continue;
        lv_anim_delete(&p, OnLauncherEnterAnim);
        lv_anim_delete(&p, OnLauncherPressAnim);
        lv_obj_set_height(p.face, kTileFaceH);
        lv_obj_align(p.title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
        lv_obj_set_style_bg_color(p.face, lv_color_hex(p.light_color), 0);
        lv_obj_set_style_bg_grad_color(p.face, lv_color_hex(p.base_color), 0);
        lv_obj_set_pos(p.tile, p.base_x, p.base_y + kEnterOffsetY);
        SetLauncherTileOpacity(p, LV_OPA_TRANSP);
    }
    launcher_pressed_tile_ = -1;
    launcher_tiles_hidden_ = true;
}

void HomeUI::StartLauncherEntrance() {
    if (launcher_open_timer_ != nullptr) {
        lv_timer_delete(launcher_open_timer_);
        launcher_open_timer_ = nullptr;
    }
    StopLauncherHintBreathing();
    if (!kEnableUiAnim) {
        FinishLauncherEntrance();
        return;
    }
    if (!launcher_tiles_hidden_) {
        PrepareLauncherTilesHidden();
    }
    for (int i = 0; i < kLauncherTileCount; ++i) {
        LauncherTileParts& p = launcher_tiles_[i];
        if (p.tile == nullptr) continue;
        lv_anim_delete(&p, OnLauncherEnterAnim);
        lv_anim_delete(&p, OnLauncherPressAnim);
        // No early-apply: a delayed tile must not touch (and invalidate) its
        // region until its own turn comes, otherwise all four repaint at once.
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, &p);
        lv_anim_set_exec_cb(&a, OnLauncherEnterAnim);
        lv_anim_set_values(&a, 0, 100);
        lv_anim_set_duration(&a, kEnterMs);
        lv_anim_set_delay(&a, static_cast<uint32_t>(i) * kEnterStaggerMs);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
    StartLauncherHintBreathing();
}

void HomeUI::StartLauncherHintBreathing() {
    if (!kEnableUiAnim || launcher_hint_ == nullptr) return;
    lv_anim_delete(launcher_hint_, OnLauncherHintAnim);
    lv_obj_set_style_bg_opa(launcher_hint_, kHintOpaHigh, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, launcher_hint_);
    lv_anim_set_exec_cb(&a, OnLauncherHintAnim);
    lv_anim_set_values(&a, kHintOpaHigh, kHintOpaLow);
    lv_anim_set_duration(&a, kHintBreathMs);
    lv_anim_set_reverse_duration(&a, kHintBreathMs);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

void HomeUI::StopLauncherHintBreathing() {
    if (launcher_hint_ == nullptr) return;
    lv_anim_delete(launcher_hint_, OnLauncherHintAnim);
    lv_obj_set_style_bg_opa(launcher_hint_, LV_OPA_70, 0);
}

void HomeUI::SetLauncherTilePressed(int index, bool pressed, int duration_ms) {
    if (index < 0 || index >= kLauncherTileCount) return;
    LauncherTileParts& p = launcher_tiles_[index];
    if (p.face == nullptr) return;

    lv_anim_delete(&p, OnLauncherPressAnim);
    if (pressed) {
        if (!kEnableUiAnim) {
            lv_obj_set_height(p.face, kLauncherTileH);
            lv_obj_align(p.title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
            return;
        }
        lv_obj_set_style_bg_color(p.face, lv_color_darken(lv_color_hex(p.light_color), kPressDarken), 0);
        lv_obj_set_style_bg_grad_color(p.face, lv_color_darken(lv_color_hex(p.base_color), kPressDarken), 0);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, &p);
        lv_anim_set_exec_cb(&a, OnLauncherPressAnim);
        lv_anim_set_values(&a, lv_obj_get_height(p.face), kLauncherTileH);
        lv_anim_set_duration(&a, kPressDownMs);
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
        return;
    }

    // Released or cancelled: colours snap back, geometry eases home.
    lv_obj_set_style_bg_color(p.face, lv_color_hex(p.light_color), 0);
    lv_obj_set_style_bg_grad_color(p.face, lv_color_hex(p.base_color), 0);
    if (!kEnableUiAnim || duration_ms <= 0) {
        lv_obj_set_height(p.face, kTileFaceH);
        lv_obj_align(p.title_label, LV_ALIGN_BOTTOM_MID, 0, -5);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &p);
    lv_anim_set_exec_cb(&a, OnLauncherPressAnim);
    lv_anim_set_values(&a, lv_obj_get_height(p.face), kTileFaceH);
    lv_anim_set_duration(&a, duration_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

// Refreshes the launcher header time/date. Called while the launcher is
// visible (and once when it is shown), never while hidden, so hidden screens
// do not trigger invalidations. The minute/day caches keep the one-second tick
// from touching the labels unless the displayed text actually changes.
void HomeUI::UpdateLauncherClock() {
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
        const int mo = (tm_now.tm_mon >= 0 && tm_now.tm_mon < 12) ? tm_now.tm_mon : 0;
        char date_buf[24];
        snprintf(date_buf, sizeof(date_buf), "%s \xc2\xb7 %s %02d", kWeekdays[wd],
                 kMonths[mo], tm_now.tm_mday);
        lv_label_set_text(launcher_date_, date_buf);
    }
}

void HomeUI::ShowAiLocked() {
    LeaveAlbumIfNeededLocked();
    RememberLauncherScroll();
    active_page_ = Page::kAi;
    // Entering the pet screen starts a fresh tap combo and drag state.
    ai_tap_count_ = 0;
    ai_last_tap_us_ = 0;
    ai_dragging_ = false;
    if (ai_screen_ != nullptr) {
        lv_screen_load(ai_screen_);
    }
}

void HomeUI::ShowClockLocked() {
    LeaveAlbumIfNeededLocked();
    RememberLauncherScroll();
    active_page_ = Page::kClock;
    if (clock_screen_ != nullptr) {
        // Force the whole dot ring to be repainted: the second cache is dropped
        // while another page is visible.
        clock_last_sec_ = -1;
        lv_screen_load(clock_screen_);
        UpdateClock();
    }
}

void HomeUI::UpdateClock() {
    if (clock_time_ == nullptr) {
        return;
    }
    if (active_page_ == Page::kLauncher) {
        UpdateLauncherClock();
    }
    time_t now = time(nullptr);
    struct tm tm_now;
    localtime_r(&now, &tm_now);

    char time_buf[8];
    snprintf(time_buf, sizeof(time_buf), "%02d:%02d", tm_now.tm_hour, tm_now.tm_min);
    lv_label_set_text(clock_time_, time_buf);

    if (clock_date_ != nullptr) {
        // Fixed English tables instead of strftime("%a %b"): the C locale would
        // give "Fri Dec" and any other locale would fall outside the glyph set
        // of montserrat_14 (the same trap that made the pomodoro "-" invisible).
        const int wd = (tm_now.tm_wday >= 0 && tm_now.tm_wday < 7) ? tm_now.tm_wday : 0;
        const int mo = (tm_now.tm_mon >= 0 && tm_now.tm_mon < 12) ? tm_now.tm_mon : 0;
        char date_buf[24];
        snprintf(date_buf, sizeof(date_buf), "%s %02d %s", kWeekdays[wd],
                 tm_now.tm_mday, kMonths[mo]);
        lv_label_set_text(clock_date_, date_buf);
    }

    // The dot ring only needs touching while the face is on screen. Leaving the
    // page resets the cached second, so coming back repaints the whole ring.
    if (active_page_ != Page::kClock) {
        clock_last_sec_ = -1;
        return;
    }
    if (tm_now.tm_sec != clock_last_sec_) {
        UpdateClockDots(tm_now.tm_sec);
    }
}

// Repaints the second marks. A full repaint happens once per minute (and when
// the face is shown); between those, one or two dots change, so a second costs
// two tiny invalidated areas instead of a 240x240 redraw.
void HomeUI::UpdateClockDots(int sec) {
    if (clock_dots_[0] == nullptr) {
        return;
    }
    const bool full = (clock_last_sec_ < 0) || (sec < clock_last_sec_);

    auto paint = [this](int index, bool passed) {
        lv_obj_t* dot = clock_dots_[index];
        if (dot == nullptr) {
            return;
        }
        const bool major = (index % 5) == 0;
        const uint32_t color = passed
                                   ? kClockDotPassedColor
                                   : (major ? kClockDotMajorColor : kClockDotMinorColor);
        lv_obj_set_style_bg_color(dot, lv_color_hex(color), 0);
    };

    if (full) {
        for (int i = 0; i < kClockDotCount; ++i) {
            paint(i, i <= sec);
        }
    } else {
        for (int i = clock_last_sec_ + 1; i <= sec && i < kClockDotCount; ++i) {
            paint(i, true);
        }
    }
    clock_last_sec_ = sec;
}

void HomeUI::SetReturnHomeCallback(std::function<void()> cb) {
    on_return_home_ = std::move(cb);
}

void HomeUI::ReturnHomeFromGesture() {
    if (on_return_home_) {
        on_return_home_();
    }
    ShowLauncherLocked();
}

// Back one level, the way a hardware back key would pop the stack:
// settings -> pomodoro -> launcher. Leaving the settings page saves the
// edited durations, matching what the "完成" button does -- otherwise a
// gesture-back would silently discard the changes.
void HomeUI::GoBackFromGesture() {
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
    if (active_page_ == Page::kWater) {
        StirWater(x, y);
    } else if (active_page_ == Page::kLauncher && launcher_view_ != nullptr) {
        // Settle any entrance animation first so tile coordinates are at rest.
        FinishLauncherEntrance();
        // A pending open from the previous tap is superseded by this press.
        if (launcher_open_timer_ != nullptr) {
            lv_timer_delete(launcher_open_timer_);
            launcher_open_timer_ = nullptr;
        }
        // LVGL scrolls the list itself; remember where it started so a release
        // that scrolled can be told apart from a tap on a card.
        launcher_scroll_base_ = lv_obj_get_scroll_y(launcher_view_);
        const int best = HitTestHotspot(x, y);
        if (best >= 0) {
            const int tile_idx = TileIndexForAction(hotspots_[best].action);
            if (tile_idx >= 0) {
                launcher_pressed_tile_ = tile_idx;
                SetLauncherTilePressed(tile_idx, true, kPressDownMs);
            }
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
    if (active_page_ == Page::kLauncher && launcher_pressed_tile_ >= 0) {
        const int dx = x - touch_down_x_;
        const int dy = y - touch_down_y_;
        if (dx * dx + dy * dy > kLauncherCancelSlopPx * kLauncherCancelSlopPx) {
            const int tile_idx = launcher_pressed_tile_;
            launcher_pressed_tile_ = -1;
            SetLauncherTilePressed(tile_idx, false, kPressCancelMs);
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

    // A drag on the launcher scrolls the list and must never open a card.
    if (active_page_ == Page::kLauncher && launcher_view_ != nullptr) {
        const int delta = lv_obj_get_scroll_y(launcher_view_) - launcher_scroll_base_;
        if (delta > 4 || delta < -4) {
            if (launcher_pressed_tile_ >= 0) {
                const int tile_idx = launcher_pressed_tile_;
                launcher_pressed_tile_ = -1;
                SetLauncherTilePressed(tile_idx, false, kPressCancelMs);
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
    // object hit-testing.
    int best = HitTestHotspot(x, y);
    if (active_page_ == Page::kLauncher) {
        if (launcher_pressed_tile_ >= 0) {
            const int tile_idx = launcher_pressed_tile_;
            launcher_pressed_tile_ = -1;
            SetLauncherTilePressed(tile_idx, false, kPressUpMs);
        }
        if (kEnableUiAnim && best >= 0 &&
            TileIndexForAction(hotspots_[best].action) >= 0) {
            // Hold the page switch for kOpenDelayMs so the bounce is seen,
            // then open the app from a one-shot timer.
            launcher_pending_action_ = hotspots_[best].action;
            launcher_pending_data_ = hotspots_[best].data;
            launcher_open_timer_ = lv_timer_create(OnLauncherOpenTimer, kOpenDelayMs, this);
            lv_timer_set_repeat_count(launcher_open_timer_, 1);
            return;
        }
    }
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
        // Launcher cards can be scrolled partially (or fully) out of the
        // viewport; a tap in the header band must not reach a card that has
        // slid up underneath it.
        if (h.page == Page::kLauncher &&
            (y < kLauncherViewY || y >= kLauncherViewY + kLauncherViewH)) {
            continue;
        }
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
    if (active_page_ == Page::kLauncher) {
        // Leaving the launcher: stop its loops so nothing ticks on a hidden
        // screen, and drop any half-finished bounce.
        StopLauncherHintBreathing();
        for (int i = 0; i < kLauncherTileCount; ++i) {
            lv_anim_delete(&launcher_tiles_[i], OnLauncherPressAnim);
            lv_anim_delete(&launcher_tiles_[i], OnLauncherEnterAnim);
        }
    }
    switch (action) {
        case kActOpenAi:
            ShowAiLocked();
            break;
        case kActOpenClock:
            ShowClockLocked();
            break;
        case kActOpenPomo:
            ShowPomodoroLocked();
            break;
        case kActOpenWater:
            ShowWaterLocked();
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
    lv_obj_set_style_text_font(pomo_screen_, &pomo_ui_12, 0);

    // Title, top-left (English uses the board font, not the Chinese subset).
    lv_obj_t* title = lv_label_create(pomo_screen_);
    lv_label_set_text(title, "Pomodoro");
    lv_obj_set_style_text_font(title, &font_noto_sans_basic_20_4, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 9);

    // Settings pill, top-right. Explicitly raised to the top so nothing
    // (label/arc) can intercept its clicks.
    lv_obj_t* settings_btn = lv_btn_create(pomo_screen_);
    lv_obj_set_size(settings_btn, 46, 26);
    lv_obj_set_style_radius(settings_btn, 13, 0);
    lv_obj_set_style_bg_color(settings_btn, lv_color_hex(kCardColor), 0);
    lv_obj_set_style_border_width(settings_btn, 1, 0);
    lv_obj_set_style_border_color(settings_btn, lv_color_hex(kCardBorderColor), 0);
    lv_obj_set_style_pad_all(settings_btn, 0, 0);
    // Enlarge the invisible hit area so the small pill is easy to tap.
    lv_obj_align(settings_btn, LV_ALIGN_TOP_RIGHT, -14, 7);
    RegisterHotspot(settings_btn, kActPomoSettings, Page::kPomodoro, 0, 12, 14);
    lv_obj_t* settings_label = lv_label_create(settings_btn);
    lv_label_set_text(settings_label, "设置");
    lv_obj_set_style_text_font(settings_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(settings_label, lv_color_hex(kTextColor), 0);
    lv_obj_center(settings_label);

    // Arc ring. Use NORMAL mode over a 270-degree sweep with a fixed 0..100
    // percentage range. REVERSE + full 0..360 sweep made the indicator angle
    // collapse (360 == 0), so the ring never appeared to move.
    pomo_arc_ = lv_arc_create(pomo_screen_);
    lv_obj_set_size(pomo_arc_, 146, 146);
    lv_obj_align(pomo_arc_, LV_ALIGN_CENTER, 0, -4);
    lv_arc_set_range(pomo_arc_, 0, 100);
    lv_arc_set_bg_angles(pomo_arc_, 135, 405);
    lv_arc_set_mode(pomo_arc_, LV_ARC_MODE_NORMAL);
    lv_arc_set_value(pomo_arc_, 100);
    lv_obj_remove_style(pomo_arc_, nullptr, LV_PART_KNOB);
    lv_obj_remove_flag(pomo_arc_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(pomo_arc_, 8, LV_PART_MAIN);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kRingColor), LV_PART_MAIN);
    lv_obj_set_style_arc_width(pomo_arc_, 8, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(pomo_arc_, lv_color_hex(kAccentRed), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(pomo_arc_, true, LV_PART_INDICATOR);
    lv_obj_set_style_pad_all(pomo_arc_, 0, 0);

    // Big time label centered in ring (digits use the board font).
    pomo_time_ = lv_label_create(pomo_screen_);
    lv_label_set_text(pomo_time_, "25:00");
    lv_obj_set_style_text_font(pomo_time_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_color(pomo_time_, lv_color_hex(kTextColor), 0);
    lv_obj_align(pomo_time_, LV_ALIGN_CENTER, 0, -16);

    pomo_phase_ = lv_label_create(pomo_screen_);
    lv_label_set_text(pomo_phase_, "专注 · 第 1/4 轮");
    lv_obj_set_style_text_font(pomo_phase_, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(pomo_phase_, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(pomo_phase_, LV_ALIGN_CENTER, 0, 18);

    // Control buttons row. Raised to the very top so every button is clickable.
    struct BtnDef { const char* icon; uint32_t color; int action; };
    BtnDef defs[3] = {
        {MATERIAL_SYMBOLS_REFRESH, kSubtleColor, kActPomoReset},
        {MATERIAL_SYMBOLS_PLAY_ARROW, kAccentRed, kActPomoToggle},
        {MATERIAL_SYMBOLS_SKIP_NEXT, kSubtleColor, kActPomoSkip},
    };
    const int xs[3] = {-60, 0, 60};
    for (int i = 0; i < 3; ++i) {
        bool primary = (i == 1);
        lv_obj_t* btn = lv_btn_create(pomo_screen_);
        lv_obj_set_size(btn, primary ? 52 : 48, primary ? 52 : 48);
        lv_obj_set_style_radius(btn, primary ? 26 : 24, 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(defs[i].color), 0);
        lv_obj_set_style_border_width(btn, 0, 0);
        lv_obj_set_style_pad_all(btn, 0, 0);
        lv_obj_align(btn, LV_ALIGN_BOTTOM_MID, xs[i], -30);
        // Big invisible margin: the visual button stays compact but is easy to hit.
        RegisterHotspot(btn, defs[i].action, Page::kPomodoro, 0, 14, 14);
        lv_obj_t* icon = lv_label_create(btn);
        lv_label_set_text(icon, defs[i].icon);
        lv_obj_set_style_text_font(icon, &font_material_symbols_20_4, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(kCardColor), 0);
        lv_obj_center(icon);
        if (i == 1) pomo_toggle_icon_ = icon;
    }

    // Keep the settings pill above all siblings too.
    lv_obj_move_foreground(settings_btn);
    AddSwipeUpLayer(pomo_screen_, kHintColorLight);
    UpdatePomodoroUi();
}

void HomeUI::BuildPomoSettings() {
    pomo_settings_ = CreateScreen();
    lv_obj_set_style_text_font(pomo_settings_, &pomo_ui_12, 0);

    lv_obj_t* title = lv_label_create(pomo_settings_);
    lv_label_set_text(title, "时长设置");
    lv_obj_set_style_text_font(title, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 16, 11);

    lv_obj_t* done_btn = lv_btn_create(pomo_settings_);
    lv_obj_set_size(done_btn, 46, 26);
    lv_obj_set_style_radius(done_btn, 13, 0);
    lv_obj_set_style_bg_color(done_btn, lv_color_hex(kAccentRed), 0);
    lv_obj_set_style_border_width(done_btn, 0, 0);
    lv_obj_set_style_pad_all(done_btn, 0, 0);
    lv_obj_align(done_btn, LV_ALIGN_TOP_RIGHT, -14, 7);
    // Small vertical expansion only: a taller hit area here used to overlap the
    // top of the first row's "+" and win the nearest-centre tie-break, so taps
    // aimed at that button landed on 完成 and bounced back to the timer.
    RegisterHotspot(done_btn, kActPomoDone, Page::kPomoSettings, 0, 12, 8);
    lv_obj_t* done_label = lv_label_create(done_btn);
    lv_label_set_text(done_label, "完成");
    lv_obj_set_style_text_font(done_label, &pomo_ui_12, 0);
    lv_obj_set_style_text_color(done_label, lv_color_hex(kCardColor), 0);
    lv_obj_center(done_label);

    // Row definitions: label, subtitle, which duration field (0..3).
    struct RowDef { const char* name; const char* hint; int field; };
    RowDef rows[4] = {
        {"专注时长", "每次专注", 0},
        {"短休息",   "每轮后",   1},
        {"长休息",   "第4轮后",  2},
        {"长休间隔", "几轮后长休", 3},
    };
    const int ys[4] = {50, 96, 142, 188};

    for (int i = 0; i < 4; ++i) {
        lv_obj_t* card = lv_obj_create(pomo_settings_);
        lv_obj_set_size(card, 216, 44);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(kCardColor), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(kCardBorderColor), 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_align(card, LV_ALIGN_TOP_MID, 0, ys[i]);

        lv_obj_t* name = lv_label_create(card);
        lv_label_set_text(name, rows[i].name);
        lv_obj_set_style_text_font(name, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(kTextColor), 0);
        lv_obj_align(name, LV_ALIGN_LEFT_MID, 10, -8);
        lv_obj_remove_flag(name, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* hint = lv_label_create(card);
        lv_label_set_text(hint, rows[i].hint);
        lv_obj_set_style_text_font(hint, &pomo_ui_12, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(kSubtleColor), 0);
        lv_obj_align(hint, LV_ALIGN_LEFT_MID, 10, 9);
        lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);

        // Row layout, left to right: name/hint, value, minus, plus.
        //   value right edge 139, minus 145..181, plus 185..221 (card is
        //   12..228). The old layout put the value label's right edge at 194,
        //   i.e. under the plus button, which clipped the unit character.
        //   user_data encodes field*2 (minus) or field*2+1 (plus).
        const int step_inset = 6;

        lv_obj_t* minus = lv_btn_create(card);
        lv_obj_set_size(minus, 36, 36);
        lv_obj_set_style_radius(minus, 12, 0);
        lv_obj_set_style_bg_color(minus, lv_color_hex(kStepBtnColor), 0);
        lv_obj_set_style_border_width(minus, 1, 0);
        lv_obj_set_style_border_color(minus, lv_color_hex(kStepBtnBorderColor), 0);
        lv_obj_set_style_pad_all(minus, 0, 0);
        lv_obj_align(minus, LV_ALIGN_RIGHT_MID, -(step_inset + 36 + 4), 0);
        RegisterHotspot(minus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2, 10, 11);
        CreateBar(minus, 14, 2, 0);

        pomo_setting_labels_[i] = lv_label_create(card);
        lv_obj_set_style_text_font(pomo_setting_labels_[i], &pomo_ui_12, 0);
        lv_obj_set_style_text_color(pomo_setting_labels_[i], lv_color_hex(kTextColor), 0);
        lv_obj_align(pomo_setting_labels_[i], LV_ALIGN_RIGHT_MID, -88, 0);
        lv_obj_remove_flag(pomo_setting_labels_[i], LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t* plus = lv_btn_create(card);
        lv_obj_set_size(plus, 36, 36);
        lv_obj_set_style_radius(plus, 12, 0);
        lv_obj_set_style_bg_color(plus, lv_color_hex(kStepBtnColor), 0);
        lv_obj_set_style_border_width(plus, 1, 0);
        lv_obj_set_style_border_color(plus, lv_color_hex(kStepBtnBorderColor), 0);
        lv_obj_set_style_pad_all(plus, 0, 0);
        lv_obj_align(plus, LV_ALIGN_RIGHT_MID, -step_inset, 0);
        RegisterHotspot(plus, kActPomoStep, Page::kPomoSettings, rows[i].field * 2 + 1, 10, 11);
        CreateBar(plus, 14, 2, 0);
        CreateBar(plus, 2, 14, 0);

        lv_obj_move_foreground(plus);
        lv_obj_move_foreground(minus);
    }

    lv_obj_move_foreground(done_btn);
    AddSwipeUpLayer(pomo_settings_, kHintColorLight);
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
        snprintf(buf, sizeof(buf), "%s · 第 %d/%d 轮", PhaseLabel(),
                 std::max(1, pomo_completed_focus_ + 1), durations_.long_interval);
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
                             ? kAccentRed : kAccentGreen;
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
    RememberLauncherScroll();
    active_page_ = Page::kPomodoro;
    if (pomo_screen_ != nullptr) {
        lv_screen_load(pomo_screen_);
        UpdatePomodoroUi();
    }
}

void HomeUI::ShowPomoSettingsLocked() {
    LeaveAlbumIfNeededLocked();
    active_page_ = Page::kPomoSettings;
    if (pomo_settings_ != nullptr) {
        lv_screen_load(pomo_settings_);
        UpdatePomoSettingsUi();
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
    water_bg_ = lv_color_to_u16(lv_color_hex(kCardColor));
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
        water_rlut_[i] = static_cast<uint8_t>(46.0f + (192.0f - 46.0f) * k);
        water_glut_[i] = static_cast<uint8_t>(122.0f + (221.0f - 122.0f) * k);
        water_blut_[i] = static_cast<uint8_t>(174.0f + (238.0f - 174.0f) * k);
    }

    water_screen_ = CreateScreen();
    lv_obj_set_style_text_font(water_screen_, &font_noto_sans_basic_20_4, 0);

    lv_obj_t* title = lv_label_create(water_screen_);
    lv_label_set_text(title, "Water");
    lv_obj_set_style_text_font(title, &font_noto_sans_basic_20_4, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(kTextColor), 0);
    lv_obj_align(title, LV_ALIGN_TOP_LEFT, 20, 8);

    lv_obj_t* hint = lv_label_create(water_screen_);
    lv_label_set_text(hint, "Tilt to flow  /  2 taps reset");
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(kSubtleColor), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_remove_flag(hint, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t* frame = lv_obj_create(water_screen_);
    lv_obj_set_size(frame, kWaterCanvasSize + 8, kWaterCanvasSize + 8);
    lv_obj_set_style_radius(frame, 12, 0);
    lv_obj_set_style_bg_color(frame, lv_color_hex(kCardColor), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(frame, 1, 0);
    lv_obj_set_style_border_color(frame, lv_color_hex(kCardBorderColor), 0);
    lv_obj_set_style_pad_all(frame, 0, 0);
    lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, kWaterCanvasY - 4);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(frame, LV_OBJ_FLAG_SCROLLABLE);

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

    AddSwipeUpLayer(water_screen_, kHintColorLight);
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
    RememberLauncherScroll();
    active_page_ = Page::kWater;
    if (on_wake_) {
        on_wake_();
    }
    if (water_screen_ != nullptr) {
        lv_screen_load(water_screen_);
        water_full_redraw_ = true;
        water_visible_ = true;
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
    RememberLauncherScroll();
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
// The list shows up to 5 recent memos; tapping the red mic starts recording,
// stopping lands on the detail page where playback, voice naming and delete
// live. Bottom-edge swipe goes back one level (naming -> detail -> list ->
// launcher), matching the pomodoro settings page.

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

lv_obj_t* RecRound(lv_obj_t* parent, int size, uint32_t color) {
    lv_obj_t* obj = lv_obj_create(parent);
    lv_obj_set_size(obj, size, size);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_outline_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

lv_obj_t* RecPill(lv_obj_t* parent, int x, int y, int w, int h, uint32_t bg) {
    lv_obj_t* obj = lv_obj_create(parent);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_style_radius(obj, h / 2, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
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

    lv_obj_t* title = RecLabel(rec_list_screen_, "录音机", kRecText);
    lv_obj_set_pos(title, 14, 8);

    rec_storage_label_ = RecLabel(rec_list_screen_, "临时内存（重启清空）", kRecMuted);
    lv_obj_set_pos(rec_storage_label_, 14, 26);
    lv_obj_set_width(rec_storage_label_, 214);
    lv_label_set_long_mode(rec_storage_label_, LV_LABEL_LONG_DOT);

    for (int i = 0; i < kRecRows; ++i) {
        lv_obj_t* row = lv_obj_create(rec_list_screen_);
        lv_obj_set_size(row, 220, kRecRowH - 2);
        lv_obj_set_pos(row, 10, kRecListY + i * kRecRowH);
        lv_obj_set_style_radius(row, 9, 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(kRecCard), 0);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_shadow_width(row, 0, 0);
        lv_obj_set_style_outline_width(row, 0, 0);
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t* name = RecLabel(row, "", kRecText);
        lv_obj_set_pos(name, 9, 3);
        lv_obj_set_width(name, 108);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);

        lv_obj_t* meta = RecLabel(row, "", kRecMuted);
        lv_obj_set_width(meta, 96);
        lv_label_set_long_mode(meta, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(meta, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(meta, 116, 3);

        rec_row_[i] = row;
        rec_row_name_[i] = name;
        rec_row_meta_[i] = meta;
        RegisterHotspot(row, kActRecOpenItem, Page::kRecorderList, i, 0, 2);
    }

    rec_empty_label_ = RecLabel(rec_list_screen_, "还没有录音\n点右下角的按钮开始", kRecMuted);
    lv_obj_set_style_text_align(rec_empty_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(rec_empty_label_, 200);
    lv_obj_set_pos(rec_empty_label_, 20, 92);

    rec_btn_record_ = RecRound(rec_list_screen_, 52, kRecAccent);
    lv_obj_set_pos(rec_btn_record_, 176, 174);
    rec_btn_record_icon_ = lv_label_create(rec_btn_record_);
    lv_label_set_text(rec_btn_record_icon_, MATERIAL_SYMBOLS_MIC);
    lv_obj_set_style_text_font(rec_btn_record_icon_, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(rec_btn_record_icon_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(rec_btn_record_icon_);
    lv_obj_remove_flag(rec_btn_record_icon_, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(rec_btn_record_, kActRecRecord, Page::kRecorderList, 0, 8, 8);

    rec_count_label_ = RecLabel(rec_list_screen_, "", kRecMuted);
    lv_obj_set_pos(rec_count_label_, 14, 188);
    lv_obj_set_style_text_line_space(rec_count_label_, 2, 0);
    AddSwipeUpLayer(rec_list_screen_, kRecHint);

    // ---------------- recording page ----------------
    rec_rec_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_rec_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_rec_screen_, &rec_ui_14, 0);

    lv_obj_t* rec_title = RecLabel(rec_rec_screen_, "正在录音", kRecMuted);
    lv_obj_align(rec_title, LV_ALIGN_TOP_MID, 0, 24);

    rec_elapsed_label_ = lv_label_create(rec_rec_screen_);
    lv_label_set_text(rec_elapsed_label_, "00:00");
    lv_obj_set_style_text_font(rec_elapsed_label_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_color(rec_elapsed_label_, lv_color_hex(kRecText), 0);
    lv_obj_align(rec_elapsed_label_, LV_ALIGN_TOP_MID, 0, 46);
    lv_obj_remove_flag(rec_elapsed_label_, LV_OBJ_FLAG_CLICKABLE);

    for (int i = 0; i < kRecWaveBars; ++i) {
        lv_obj_t* bar = lv_obj_create(rec_rec_screen_);
        lv_obj_set_size(bar, 4, 4);
        lv_obj_set_pos(bar, 42 + i * 8, kRecWaveBaseY - 4);
        lv_obj_set_style_radius(bar, 2, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(kRecAccent), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_shadow_width(bar, 0, 0);
        lv_obj_set_style_outline_width(bar, 0, 0);
        lv_obj_set_style_pad_all(bar, 0, 0);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
        rec_wave_bar_[i] = bar;
    }

    lv_obj_t* stop_hint = RecLabel(rec_rec_screen_, "再点一下停止并保存", kRecMuted);
    lv_obj_align(stop_hint, LV_ALIGN_TOP_MID, 0, 154);

    rec_stop_btn_ = RecRound(rec_rec_screen_, 56, kRecAccent);
    lv_obj_set_pos(rec_stop_btn_, 92, 172);
    lv_obj_t* stop_icon = lv_label_create(rec_stop_btn_);
    lv_label_set_text(stop_icon, MATERIAL_SYMBOLS_STOP);
    lv_obj_set_style_text_font(stop_icon, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(stop_icon, lv_color_hex(0xFFFFFF), 0);
    lv_obj_center(stop_icon);
    lv_obj_remove_flag(stop_icon, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(rec_stop_btn_, kActRecStopRecord, Page::kRecorderRecording, 0, 10, 10);
    AddSwipeUpLayer(rec_rec_screen_, kRecHint);

    // ---------------- detail page ----------------
    rec_detail_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_detail_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_detail_screen_, &rec_ui_14, 0);

    lv_obj_t* back_btn = RecRound(rec_detail_screen_, 34, kRecCard);
    lv_obj_set_pos(back_btn, 8, 4);
    lv_obj_t* back_icon = lv_label_create(back_btn);
    lv_label_set_text(back_icon, MATERIAL_SYMBOLS_ARROW_BACK);
    lv_obj_set_style_text_font(back_icon, &font_material_symbols_20_4, 0);
    lv_obj_set_style_text_color(back_icon, lv_color_hex(kRecText), 0);
    lv_obj_center(back_icon);
    lv_obj_remove_flag(back_icon, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(back_btn, kActRecBack, Page::kRecorderDetail, 0, 6, 6);

    lv_obj_t* detail_title = RecLabel(rec_detail_screen_, "录音详情", kRecMuted);
    lv_obj_align(detail_title, LV_ALIGN_TOP_MID, 0, 12);

    rec_detail_name_ = RecLabel(rec_detail_screen_, "--", kRecText);
    lv_obj_set_pos(rec_detail_name_, 16, 44);
    lv_obj_set_width(rec_detail_name_, 208);
    lv_label_set_long_mode(rec_detail_name_, LV_LABEL_LONG_DOT);

    rec_detail_meta_ = RecLabel(rec_detail_screen_, "", kRecMuted);
    lv_obj_set_pos(rec_detail_meta_, 16, 68);

    lv_obj_t* track = lv_obj_create(rec_detail_screen_);
    lv_obj_set_size(track, kRecDetailTrackW, 4);
    lv_obj_set_pos(track, 20, 102);
    lv_obj_set_style_radius(track, 2, 0);
    lv_obj_set_style_bg_color(track, lv_color_hex(kRecLine), 0);
    lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(track, 0, 0);
    lv_obj_set_style_shadow_width(track, 0, 0);
    lv_obj_set_style_outline_width(track, 0, 0);
    lv_obj_set_style_pad_all(track, 0, 0);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(track, LV_OBJ_FLAG_SCROLLABLE);
    rec_progress_fill_ = lv_obj_create(track);
    lv_obj_set_size(rec_progress_fill_, 0, 4);
    lv_obj_set_pos(rec_progress_fill_, 0, 0);
    lv_obj_set_style_radius(rec_progress_fill_, 2, 0);
    lv_obj_set_style_bg_color(rec_progress_fill_, lv_color_hex(kRecAccent), 0);
    lv_obj_set_style_bg_opa(rec_progress_fill_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(rec_progress_fill_, 0, 0);
    lv_obj_set_style_shadow_width(rec_progress_fill_, 0, 0);
    lv_obj_set_style_outline_width(rec_progress_fill_, 0, 0);
    lv_obj_set_style_pad_all(rec_progress_fill_, 0, 0);
    lv_obj_remove_flag(rec_progress_fill_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(rec_progress_fill_, LV_OBJ_FLAG_SCROLLABLE);

    rec_pos_label_ = RecLabel(rec_detail_screen_, "00:00", kRecMuted);
    lv_obj_set_pos(rec_pos_label_, 20, 110);
    rec_dur_label_ = RecLabel(rec_detail_screen_, "00:00", kRecMuted);
    lv_obj_set_width(rec_dur_label_, 60);
    lv_obj_set_style_text_align(rec_dur_label_, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_pos(rec_dur_label_, 160, 110);

    lv_obj_t* play_btn = RecRound(rec_detail_screen_, 48, kRecText);
    lv_obj_set_pos(play_btn, 96, 134);
    rec_play_icon_ = lv_label_create(play_btn);
    lv_label_set_text(rec_play_icon_, MATERIAL_SYMBOLS_PLAY_ARROW);
    lv_obj_set_style_text_font(rec_play_icon_, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(rec_play_icon_, lv_color_hex(kRecBg), 0);
    lv_obj_center(rec_play_icon_);
    lv_obj_remove_flag(rec_play_icon_, LV_OBJ_FLAG_CLICKABLE);
    RegisterHotspot(play_btn, kActRecPlayPause, Page::kRecorderDetail, 0, 10, 10);

    lv_obj_t* rename_btn = RecPill(rec_detail_screen_, 16, 192, 96, 32, kRecCard);
    lv_obj_t* rename_label = RecLabel(rename_btn, "语音命名", kRecText);
    lv_obj_center(rename_label);
    RegisterHotspot(rename_btn, kActRecRename, Page::kRecorderDetail, 0, 4, 6);

    rec_delete_btn_ = RecPill(rec_detail_screen_, 128, 192, 96, 32, kRecDangerBg);
    rec_delete_label_ = RecLabel(rec_delete_btn_, "删除", kRecDangerText);
    lv_obj_center(rec_delete_label_);
    RegisterHotspot(rec_delete_btn_, kActRecDelete, Page::kRecorderDetail, 0, 4, 6);
    AddSwipeUpLayer(rec_detail_screen_, kRecHint);

    // ---------------- voice naming page ----------------
    rec_name_screen_ = CreateScreen();
    lv_obj_set_style_bg_color(rec_name_screen_, lv_color_hex(kRecBg), 0);
    lv_obj_set_style_text_font(rec_name_screen_, &rec_ui_14, 0);

    lv_obj_t* name_title = RecLabel(rec_name_screen_, "语音命名", kRecMuted);
    lv_obj_align(name_title, LV_ALIGN_TOP_MID, 0, 18);

    rec_name_disc_ = RecRound(rec_name_screen_, 64, kRecCard);
    lv_obj_set_pos(rec_name_disc_, 88, 42);
    lv_obj_t* name_mic = lv_label_create(rec_name_disc_);
    lv_label_set_text(name_mic, MATERIAL_SYMBOLS_MIC);
    lv_obj_set_style_text_font(name_mic, &font_material_symbols_30_4, 0);
    lv_obj_set_style_text_color(name_mic, lv_color_hex(kRecAccent), 0);
    lv_obj_center(name_mic);
    lv_obj_remove_flag(name_mic, LV_OBJ_FLAG_CLICKABLE);

    rec_name_status_ = RecLabel(rec_name_screen_, "请说出录音名称", kRecText);
    lv_obj_set_width(rec_name_status_, 220);
    lv_obj_set_style_text_align(rec_name_status_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(rec_name_status_, 10, 112);

    rec_name_result_ = RecLabel(rec_name_screen_, "", kRecMuted);
    lv_obj_set_width(rec_name_result_, 216);
    lv_obj_set_style_text_align(rec_name_result_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(rec_name_result_, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(rec_name_result_, 12, 134);

    rec_name_cancel_btn_ = RecPill(rec_name_screen_, 12, 192, 64, 34, kRecCard);
    lv_obj_t* cancel_label = RecLabel(rec_name_cancel_btn_, "取消", kRecMuted);
    lv_obj_center(cancel_label);
    RegisterHotspot(rec_name_cancel_btn_, kActRecNameCancel, Page::kRecorderName, 0, 6, 6);

    rec_name_mid_btn_ = RecPill(rec_name_screen_, 86, 192, 68, 34, kRecCard);
    rec_name_mid_label_ = RecLabel(rec_name_mid_btn_, "重说", kRecText);
    lv_obj_center(rec_name_mid_label_);
    lv_obj_add_flag(rec_name_mid_btn_, LV_OBJ_FLAG_HIDDEN);
    RegisterHotspot(rec_name_mid_btn_, kActRecNameMid, Page::kRecorderName, 0, 6, 6);

    rec_name_primary_btn_ = RecPill(rec_name_screen_, 160, 192, 68, 34, kRecAccent);
    rec_name_primary_label_ = RecLabel(rec_name_primary_btn_, "说完了", kRecText);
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
    VoiceRecorder::GetInstance().Tick();
    if (self.active_page_ == Page::kRecorderRecording) {
        self.UpdateRecorderRecordingUi();
    } else if (self.active_page_ == Page::kRecorderDetail) {
        self.UpdateRecorderDetailUi();
    } else if (self.active_page_ == Page::kRecorderName) {
        self.UpdateRecorderNamingUi();
    }
}

void HomeUI::ShowRecorderLocked() {
    LeaveAlbumIfNeededLocked();
    RememberLauncherScroll();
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
            lv_obj_set_y(rec_wave_bar_[i], kRecWaveBaseY - 4);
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
    }
    StartRecorderUiTimer();
}

void HomeUI::ShowRecorderNameLocked() {
    active_page_ = Page::kRecorderName;
    rec_name_last_state_ = VoiceRecorder::NameState::kIdle;
    rec_name_pulse_ = 0;
    if (rec_name_screen_ != nullptr) {
        lv_screen_load(rec_name_screen_);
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
    } else {
        snprintf(buf, sizeof(buf), "未插卡 · 临时内存（重启清空）");
    }
    lv_label_set_text(rec_storage_label_, buf);
}

void HomeUI::RefreshRecorderListLocked() {
    VoiceRecorder& vr = VoiceRecorder::GetInstance();
    rec_list_items_ = vr.Snapshot();
    UpdateRecorderStorageLocked();
    const int n = static_cast<int>(rec_list_items_.size());
    for (int i = 0; i < kRecRows; ++i) {
        lv_obj_t* row = rec_row_[i];
        if (row == nullptr) {
            continue;
        }
        if (i < n) {
            const RecordingItem& it = rec_list_items_[i];
            if (rec_row_name_[i] != nullptr) {
                lv_label_set_text(rec_row_name_[i], it.name.c_str());
            }
            if (rec_row_meta_[i] != nullptr) {
                std::string meta = RecDateText(it.created_ts) + " · " + RecClockText(it.duration_ms);
                lv_label_set_text(rec_row_meta_[i], meta.c_str());
            }
            RecSetHidden(row, false);
        } else {
            RecSetHidden(row, true);
        }
    }
    RecSetHidden(rec_empty_label_, n != 0);
    if (rec_count_label_ != nullptr) {
        char buf[64];
        if (n == 0) {
            buf[0] = '\0';
        } else if (n > kRecRows) {
            snprintf(buf, sizeof(buf), "共 %d 条\n仅显示最近 %d 条", n, kRecRows);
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
        lv_obj_set_y(rec_wave_bar_[i], kRecWaveBaseY - h);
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
