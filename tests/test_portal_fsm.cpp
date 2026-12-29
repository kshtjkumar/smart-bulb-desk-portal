#include "portal_fsm.h"
#include "rotary_decoder.h"

#include <climits>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>

namespace {

int gPassed = 0;

void check(bool cond, const char* expr, int line) {
  if (!cond) {
    std::cerr << "FAIL [line " << line << "]: " << expr << "\n";
    std::exit(1);
  }
  ++gPassed;
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void testInitialState() {
  PortalStateMachine fsm;
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(fsm.isScreenAwake());
  CHECK(fsm.hueDeg() == 0);
  CHECK(fsm.satPct() == 100);
  CHECK(fsm.brightnessPct() == 70);
  CHECK(fsm.tempPct() == 50);
  CHECK(!fsm.isHueLocked());
  CHECK(!fsm.isWarmWhite());
  CHECK(!fsm.isDirty());
  CHECK(!fsm.isDismissRequested());
  CHECK(!fsm.shouldEmitBulbUpdate(0));
  CHECK(std::string(PortalStateMachine::modeToString(PortalMode::STATUS_VIEW)) == "STATUS_VIEW");
  CHECK(std::string(PortalStateMachine::modeToString(PortalMode::COLOR_MODE)) == "COLOR_MODE");
  CHECK(std::string(PortalStateMachine::modeToString(PortalMode::BRIGHTNESS_MODE)) == "BRIGHTNESS_MODE");
  CHECK(std::string(PortalStateMachine::modeToString(PortalMode::ALERT_ACTIVE)) == "ALERT_ACTIVE");

  // Rotation is locked in STATUS_VIEW (no accidental bulb modification)
  fsm.onRotate(5, 5);
  CHECK(!fsm.isDirty());
  CHECK(fsm.hueDeg() == 0);
  CHECK(fsm.brightnessPct() == 70);
}

void testHueWrappingAndSteps() {
  PortalStateMachine fsm;
  fsm.onShortPress(5);  // STATUS_VIEW -> COLOR_MODE
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);

  // Zero steps does not mark dirty or alter state
  fsm.onRotate(0, 10);
  CHECK(!fsm.isDirty());
  CHECK(fsm.hueDeg() == 0);

  // Wrap backward from 0 -> 354
  fsm.onRotate(-1, 20);
  CHECK(fsm.hueDeg() == 354);
  CHECK(fsm.isDirty());
  CHECK(!fsm.isWarmWhite());
  CHECK(!fsm.isHueLocked());

  // Wrap forward from 354 -> 0
  fsm.onRotate(1, 30);
  CHECK(fsm.hueDeg() == 0);

  // Multi-step positive wrap: 65 * 6 = 390 -> 30 deg
  fsm.onRotate(65, 40);
  CHECK(fsm.hueDeg() == 30);

  // Multi-step negative wrap: 30 - 10*6 = -30 -> 330 deg
  fsm.onRotate(-10, 50);
  CHECK(fsm.hueDeg() == 330);

  // Multi-revolution negative wrap: 330 - 125*6 = -420 -> 300 deg
  fsm.onRotate(-125, 60);
  CHECK(fsm.hueDeg() == 300);
  CHECK(fsm.lastInputMs() == 60);

  // Extreme int steps (INT_MAX / INT_MIN) must not invoke signed-overflow UB
  PortalStateMachine extFsm;
  extFsm.onShortPress(65);  // -> COLOR_MODE
  extFsm.onRotate(INT_MAX, 70);
  CHECK(extFsm.hueDeg() >= 0 && extFsm.hueDeg() < 360);
  extFsm.onRotate(INT_MIN, 80);
  CHECK(extFsm.hueDeg() >= 0 && extFsm.hueDeg() < 360);
  extFsm.onShortPress(90);  // -> BRIGHTNESS_MODE
  extFsm.onRotate(INT_MAX, 100);
  CHECK(extFsm.brightnessPct() == 100);
  extFsm.onRotate(INT_MIN, 110);
  CHECK(extFsm.brightnessPct() == 10);
}

void testShortPressAndBrightnessClamping() {
  PortalStateMachine fsm;
  // Press from awake STATUS_VIEW -> COLOR_MODE
  fsm.onShortPress(80);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  fsm.onRotate(15, 100);  // hue = 90 deg
  CHECK(fsm.hueDeg() == 90);

  // Next press: COLOR_MODE -> BRIGHTNESS_MODE, selects/locks hue
  fsm.onShortPress(120);
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(fsm.isHueLocked());
  CHECK(!fsm.isWarmWhite());

  // Brightness clamping at 100%
  fsm.onRotate(10, 140);  // 70 + 50 -> 100
  CHECK(fsm.brightnessPct() == 100);
  CHECK(fsm.hueDeg() == 90);  // hue stays locked

  // Brightness clamping at 10%
  fsm.onRotate(-30, 160);  // 100 - 150 -> 10
  CHECK(fsm.brightnessPct() == 10);

  // Step up and down inside bounds
  fsm.onRotate(3, 180);  // 10 + 15 = 25
  CHECK(fsm.brightnessPct() == 25);
  fsm.onRotate(-1, 200);  // 25 - 5 = 20
  CHECK(fsm.brightnessPct() == 20);

  // Next press: BRIGHTNESS_MODE -> STATUS_VIEW (locked) -> next press -> COLOR_MODE
  fsm.onShortPress(220);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(!fsm.isHueLocked());
  fsm.onRotate(5, 230);  // locked in STATUS_VIEW
  CHECK(fsm.hueDeg() == 90);
  CHECK(fsm.brightnessPct() == 20);
  fsm.onShortPress(240);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
}

void testAlertModeAndDismiss() {
  PortalStateMachine fsm;
  fsm.onShortPress(90);        // -> COLOR_MODE
  fsm.onRotate(20, 100);       // hue = 120
  fsm.onShortPress(110);       // -> BRIGHTNESS_MODE
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(fsm.shouldEmitBulbUpdate(1000, true));  // clear dirty before entering alert

  fsm.enterAlert();
  CHECK(fsm.mode() == PortalMode::ALERT_ACTIVE);
  CHECK(!fsm.isDismissRequested());

  // Rotations are ignored while ALERT_ACTIVE
  fsm.onRotate(5, 1100);
  CHECK(fsm.brightnessPct() == 70);
  CHECK(!fsm.isDirty());

  // Short press in ALERT_ACTIVE sets dismiss flag & restores prior mode (BRIGHTNESS_MODE)
  fsm.onShortPress(1200);
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(fsm.isDismissRequested());
  CHECK(fsm.consumeDismissRequested());
  CHECK(!fsm.isDismissRequested());
  CHECK(!fsm.consumeDismissRequested());

  // exitAlert restores preAlertMode without setting dismiss
  fsm.enterAlert();
  CHECK(fsm.mode() == PortalMode::ALERT_ACTIVE);
  fsm.exitAlert();
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(!fsm.isDismissRequested());
}

void testLongPressWarmWhiteReset() {
  PortalStateMachine fsm;
  fsm.onShortPress(90);   // -> COLOR_MODE
  fsm.onRotate(10, 100);  // hue = 60
  fsm.onShortPress(120);  // BRIGHTNESS_MODE, hueLocked=true
  fsm.onRotate(-10, 140); // brightness = 20
  CHECK(fsm.shouldEmitBulbUpdate(200, true));

  // Double-click -> Tube Light (Cool Daylight White: brightness=70, temp=100), locks in STATUS_VIEW
  fsm.onDoublePress(210);
  CHECK(fsm.isWarmWhite());
  CHECK(fsm.isTubeWhite());
  CHECK(!fsm.isCozyWarmLight());
  CHECK(fsm.brightnessPct() == 70);
  CHECK(fsm.tempPct() == 100);
  CHECK(!fsm.isHueLocked());
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(fsm.isDirty());
  CHECK(fsm.shouldEmitBulbUpdate(210));
  CHECK(!fsm.isDirty());

  // Triple-click -> Warm Light (brightness=70, temp=0), locks in STATUS_VIEW
  fsm.onTriplePress(220);
  CHECK(fsm.isWarmWhite());
  CHECK(!fsm.isTubeWhite());
  CHECK(fsm.isCozyWarmLight());
  CHECK(fsm.brightnessPct() == 70);
  CHECK(fsm.tempPct() == 0);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(fsm.shouldEmitBulbUpdate(220));

  // Pressing into COLOR_MODE without rotating, then into BRIGHTNESS_MODE allows dimming Warm Light!
  fsm.onShortPress(240);  // STATUS_VIEW -> COLOR_MODE
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  CHECK(fsm.isWarmWhite());
  fsm.onShortPress(250);  // COLOR_MODE -> BRIGHTNESS_MODE
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(fsm.isWarmWhite());
  fsm.onRotate(-2, 260);  // 70 - 10 = 60% Warm Light (temp=0 preserved!)
  CHECK(fsm.isWarmWhite() && fsm.tempPct() == 0);
  CHECK(fsm.brightnessPct() == 60);
  CHECK(fsm.shouldEmitBulbUpdate(350));

  // Return via STATUS_VIEW -> COLOR_MODE and rotate -> exits White mode into Hue control
  fsm.onShortPress(355);  // -> STATUS_VIEW
  fsm.onShortPress(360);  // -> COLOR_MODE
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  fsm.onRotate(1, 450);
  CHECK(!fsm.isWarmWhite());
  CHECK(fsm.hueDeg() == 66);
  CHECK(fsm.shouldEmitBulbUpdate(450, true));

  // Preset while ALERT_ACTIVE dismisses cleanly WITHOUT setting warmWhite or dirty overwrite
  fsm.enterAlert();
  fsm.onDoublePress(500);
  CHECK(!fsm.isWarmWhite());
  CHECK(!fsm.isDirty());
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  CHECK(fsm.consumeDismissRequested());
}

void testDebouncedPollButton() {
  PortalStateMachine fsm;

  // 1. Screen asleep -> 1st single click ONLY wakes OLED into STATUS_VIEW ("see whats on")!
  fsm.setScreenAwake(false);
  CHECK(!fsm.isScreenAwake());
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  fsm.pollButton(true, 100);
  fsm.pollButton(true, 130);    // 30ms debounce -> wakes screen immediately!
  CHECK(fsm.isScreenAwake());
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  fsm.pollButton(false, 180);
  fsm.pollButton(false, 210);   // released at 210
  fsm.pollButton(false, 560);   // 350ms elapsed -> stays in STATUS_VIEW!
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(!fsm.isDirty());

  // 2. 2nd single click (screen awake): debounce 30ms, release, 350ms -> enters COLOR_MODE!
  fsm.pollButton(true, 1000);
  fsm.pollButton(false, 1015);  // bounce (< 30ms)
  fsm.pollButton(true, 1020);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  fsm.pollButton(true, 1050);                   // 30ms since 1020 -> debounced press
  fsm.pollButton(false, 1120);
  fsm.pollButton(false, 1150);                  // 30ms release debounce -> pending single click
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  fsm.pollButton(false, 1499);                  // 349ms elapsed -> not yet
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  fsm.pollButton(false, 1500);                  // 350ms elapsed -> STATUS_VIEW -> COLOR_MODE
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  CHECK(!fsm.isHueLocked());

  // Turn knob in COLOR_MODE -> changes color
  fsm.onRotate(10, 1550);
  CHECK(fsm.hueDeg() == 60);

  // 3. 3rd single click -> selects color & enters BRIGHTNESS_MODE!
  fsm.pollButton(true, 1600);
  fsm.pollButton(true, 1630);
  fsm.pollButton(false, 1680);
  fsm.pollButton(false, 1710);
  fsm.pollButton(false, 2060);
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
  CHECK(fsm.isHueLocked());

  // 4. Double-click (2 taps within 350ms) -> Tube Light (Cool White 70%, temp=100%)
  fsm.pollButton(true, 2100);
  fsm.pollButton(true, 2130);
  fsm.pollButton(false, 2180);
  fsm.pollButton(false, 2210);  // 1st click released at 2210
  fsm.pollButton(true, 2320);
  fsm.pollButton(true, 2350);
  fsm.pollButton(false, 2430);
  fsm.pollButton(false, 2460);  // 2nd click released at 2460 (gap 110ms <= 350ms)
  CHECK(!fsm.isTubeWhite());    // waits 350ms in case a 3rd click arrives
  fsm.pollButton(false, 2810);  // 350ms after 2nd release -> fires onDoublePress (Tube Light!)
  CHECK(fsm.isWarmWhite() && fsm.isTubeWhite());
  CHECK(fsm.tempPct() == 100);
  CHECK(fsm.brightnessPct() == 70);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(!fsm.isHueLocked());
  CHECK(!fsm.isPowerToggleRequested());

  // 5. Triple-click (3 taps, even starting from dark screen!) -> Warm Light (70%, temp=0%) immediately on 3rd release!
  fsm.setScreenAwake(false);
  fsm.pollButton(true, 2900);
  fsm.pollButton(true, 2930);
  fsm.pollButton(false, 2970);
  fsm.pollButton(false, 3000);  // click 1
  fsm.pollButton(true, 3100);
  fsm.pollButton(true, 3130);
  fsm.pollButton(false, 3170);
  fsm.pollButton(false, 3200);  // click 2
  fsm.pollButton(true, 3300);
  fsm.pollButton(true, 3330);
  fsm.pollButton(false, 3370);
  fsm.pollButton(false, 3400);  // click 3 released -> fires IMMEDIATELY without 350ms wait!
  CHECK(fsm.isWarmWhite() && fsm.isCozyWarmLight());
  CHECK(fsm.tempPct() == 0);
  CHECK(fsm.brightnessPct() == 70);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(fsm.isScreenAwake());

  // 6. Long press: hold >= 1500ms triggers onPowerToggle (NOT white preset, NOT short press on release)
  fsm.onShortPress(3450);  // STATUS_VIEW -> COLOR_MODE
  fsm.onRotate(1, 3500);   // exit white mode
  CHECK(!fsm.isWarmWhite());
  fsm.pollButton(true, 3600);
  fsm.pollButton(true, 3630);   // debounced pressStartMs = 3630
  fsm.pollButton(true, 5129);   // 1499ms -> not yet
  CHECK(!fsm.isPowerToggleRequested());
  fsm.pollButton(true, 5130);   // 1500ms -> triggers onPowerToggle
  CHECK(fsm.consumePowerToggleRequested());
  CHECK(!fsm.isPowerToggleRequested());
  CHECK(!fsm.isWarmWhite());
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);

