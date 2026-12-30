#pragma once

#include <cstdint>
#include <string>

namespace orphen::port
{

  // Platform-independent input for one simulation step. platform/ fills this in;
  // runtime/ and ported/ consume it. It lived in platform/sdl_gl_window.h, which
  // forced harness and runtime headers to include an SDL header to see it.
  struct InputSnapshot
  {
    // Harness controls.
    bool quitRequested = false;
    bool resetRequested = false;
    bool toggleWireframeRequested = false;
    // 'H': FUN_00268270's overlay, the game's own debug readout. A display
    // toggle only -- the glyphs are laid out and drained every step regardless,
    // so the simulation cannot see it.
    bool toggleDebugTextRequested = false;
    // In-world debug drawing: collision boxes, entity labels, origin axes.
    bool toggleDebugOverlayRequested = false;
    // 'O': DAT_003555dd bit 7, the debug menu's SCR SUBPROC DISP entry.
    bool toggleSubprocDisplayRequested = false;
    // Held 'P', or the pad's right trigger. The original's debug fast forward:
    // FUN_002000c0 skips its whole vsync-wait block while R2 is held and the
    // cheat flag DAT_003555db is set, so the simulation runs uncapped with
    // nothing presented in between. Harness control, not game input -- the
    // simulation must not be able to see it.
    bool fastForwardHeld = false;
    bool previousMapRequested = false;
    bool nextMapRequested = false;
    // 'G': dump a pose/draw-list snapshot of the current frame to stdout and to
    // a file, and photograph the frame next to it. For reporting a glitch that
    // only shows up in play, where there is no frame number to capture at.
    bool captureSnapshotRequested = false;

    // '1'..'5' and '0': the harness's damage keys. Nothing in the port lands a
    // blow on the lead yet -- no enemy in a ported scene runs an attack against
    // it -- so these stamp FUN_00216140's mailbox directly and let FUN_00251ED8
    // spend it on its next frame. 0 means "no key"; 1..5 index kDebugHitKinds.
    int debugDamageKind = 0;
    // '0': put the lead back to full hit points.
    bool debugHealRequested = false;

    // Left click: fire a ray through this pixel and report every entity triangle
    // along it, drawn or not. Window pixels, origin top-left.
    bool probeRequested = false;
    int probeX = 0;
    int probeY = 0;

    // F1: detach the view into the harness's fly camera (harness/fly_camera.h)
    // and back. F2 puts the fly camera back on the game camera; F3 swaps the
    // game's culled map draw list for the whole map, and F4 shows or hides the
    // game camera's own frame in the corner. All four are read once per
    // rendered frame, never by the simulation step.
    bool toggleFlyCameraRequested = false;
    bool flyCameraSnapRequested = false;
    bool toggleFlyCameraWholeMapRequested = false;
    bool toggleFlyCameraInsetRequested = false;

    // Fly camera motion. Only filled while the window has been told the fly
    // camera is up (SdlGlWindow::setFlyCameraActive), and in that mode WASD
    // stops reaching moveX/moveY -- the keys fly the camera instead of walking
    // the lead. A pad still drives the game.
    float flyMoveRight = 0.0f;   // D/A
    float flyMoveForward = 0.0f; // W/S
    float flyMoveUp = 0.0f;      // E/Q
    // Relative mouse motion in pixels while the right button is held.
    float flyLookX = 0.0f;
    float flyLookY = 0.0f;
    // Mouse wheel notches, each one scaling the speed by 1.25.
    int flySpeedSteps = 0;
    bool flyFastHeld = false; // Shift
    bool flySlowHeld = false; // Ctrl

    // The fly camera's entity tree (harness/entity_tree.h). F5 hides it. The
    // pointer is the main window's, in window pixels, for hovering and for the
    // wheel, which scrolls the tree instead of changing speed while over it.
    // A left click on the tree, the menu bar or a harness panel is moved out
    // of probeRequested and into harnessUiClick by main(), before any step can
    // see the probe.
    bool toggleEntityTreeRequested = false;
    bool pointerInWindow = false;
    int pointerX = 0;
    int pointerY = 0;
    bool harnessUiClickRequested = false;
    int harnessUiClickX = 0;
    int harnessUiClickY = 0;
    // The inspector window's own: its close button, and its wheel.
    // F6: the story map (harness/story_map.h). While it is up the window sends
    // Escape here instead of quitting, the wheel to the scroll, and no other
    // key anywhere.
    bool toggleStoryMapRequested = false;
    bool storyMapCloseRequested = false;
    int storyMapScrollSteps = 0;
    bool entityInspectorCloseRequested = false;
    int entityInspectorScrollSteps = 0;
    // A harness text box with the keyboard (SdlGlWindow::setTextEntryActive).
    // While one has it the keys it takes reach nothing else: the digits are not
    // the 0..5 damage keys, Return is not Cross and Escape does not quit.
    std::string textEntryDigits;
    int textEntryBackspaces = 0;
    bool textEntryCommitRequested = false; // Return
    bool textEntryCancelRequested = false; // Escape

    // Free-viewer camera yaw, used only when no player is active. It rides the
    // same J/L keys as the game's L1/R1 rather than having bindings of its own.
    // Pitch and zoom used to live here on I/K and Q/E; they were map-viewer
    // holdovers with no pad button behind them and have been removed.
    float rotateX = 0.0f;

    // Game input.
    bool jumpRequested = false;
    float moveX = 0.0f;
    float moveY = 0.0f;

    // Raw pad bits as the original sees them, post-CONCAT11 inversion in
    // FUN_0023b5d8. Low byte is byte-swapped relative to the usual PS2
    // constants: 0x04 is L1, 0x08 is R1; 0x0400 is R3.
    std::uint16_t rawHeldPad = 0;    // DAT_003555f4
    std::uint16_t rawPressedPad = 0; // DAT_003555f6

    // The movement stick quantised onto the same four direction bits the D-pad
    // occupies, by FUN_0023b4e8, plus its newly-pressed edge. FUN_0023b5d8
    // keeps both words beside the pad ones; FUN_002462c8 reads the edge and ORs
    // it into DAT_003555f6, which is what makes the stick cycle targets.
    std::uint16_t rawStickDirection = 0;        // DAT_003555fe
    std::uint16_t rawPressedStickDirection = 0; // DAT_00355600

    // Analog stick, in the original's units. fGpffffb678 is compared against
    // 40.0 by the camera and 100.0 by the grounded player state, and
    // FUN_00253488 scales by it directly, so full deflection is 128.
    float stickAngle = 0.0f;     // fGpffffb674
    float stickMagnitude = 0.0f; // fGpffffb678

    // The *camera* stick: the second FUN_0023b3f0 call in FUN_0023b5d8, on pad
    // bytes 4 and 5, landing in DAT_003555ec and DAT_003555f0. Nothing in the
    // field frame reads it -- FUN_00216aa0 turns the camera on L1/R1 -- so the
    // area map is the first thing in the port that needs it.
    float cameraStickAngle = 0.0f;     // DAT_003555ec
    float cameraStickMagnitude = 0.0f; // DAT_003555f0
  };

} // namespace orphen::port