  // Releasing after long press must NOT toggle into BRIGHTNESS_MODE
  fsm.pollButton(false, 5200);
  fsm.pollButton(false, 5230);
  fsm.pollButton(false, 5700);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);

  // Pre-alert single click pending is cancelled when enterAlert() runs (no auto-dismiss)
  fsm.pollButton(true, 6000);
  fsm.pollButton(true, 6030);
  fsm.pollButton(false, 6080);
  fsm.pollButton(false, 6110);  // clickCount_=1 armed
  fsm.enterAlert();
  fsm.pollButton(false, 6600);  // past 350ms -> must NOT auto-dismiss
  CHECK(fsm.mode() == PortalMode::ALERT_ACTIVE);
  CHECK(!fsm.isDismissRequested());

  // Instant dismiss on physical short press during ALERT_ACTIVE (no 350ms lag)
  fsm.pollButton(true, 7000);
  fsm.pollButton(true, 7030);
  fsm.pollButton(false, 7080);
  fsm.pollButton(false, 7110);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  CHECK(fsm.consumeDismissRequested());
  CHECK(!fsm.isPowerToggleRequested());

  // Long press during ALERT_ACTIVE dismisses without toggling power
  fsm.enterAlert();
  fsm.pollButton(true, 8000);
  fsm.pollButton(true, 8030);
  fsm.pollButton(true, 9530);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);
  CHECK(fsm.consumeDismissRequested());
  CHECK(!fsm.isPowerToggleRequested());
  fsm.pollButton(false, 9600);
  fsm.pollButton(false, 9630);

  // Click-then-hold cancels pending clickCount_ and fires powerToggle
  fsm.pollButton(true, 10000);
  fsm.pollButton(true, 10030);
  fsm.pollButton(false, 10080);
  fsm.pollButton(false, 10110);  // 1st click released
  fsm.pollButton(true, 10200);
  fsm.pollButton(true, 10230);   // 2nd press held >= 1500ms
  fsm.pollButton(true, 11730);
  CHECK(fsm.consumePowerToggleRequested());
  fsm.pollButton(false, 11800);
  fsm.pollButton(false, 11830);
  fsm.pollButton(false, 12300);
  CHECK(fsm.mode() == PortalMode::COLOR_MODE);

  // Stall-safety: short tap followed by 2s blocking stall (button already released on return)
  // MUST NOT misfire long-press onPowerToggle()!
  PortalStateMachine stallFsm;
  stallFsm.pollButton(true, 1000);
  stallFsm.pollButton(true, 1030);   // debounced pressed
  stallFsm.pollButton(false, 3100);  // returned after 2s stall, button already released
  CHECK(!stallFsm.isPowerToggleRequested());
  stallFsm.pollButton(false, 3130);  // release debounced
  CHECK(!stallFsm.isPowerToggleRequested());

  // Release at 1480ms (just under 1500ms) followed by poll at 1505ms during 30ms release debounce
  // MUST NOT misfire onPowerToggle()!
  PortalStateMachine edgeFsm;
  edgeFsm.pollButton(true, 1000);
  edgeFsm.pollButton(true, 1030);    // pressStartMs = 1030
  edgeFsm.pollButton(false, 2510);   // released at 1480ms
  edgeFsm.pollButton(false, 2535);   // 1505ms elapsed while rawButtonState_ == false
  CHECK(!edgeFsm.isPowerToggleRequested());
  edgeFsm.pollButton(false, 2540);   // release debounce completes cleanly
  CHECK(!edgeFsm.isPowerToggleRequested());

  // uint32_t millis() wraparound in pollButton() (COLOR_MODE -> BRIGHTNESS_MODE)
  const uint32_t w = 0xFFFFFF00U;
  fsm.pollButton(true, w);
  fsm.pollButton(true, static_cast<uint32_t>(w + 30U));
  fsm.pollButton(false, static_cast<uint32_t>(w + 80U));
  fsm.pollButton(false, static_cast<uint32_t>(w + 110U));
  fsm.pollButton(false, static_cast<uint32_t>(w + 110U + 350U));
  CHECK(fsm.mode() == PortalMode::BRIGHTNESS_MODE);
}

void testRateLimiterAndCoalescing() {
  PortalStateMachine fsm;
  fsm.onShortPress(900);  // STATUS_VIEW -> COLOR_MODE

  // First dirty update emits immediately
  fsm.onRotate(1, 1000);  // hue = 6
  CHECK(fsm.shouldEmitBulbUpdate(1000));
  CHECK(!fsm.isDirty());

  // Rapid rotations within 80ms are coalesced under dirty flag
  fsm.onRotate(1, 1020);  // hue = 12
  CHECK(!fsm.shouldEmitBulbUpdate(1020));
  CHECK(fsm.isDirty());

  fsm.onRotate(2, 1050);  // hue = 24
  CHECK(!fsm.shouldEmitBulbUpdate(1079));  // 79ms < 80ms
  CHECK(fsm.isDirty());

  // At exact 80ms boundary (1080 - 1000 == 80), single coalesced emit occurs
  CHECK(fsm.shouldEmitBulbUpdate(1080));
  CHECK(!fsm.isDirty());
  CHECK(fsm.hueDeg() == 24);

  // Subsequent check with clean state returns false
  CHECK(!fsm.shouldEmitBulbUpdate(1200));

  // forceFlush bypasses the 80ms cooldown
  fsm.onRotate(1, 1090);  // hue = 30
  CHECK(!fsm.shouldEmitBulbUpdate(1095, false));
  CHECK(fsm.shouldEmitBulbUpdate(1095, true));
  CHECK(!fsm.isDirty());

  // Non-mutating canEmitBulbUpdate + markBulbUpdateEmitted preserves dirty_ on emit failure
  PortalStateMachine retryFsm;
  retryFsm.onShortPress(4900);  // -> COLOR_MODE
  retryFsm.onRotate(1, 5000);
  CHECK(retryFsm.canEmitBulbUpdate(5000));
  CHECK(retryFsm.isDirty());  // still dirty until caller confirms write succeeded
  CHECK(retryFsm.canEmitBulbUpdate(5050));
  retryFsm.markBulbUpdateEmitted(5050);
  CHECK(!retryFsm.isDirty());
  CHECK(!retryFsm.canEmitBulbUpdate(5060));

  // Unsigned uint32_t millis() wraparound across 0xFFFFFFFF -> 0
  fsm.setHsv(120, 90, 50, 0xFFFFFFE0u);
  CHECK(fsm.shouldEmitBulbUpdate(0xFFFFFFE0u));  // lastEmitMs = 0xFFFFFFE0 (-32 mod 2^32)
  fsm.onShortPress(0xFFFFFFE5u);  // ensure COLOR_MODE
  fsm.onRotate(1, 0xFFFFFFF0u);
  CHECK(!fsm.shouldEmitBulbUpdate(0x0000002Fu));  // delta = 79ms
  CHECK(fsm.shouldEmitBulbUpdate(0x00000030u));   // delta = 80ms
}

void testExplicitSetters() {
  PortalStateMachine fsm;
  fsm.setHsv(-30, 150, 5, 500);  // wraps hue 330, clamps sat 100, brightness 10
  CHECK(fsm.hueDeg() == 330);
  CHECK(fsm.satPct() == 100);
  CHECK(fsm.brightnessPct() == 10);
  CHECK(!fsm.isWarmWhite());
  CHECK(fsm.shouldEmitBulbUpdate(500));

  fsm.setWhite(120, -10, 510);  // clamps brightness 100, temp 0
  CHECK(fsm.isWarmWhite());
  CHECK(fsm.brightnessPct() == 100);
  CHECK(fsm.tempPct() == 0);
  CHECK(fsm.mode() == PortalMode::STATUS_VIEW);
  CHECK(!fsm.isHueLocked());
  CHECK(fsm.shouldEmitBulbUpdate(510));
}

void testRotaryDecoderAndPreviewRgb() {
  RotaryDecoder dec;
  dec.reset(1, 1);
  // Full 4-state clockwise detent: 11 -> 01 -> 00 -> 10 -> 11 => +1
  CHECK(dec.update(0, 1) == 0);
  CHECK(dec.update(0, 0) == 0);
  CHECK(dec.update(1, 0) == 0);
  CHECK(dec.update(1, 1) == 1);

  // Full 4-state counter-clockwise detent: 11 -> 10 -> 00 -> 01 -> 11 => -1
  CHECK(dec.update(1, 0) == 0);
  CHECK(dec.update(0, 0) == 0);
  CHECK(dec.update(0, 1) == 0);
  CHECK(dec.update(1, 1) == -1);

  // Bounce back and forth on single edge emits 0
  CHECK(dec.update(0, 1) == 0);
  CHECK(dec.update(1, 1) == 0);
  CHECK(dec.update(0, 1) == 0);
  CHECK(dec.update(1, 1) == 0);

  // Invalid double-bit jump (11 -> 00) ignored
  CHECK(dec.update(0, 0) == 0);

  // Half-step RotaryDecoder(2) (used on owned M274/KY-040 hardware)
  RotaryDecoder halfDec(2);
  halfDec.reset(1, 1);
  CHECK(halfDec.update(0, 1) == 0);
  CHECK(halfDec.update(0, 0) == 1);
  CHECK(halfDec.update(1, 0) == 0);
  CHECK(halfDec.update(1, 1) == 1);
  CHECK(halfDec.update(1, 0) == 0);
  CHECK(halfDec.update(0, 0) == -1);
  CHECK(halfDec.update(0, 1) == 0);
  CHECK(halfDec.update(1, 1) == -1);

  // HSV -> PreviewRgb checks
  const PreviewRgb red = hsvToPreviewRgb(0, 100, 100, 64);
  CHECK(red.r == 64 && red.g == 0 && red.b == 0);
  const PreviewRgb green = hsvToPreviewRgb(120, 100, 100, 64);
  CHECK(green.r == 0 && green.g == 64 && green.b == 0);
  const PreviewRgb blue = hsvToPreviewRgb(240, 100, 100, 64);
  CHECK(blue.r == 0 && blue.g == 0 && blue.b == 64);
  const PreviewRgb halfRed = hsvToPreviewRgb(360, 100, 50, 64);
  CHECK(halfRed.r == 32 && halfRed.g == 0 && halfRed.b == 0);
  const PreviewRgb white = hsvToPreviewRgb(45, 0, 100, 64);
  CHECK(white.r == 64 && white.g == 64 && white.b == 64);
  const PreviewRgb off = hsvToPreviewRgb(180, 100, 0, 64);
  CHECK(off.r == 0 && off.g == 0 && off.b == 0);
  const PreviewRgb negHue = hsvToPreviewRgb(-120, 150, 150, 64);  // wraps to 240 (blue), clamps s/v to 100
  CHECK(negHue.r == 0 && negHue.g == 0 && negHue.b == 64);
  const PreviewRgb negSatBr = hsvToPreviewRgb(60, -20, -10, 64);
  CHECK(negSatBr.r == 0 && negSatBr.g == 0 && negSatBr.b == 0);

  // Monotonic stateRev() & recordBulbEmitTimestampOnly() re-entrancy guards
  PortalStateMachine revFsm;
  CHECK(revFsm.stateRev() == 0U);
  revFsm.onShortPress(90);   // STATUS_VIEW -> COLOR_MODE (mode toggle only -> stateRev unchanged)
  CHECK(revFsm.stateRev() == 0U);
  revFsm.onRotate(2, 100);
  CHECK(revFsm.stateRev() == 1U && revFsm.isDirty());
  revFsm.onShortPress(120);  // COLOR_MODE -> BRIGHTNESS_MODE -> stateRev unchanged
  CHECK(revFsm.stateRev() == 1U);
  revFsm.onDoublePress(140);
  CHECK(revFsm.stateRev() == 2U);
  revFsm.setHsv(180, 100, 80, 160);
  CHECK(revFsm.stateRev() == 3U);
  revFsm.setWhite(70, 50, 180);  // sentRev = 4 (had forceFlushPending, lands in STATUS_VIEW)
  CHECK(revFsm.stateRev() == 4U);
  revFsm.onShortPress(185);      // STATUS_VIEW -> COLOR_MODE
  revFsm.onRotate(1, 190);       // mid-send rotation -> rev 5
  CHECK(revFsm.stateRev() == 5U);
  revFsm.recordBulbEmitTimestampOnly(200, 4U);
  CHECK(revFsm.isDirty());
  CHECK(!revFsm.canEmitBulbUpdate(220));  // 20ms < 80ms rate-limit respected!
  CHECK(revFsm.canEmitBulbUpdate(280));   // 80ms elapsed -> dirty update still ready!

  // Mid-send triple-click (onTriplePress -> rev 6) preserves forceFlushPending!
  revFsm.onTriplePress(285);
  CHECK(revFsm.stateRev() == 6U);
  revFsm.recordBulbEmitTimestampOnly(290, 5U);
  CHECK(revFsm.canEmitBulbUpdate(295));   // forceFlushPending from rev 6 preserved!
}

void testObservedBulbVisualSyncAndNvsPersistence() {
  // 1) Boot default starts at RED 70% (hue=0, warmWhite=false); full Type-B DP_QUERY
  //    {"21":"white","22":800,"23":1000,"24":"00f003e80258"} syncs WHITE 80% (Tube White)
  //    AND seeds background stored hue=240 (Blue) WITHOUT marking dirty_ or waking asleep screen!
  PortalStateMachine fsm;
  fsm.setScreenAwake(false);
  const uint32_t rev0 = fsm.stateRev();
  const uint32_t ui0 = fsm.uiRev();

  ObservedBulbVisualState fullWhite{};
  fullWhite.hasMode = true;
  fullWhite.isWhiteMode = true;
  fullWhite.hasWhiteBrightness = true;
  fullWhite.whiteBrightnessPct = 80;
  fullWhite.hasWhiteTemp = true;
  fullWhite.whiteTempPct = 100;
  fullWhite.hasHsv = true;
  fullWhite.hueDeg = 240;
  fullWhite.satPct = 100;
  fullWhite.hsvBrightnessPct = 60;

  CHECK(fsm.syncFromObservedBulb(fullWhite));
  CHECK(!fsm.isDirty());
  CHECK(!fsm.isForceFlushPending());
  CHECK(!fsm.isScreenAwake());          // sleeping OLED stays asleep!
  CHECK(fsm.stateRev() == rev0);        // no outgoing write rev bump
  CHECK(fsm.uiRev() == ui0 + 1U);       // UI rev bumped for awake OLED repaint
  CHECK(fsm.isWarmWhite());
  CHECK(fsm.isTubeWhite());
  CHECK(fsm.brightnessPct() == 80);
  CHECK(fsm.tempPct() == 100);
  CHECK(fsm.hueDeg() == 240);           // stored hue seeded from DP 24!
  CHECK(fsm.satPct() == 100);

  // Idempotent repeat returns false and does not bump uiRev_
  const uint32_t uiAfterWhite = fsm.uiRev();
  CHECK(!fsm.syncFromObservedBulb(fullWhite));
  CHECK(fsm.uiRev() == uiAfterWhite);

  // 2) Partial CMD_STATUS from phone app changing only DP 23 temp -> 0 (Cozy Warm Light)
  ObservedBulbVisualState partialWarm{};
  partialWarm.hasWhiteTemp = true;
  partialWarm.whiteTempPct = 0;
  CHECK(fsm.syncFromObservedBulb(partialWarm));
  CHECK(fsm.isWarmWhite() && fsm.isCozyWarmLight());
  CHECK(fsm.brightnessPct() == 80);
  CHECK(fsm.tempPct() == 0);
  CHECK(!fsm.isDirty());

  // 3) Partial CMD_STATUS from phone app dragging HSV wheel (DP 24 only, no DP 21)
  ObservedBulbVisualState partialHsv{};
  partialHsv.hasHsv = true;
  partialHsv.hueDeg = 120;
  partialHsv.satPct = 90;
  partialHsv.hsvBrightnessPct = 45;
  CHECK(fsm.syncFromObservedBulb(partialHsv));
  CHECK(!fsm.isWarmWhite());
  CHECK(fsm.hueDeg() == 120);
  CHECK(fsm.satPct() == 90);
  CHECK(fsm.brightnessPct() == 45);
  CHECK(!fsm.isDirty());

  // 4) Back-to-back partial CMD_STATUS mergeFrom(): Frame 1 {"21":"white"} + Frame 2 {"22":650,"23":1000}
  ObservedBulbVisualState merged{};
  ObservedBulbVisualState f1{};
  f1.hasMode = true;
  f1.isWhiteMode = true;
  merged.mergeFrom(f1);
  ObservedBulbVisualState f2{};
  f2.hasWhiteBrightness = true;
  f2.whiteBrightnessPct = 65;
  f2.hasWhiteTemp = true;
  f2.whiteTempPct = 100;
  merged.mergeFrom(f2);
  CHECK(fsm.syncFromObservedBulb(merged));
  CHECK(fsm.isWarmWhite() && fsm.isTubeWhite());
  CHECK(fsm.brightnessPct() == 65 && fsm.tempPct() == 100);

  // Implied mode flip inside mergeFrom(): {"21":"white"} followed by {"24":...} without DP 21
  ObservedBulbVisualState f3{};
  f3.hasHsv = true;
  f3.hueDeg = 300;
  f3.satPct = 100;
  f3.hsvBrightnessPct = 55;
  merged.mergeFrom(f3);
  CHECK(merged.hasMode && merged.isColourMode && !merged.isWhiteMode && !merged.hasWhiteBrightness);
  CHECK(fsm.syncFromObservedBulb(merged));
  CHECK(!fsm.isWarmWhite() && fsm.hueDeg() == 300 && fsm.brightnessPct() == 55);

  // Scene mode ({"21":"scene"}: hasMode=true, isWhiteMode=false, isColourMode=false) preserves
  // prior visual display, and subsequent partial {"24":...} transitions out of scene -> colour!
  ObservedBulbVisualState sceneState{};
  sceneState.hasMode = true;
  sceneState.isWhiteMode = false;
  sceneState.isColourMode = false;
  CHECK(!fsm.syncFromObservedBulb(sceneState));
  CHECK(!fsm.isWarmWhite() && fsm.hueDeg() == 300 && fsm.brightnessPct() == 55);
  sceneState.mergeFrom(f3);
  CHECK(sceneState.hasMode && sceneState.isColourMode && !sceneState.isWhiteMode);

  // No-mode cross-family mergeFrom(): {"22":500} followed by {"24":...} clears stale white flags!
  ObservedBulbVisualState crossNoMode{};
  crossNoMode.hasWhiteBrightness = true;
  crossNoMode.whiteBrightnessPct = 50;
  crossNoMode.mergeFrom(f3);
  CHECK(!crossNoMode.hasMode && crossNoMode.hasHsv && !crossNoMode.hasWhiteBrightness);

  // Sub-10% hardware brightness (DP 22 = 10 -> 1%) clamps safely to kMinBrightnessPct (10%)
  ObservedBulbVisualState dim1Pct{};
  dim1Pct.hasMode = true;
  dim1Pct.isWhiteMode = true;
  dim1Pct.hasWhiteBrightness = true;
  dim1Pct.whiteBrightnessPct = 1;
  dim1Pct.hasWhiteTemp = true;
  dim1Pct.whiteTempPct = 50;
  CHECK(fsm.syncFromObservedBulb(dim1Pct));
  CHECK(fsm.isWarmWhite() && fsm.brightnessPct() == PortalStateMachine::kMinBrightnessPct);

  // 5) Active user dirty_ or ALERT_ACTIVE blocks syncFromObservedBulb() (no snap-back!)
  fsm.setScreenAwake(true);
  fsm.onShortPress(1000);  // STATUS_VIEW -> COLOR_MODE
  fsm.onRotate(2, 1010);   // hue = 312, dirty_ = true
  CHECK(fsm.isDirty());
  CHECK(!fsm.syncFromObservedBulb(fullWhite));
  CHECK(!fsm.isWarmWhite() && fsm.hueDeg() == 312);
  fsm.markBulbUpdateEmitted(1100);
  fsm.enterAlert();
  CHECK(!fsm.syncFromObservedBulb(fullWhite));
  fsm.exitAlert();

  // 6) 32-bit NVS visual state pack/restore round-trip & corruption rejection
  fsm.onDoublePress(1200);  // Tube White 70%, temp=100, hue=312
  fsm.markBulbUpdateEmitted(1210);
  const uint32_t packedWhite = fsm.packPersistentVisualState();
  CHECK((packedWhite & (1U << 31U)) != 0U);

  PortalStateMachine rebootedFsm;
  CHECK(!rebootedFsm.isWarmWhite() && rebootedFsm.hueDeg() == 0);
  CHECK(rebootedFsm.restorePersistentVisualState(packedWhite));
  CHECK(!rebootedFsm.isDirty());
  CHECK(rebootedFsm.isWarmWhite() && rebootedFsm.isTubeWhite());
  CHECK(rebootedFsm.brightnessPct() == 70 && rebootedFsm.tempPct() == 100);
  CHECK(rebootedFsm.hueDeg() == 312);

  // Corrupt / uninitialized NVS words rejected cleanly
  CHECK(!rebootedFsm.restorePersistentVisualState(0U));
  const uint32_t badHue = (1U << 31U) | (50U << 23U) | (70U << 16U) | (100U << 9U) | 360U;
  CHECK(!rebootedFsm.restorePersistentVisualState(badHue));
  const uint32_t badBrLow = (1U << 31U) | (50U << 23U) | (5U << 16U) | (100U << 9U) | 120U;
  CHECK(!rebootedFsm.restorePersistentVisualState(badBrLow));
  const uint32_t badTemp = (1U << 31U) | (105U << 23U) | (70U << 16U) | (100U << 9U) | 120U;
  CHECK(!rebootedFsm.restorePersistentVisualState(badTemp));
}

}  // namespace

int main() {
  testInitialState();
  testHueWrappingAndSteps();
  testShortPressAndBrightnessClamping();
  testAlertModeAndDismiss();
  testLongPressWarmWhiteReset();
  testDebouncedPollButton();
  testRateLimiterAndCoalescing();
  testExplicitSetters();
  testRotaryDecoderAndPreviewRgb();
  testObservedBulbVisualSyncAndNvsPersistence();

  std::cout << "PASS: PortalStateMachine (" << gPassed << "/" << gPassed << " assertions passed)\n";
  return 0;
}
