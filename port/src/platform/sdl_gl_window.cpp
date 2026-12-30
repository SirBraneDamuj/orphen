#include "platform/sdl_gl_window.h"

#include <SDL.h>
#include <SDL_opengl.h>

#include "ported/camera/original_field_camera.h"
#include "ported/input/original_analog_stick.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace orphen::port
{
  namespace
  {

    std::runtime_error sdlError(const char *action)
    {
      return std::runtime_error(std::string(action) + ": " + SDL_GetError());
    }

    float keyAxis(bool negativePressed, bool positivePressed)
    {
      return (positivePressed ? 1.0f : 0.0f) - (negativePressed ? 1.0f : 0.0f);
    }

    // FUN_0023b5d8's digital branch writes 0x43000000 into DAT_003555e8.
    constexpr float kFullStickMagnitude = 128.0f;

    // Raw pad face-button bits (see docs/debug_system.md and FUN_0023b5d8).
    constexpr std::uint16_t kRawPadTriangle = 0x0010;
    constexpr std::uint16_t kRawPadCircle = 0x0020;
    constexpr std::uint16_t kRawPadCross = 0x0040;
    constexpr std::uint16_t kRawPadSquare = 0x0080;
    // Shoulder bits live in the same low byte: FUN_002000c0's fast-forward test
    // is DAT_003555f4 & 2.
    constexpr std::uint16_t kRawPadR2 = 0x0002;
    // Start, in the high byte beside Select/L3/R3. FUN_002F2198 skips a movie
    // on it, and FUN_00271558 leaves the title on it or Cross.
    constexpr std::uint16_t kRawPadStart = 0x0800;
    // The D-pad occupies the high nibble. FUN_0023b358 maps these four bits to
    // a movement angle and FUN_002462c8 tests them for target cycling, so they
    // have to be in DAT_003555f4 for either to work.
    using orphen::ported::input::kPadDown;
    using orphen::ported::input::kPadLeft;
    using orphen::ported::input::kPadRight;
    using orphen::ported::input::kPadUp;

    float axisToUnit(int rawAxis)
    {
      return std::clamp(static_cast<float>(rawAxis) / 32767.0f, -1.0f, 1.0f);
    }

  } // namespace

  SdlGlWindow::SdlGlWindow(WindowConfig config)
      : width_(config.width), height_(config.height)
  {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0)
    {
      throw sdlError("SDL_Init failed");
    }

    for (int joystickIndex = 0; joystickIndex < SDL_NumJoysticks(); ++joystickIndex)
    {
      if (SDL_IsGameController(joystickIndex) == SDL_TRUE)
      {
        controller_ = SDL_GameControllerOpen(joystickIndex);
        if (controller_ != nullptr)
        {
          break;
        }
      }
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 1);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    auto *window = SDL_CreateWindow(
        config.title,
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        config.width,
        config.height,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);

    if (window == nullptr)
    {
      SDL_Quit();
      throw sdlError("SDL_CreateWindow failed");
    }

    void *context = SDL_GL_CreateContext(window);
    if (context == nullptr)
    {
      SDL_DestroyWindow(window);
      SDL_Quit();
      throw sdlError("SDL_GL_CreateContext failed");
    }

    if (SDL_GL_MakeCurrent(window, context) != 0)
    {
      SDL_GL_DeleteContext(context);
      SDL_DestroyWindow(window);
      SDL_Quit();
      throw sdlError("SDL_GL_MakeCurrent failed");
    }

    SDL_GL_SetSwapInterval(config.vsync ? 1 : 0);

    window_ = window;
    glContext_ = context;
    vsync_ = config.vsync;
    windowId_ = SDL_GetWindowID(window);

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glViewport(0, 0, width_, height_);
  }

  int SdlGlWindow::swapInterval() const
  {
    return SDL_GL_GetSwapInterval();
  }

  bool SdlGlWindow::captureFramebuffer(const char *path) const
  {
    return writeFrontBuffer(path, width_, height_);
  }

  bool SdlGlWindow::captureInspector(const char *path) const
  {
    if (inspectorWindow_ == nullptr)
    {
      return false;
    }
    SDL_GL_MakeCurrent(static_cast<SDL_Window *>(inspectorWindow_), glContext_);
    const bool wrote = writeFrontBuffer(path, inspectorWidth_, inspectorHeight_);
    SDL_GL_MakeCurrent(static_cast<SDL_Window *>(window_), glContext_);
    return wrote;
  }

  bool SdlGlWindow::writeFrontBuffer(const char *path, int width, int height)
  {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(width) *
                                      static_cast<std::size_t>(height) * 3u);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadBuffer(GL_FRONT);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    // Sticky: left on GL_FRONT, every later frame copy (the depth blur, the
    // screen smear) would read the previous picture.
    glReadBuffer(GL_BACK);

    std::ofstream output(path, std::ios::binary);
    if (!output)
    {
      return false;
    }
    output << "P6\n" << width << ' ' << height << "\n255\n";
    // GL reads bottom-up; PPM is top-down.
    for (int row = height - 1; row >= 0; --row)
    {
      output.write(reinterpret_cast<const char *>(
                       pixels.data() + static_cast<std::size_t>(row) *
                                           static_cast<std::size_t>(width) * 3u),
                   static_cast<std::streamsize>(width) * 3);
    }
    return output.good();
  }

  SdlGlWindow::~SdlGlWindow()
  {
    setInspectorWindowOpen(false, nullptr);
    if (glContext_ != nullptr)
    {
      SDL_GL_DeleteContext(glContext_);
    }

    if (window_ != nullptr)
    {
      SDL_DestroyWindow(static_cast<SDL_Window *>(window_));
    }

    if (controller_ != nullptr)
    {
      SDL_GameControllerClose(static_cast<SDL_GameController *>(controller_));
    }

    SDL_Quit();
  }

  void SdlGlWindow::pollEvents(InputSnapshot &input)
  {
    input = {};

    SDL_Event event;
    while (SDL_PollEvent(&event) != 0)
    {
      switch (event.type)
      {
      case SDL_QUIT:
        input.quitRequested = true;
        break;
      case SDL_WINDOWEVENT:
        if (inspectorWindowId_ != 0 && event.window.windowID == inspectorWindowId_)
        {
          if (event.window.event == SDL_WINDOWEVENT_CLOSE)
          {
            input.entityInspectorCloseRequested = true;
          }
          if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
          {
            inspectorWidth_ = event.window.data1;
            inspectorHeight_ = event.window.data2;
          }
          break;
        }
        if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
        {
          width_ = event.window.data1;
          height_ = event.window.data2;
          glViewport(0, 0, width_, height_);
        }
        // With a second window up, closing this one is no longer the last
        // window closing, so SDL sends no SDL_QUIT for it.
        if (event.window.event == SDL_WINDOWEVENT_CLOSE)
        {
          input.quitRequested = true;
        }
        break;
      case SDL_MOUSEBUTTONDOWN:
        if (inspectorWindowId_ != 0 && event.button.windowID == inspectorWindowId_)
        {
          break;
        }
        // Not while the pointer is captured: relative mode has no meaningful
        // pixel to aim at.
        if (event.button.button == SDL_BUTTON_LEFT && !mouseLookHeld_)
        {
          input.probeRequested = true;
          input.probeX = event.button.x;
          input.probeY = event.button.y;
        }
        if (event.button.button == SDL_BUTTON_RIGHT && flyCameraActive_ && !storyMapActive_)
        {
          mouseLookHeld_ = true;
          SDL_SetRelativeMouseMode(SDL_TRUE);
        }
        break;
      case SDL_MOUSEBUTTONUP:
        if (event.button.button == SDL_BUTTON_RIGHT && mouseLookHeld_)
        {
          mouseLookHeld_ = false;
          SDL_SetRelativeMouseMode(SDL_FALSE);
        }
        break;
      case SDL_MOUSEMOTION:
        if (mouseLookHeld_)
        {
          input.flyLookX += static_cast<float>(event.motion.xrel);
          input.flyLookY += static_cast<float>(event.motion.yrel);
        }
        break;
      case SDL_MOUSEWHEEL:
        if (inspectorWindowId_ != 0 && event.wheel.windowID == inspectorWindowId_)
        {
          input.entityInspectorScrollSteps += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
                                                  ? -event.wheel.y
                                                  : event.wheel.y;
        }
        else if (storyMapActive_)
        {
          input.storyMapScrollSteps += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y
                                                                                      : event.wheel.y;
        }
        else if (flyCameraActive_)
        {
          input.flySpeedSteps += event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y
                                                                                : event.wheel.y;
        }
        break;
      case SDL_KEYDOWN:
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F6)
        {
          input.toggleStoryMapRequested = true;
        }
        if (storyMapActive_)
        {
          if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_ESCAPE)
          {
            input.storyMapCloseRequested = true;
          }
          break;
        }
        if (textEntryActive_)
        {
          const SDL_Keycode key = event.key.keysym.sym;
          if (key >= SDLK_0 && key <= SDLK_9)
          {
            input.textEntryDigits.push_back(static_cast<char>('0' + (key - SDLK_0)));
          }
          else if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
          {
            input.textEntryDigits.push_back(static_cast<char>('1' + (key - SDLK_KP_1)));
          }
          else if (key == SDLK_KP_0)
          {
            input.textEntryDigits.push_back('0');
          }
          else if (key == SDLK_BACKSPACE)
          {
            ++input.textEntryBackspaces;
          }
          else if (key == SDLK_RETURN || key == SDLK_KP_ENTER)
          {
            input.textEntryCommitRequested = true;
            returnHeldByTextEntry_ = true;
          }
          else if (key == SDLK_ESCAPE)
          {
            input.textEntryCancelRequested = true;
          }
          break;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_r)
        {
          input.resetRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_f)
        {
          input.toggleWireframeRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_h)
        {
          input.toggleDebugTextRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_b)
        {
          input.toggleDebugOverlayRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_o)
        {
          input.toggleSubprocDisplayRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_g)
        {
          input.captureSnapshotRequested = true;
        }
        // 1..5 land a hit on the lead, 0 heals it. See
        // InputSnapshot::debugDamageKind.
        if (event.key.repeat == 0 && event.key.keysym.sym >= SDLK_1 &&
            event.key.keysym.sym <= SDLK_5)
        {
          input.debugDamageKind = (event.key.keysym.sym - SDLK_1) + 1;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_0)
        {
          input.debugHealRequested = true;
        }
        // Was Left/Right; the arrow keys are the D-pad now, and the D-pad is
        // what opens the field menu.
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_LEFTBRACKET)
        {
          input.previousMapRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_RIGHTBRACKET)
        {
          input.nextMapRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F1)
        {
          input.toggleFlyCameraRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F2)
        {
          input.flyCameraSnapRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F3)
        {
          input.toggleFlyCameraWholeMapRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F4)
        {
          input.toggleFlyCameraInsetRequested = true;
        }
        if (event.key.repeat == 0 && event.key.keysym.sym == SDLK_F5)
        {
          input.toggleEntityTreeRequested = true;
        }
        if (event.key.keysym.sym == SDLK_ESCAPE)
        {
          input.quitRequested = true;
        }
        break;
      default:
        break;
      }
    }

    if (SDL_GetMouseFocus() == static_cast<SDL_Window *>(window_) && !mouseLookHeld_)
    {
      input.pointerInWindow = true;
      SDL_GetMouseState(&input.pointerX, &input.pointerY);
    }

    const Uint8 *keys = SDL_GetKeyboardState(nullptr);
    input.moveX =keyAxis(keys[SDL_SCANCODE_A] != 0, keys[SDL_SCANCODE_D] != 0);
    input.moveY = keyAxis(keys[SDL_SCANCODE_S] != 0, keys[SDL_SCANCODE_W] != 0);
    if (flyCameraActive_)
    {
      // The keys fly the camera instead, and the lead stands still unless a
      // pad stick says otherwise -- everything below sees WASD as released.
      input.flyMoveRight = input.moveX;
      input.flyMoveForward = input.moveY;
      input.flyMoveUp = keyAxis(keys[SDL_SCANCODE_Q] != 0, keys[SDL_SCANCODE_E] != 0);
      input.flyFastHeld = keys[SDL_SCANCODE_LSHIFT] != 0 || keys[SDL_SCANCODE_RSHIFT] != 0;
      input.flySlowHeld = keys[SDL_SCANCODE_LCTRL] != 0 || keys[SDL_SCANCODE_RCTRL] != 0;
      input.moveX = 0.0f;
      input.moveY = 0.0f;
    }
    // J/L are the original's L1/R1, below; the free viewer borrows them for yaw
    // because it has no camera of its own. I/K pitch and Q/E zoom are gone --
    // they were map-viewer holdovers with no pad button behind them, and they
    // were taking four keys the game inputs could use.
    input.rotateX = keyAxis(keys[SDL_SCANCODE_J] != 0, keys[SDL_SCANCODE_L] != 0);

    // The camera stick, which only the area map reads: U/O along the zoom axis
    // and I/K along the tilt one, the four keys framing J/K/L so the map's four
    // controls -- WASD to pan, J/L to turn, U/O/I/K to zoom and tilt -- sit
    // under one hand. I/K and Q/E used to drive the free viewer's pitch and
    // zoom, which is what freed them.
    const float keyboardCameraX = keyAxis(keys[SDL_SCANCODE_U] != 0, keys[SDL_SCANCODE_O] != 0);
    const float keyboardCameraY = keyAxis(keys[SDL_SCANCODE_K] != 0, keys[SDL_SCANCODE_I] != 0);

    // Keyboard camera rotate maps onto the shoulder bits the original reads.
    bool cameraLeftHeld = keys[SDL_SCANCODE_J] != 0;
    bool cameraRightHeld = keys[SDL_SCANCODE_L] != 0;
    // Raw pad low byte, post-CONCAT11 inversion in FUN_0023b5d8. SDL's face
    // buttons are positional and line up with the PS2 layout one for one, so
    // an Xbox pad maps by position: Y is Triangle, B is Circle, A is Cross and
    // X ("SDL Face West") is Square. Square is the jump binding.
    // V stands in for Triangle: the magic cast. On a pad it is the north face
    // button (Y on an Xbox layout), wired below.
    bool triangleHeld = keys[SDL_SCANCODE_V] != 0;
    // C stands in for Circle on the keyboard: the sword attack, and -- held
    // while pressing jump -- the debug mid-air jump. It was B, which is also
    // the debug bounding-box overlay, so one key was doing two gameplay things
    // and a harness toggle at once. B keeps the overlay.
    bool circleHeld = keys[SDL_SCANCODE_C] != 0;
    // Return stands in for Cross, the confirm button, so the interaction probe
    // is reachable without a pad. On a pad it is the south face button (A on an
    // Xbox layout), which is what the PS2 game uses.
    if (keys[SDL_SCANCODE_RETURN] == 0 && keys[SDL_SCANCODE_KP_ENTER] == 0)
    {
      returnHeldByTextEntry_ = false;
    }
    bool crossHeld = keys[SDL_SCANCODE_RETURN] != 0 && !returnHeldByTextEntry_;
    bool squareHeld = keys[SDL_SCANCODE_SPACE] != 0;
    // Tab stands in for Start: free, next to WASD, and hard to hit by accident.
    // Return was the obvious key and is already Cross.
    bool startHeld = keys[SDL_SCANCODE_TAB] != 0;

    // **The D-pad does not walk the character, and it is not WASD.**
    //
    // FUN_0023B5D8:38-50 gates its whole digital branch on DAT_003555E0, which
    // it sets to -1 for a pad whose type nibble reads 7 -- a DualShock -- and
    // to 0 for anything else. The branch is `0 < DAT_003555E0` on a signed
    // char, so with the analog pad the game ships with it never runs and the
    // four direction bits never reach DAT_003555E8/E4. Confirmed on hardware:
    // sixty frames of D-pad Right left the lead's position at 0x0058BED0
    // unchanged to the byte.
    //
    // What the D-pad *is* for is FUN_00224FF0 -- Up or Down opens the field
    // menu, Left opens the map -- and FUN_002462C8's battle target cycling. So
    // it gets the arrow keys here, and WASD stays the movement stick. Sharing
    // the two made W open the menu on every step forward.
    std::uint16_t directionBits = 0;
    if (keys[SDL_SCANCODE_UP] != 0)
    {
      directionBits |= kPadUp;
    }
    if (keys[SDL_SCANCODE_RIGHT] != 0)
    {
      directionBits |= kPadRight;
    }
    if (keys[SDL_SCANCODE_DOWN] != 0)
    {
      directionBits |= kPadDown;
    }
    if (keys[SDL_SCANCODE_LEFT] != 0)
    {
      directionBits |= kPadLeft;
    }

    // Fast forward. Held, never edge-triggered, so it can be leaned on through
    // a long cutscene the same way R2 is on hardware.
    input.fastForwardHeld = keys[SDL_SCANCODE_P] != 0;

    // A gamepad, when present, overrides the keyboard for movement and camera
    // -- but only while its stick is actually off centre. WASD used to survive
    // a plugged-in pad by way of the D-pad fallback below; that fallback is
    // gone, so the resting stick has to hand the keys back explicitly.
    const float keyboardMoveX = input.moveX;
    const float keyboardMoveY = input.moveY;
    bool usingAnalogStick = false;
    bool usingCameraStick = false;
    auto *controller = static_cast<SDL_GameController *>(controller_);
    if (controller != nullptr && SDL_GameControllerGetAttached(controller) == SDL_TRUE)
    {
      // Feed the raw axes through the original conversion rather than a
      // hand-picked deadzone. FUN_0023b3f0 ignores anything below 60 of 128,
      // which is why the character does not start moving until the stick has
      // travelled almost halfway.
      const float rawRight = axisToUnit(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTX)) *
                             orphen::ported::input::kRawAxisRange;
      const float rawUp = -axisToUnit(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_LEFTY)) *
                          orphen::ported::input::kRawAxisRange; // SDL reports +Y downward.

      const auto stick = orphen::ported::input::FUN_0023b3f0_read_analog_stick(rawRight, rawUp);
      if (stick.magnitude > 0.0f)
      {
        usingAnalogStick = true;
        input.stickMagnitude = stick.magnitude;
        input.stickAngle = stick.angle;
        input.moveX = std::cos(stick.angle);
        input.moveY = std::sin(stick.angle);
      }
      else if (keyboardMoveX == 0.0f && keyboardMoveY == 0.0f)
      {
        // Inside the deadzone the original reports a hard zero on both, and
        // FUN_00256bb8 compares fGpffffb678 against 0.0 exactly.
        usingAnalogStick = true;
        input.stickMagnitude = 0.0f;
        input.stickAngle = 0.0f;
        input.moveX = 0.0f;
        input.moveY = 0.0f;
      }
      else
      {
        // Pad attached, stick at rest, WASD held: the keyboard's synthesised
        // stick below takes the frame.
        input.moveX = keyboardMoveX;
        input.moveY = keyboardMoveY;
      }

      // FUN_0023b5d8's other FUN_0023b3f0 call, on the pad's right stick.
      // Same deadzone, same rescale; the area map's zoom and tilt sectors are
      // measured on the angle this produces.
      const float cameraRawRight =
          axisToUnit(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTX)) *
          orphen::ported::input::kRawAxisRange;
      const float cameraRawUp =
          -axisToUnit(SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_RIGHTY)) *
          orphen::ported::input::kRawAxisRange;
      const auto cameraStick =
          orphen::ported::input::FUN_0023b3f0_read_analog_stick(cameraRawRight, cameraRawUp);
      if (cameraStick.magnitude > 0.0f)
      {
        usingCameraStick = true;
        input.cameraStickMagnitude = cameraStick.magnitude;
        input.cameraStickAngle = cameraStick.angle;
      }
      else if (keyboardCameraX == 0.0f && keyboardCameraY == 0.0f)
      {
        usingCameraStick = true;
      }

      cameraLeftHeld = cameraLeftHeld ||
                       SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) != 0;
      cameraRightHeld = cameraRightHeld ||
                        SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) != 0;
      triangleHeld = triangleHeld || SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_Y) != 0;
      circleHeld = circleHeld || SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_B) != 0;
      crossHeld = crossHeld || SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_A) != 0;
      squareHeld = squareHeld || SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_X) != 0;
      startHeld = startHeld || SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_START) != 0;

      if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_RIGHTSTICK) != 0)
      {
        input.rawHeldPad |= orphen::ported::camera::kRawPadR3;
      }

      // The pad's own D-pad, into the same four bits.
      if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_DPAD_UP) != 0)
      {
        directionBits |= kPadUp;
      }
      if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_DPAD_RIGHT) != 0)
      {
        directionBits |= kPadRight;
      }
      if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_DPAD_DOWN) != 0)
      {
        directionBits |= kPadDown;
      }
      if (SDL_GameControllerGetButton(controller, SDL_CONTROLLER_BUTTON_DPAD_LEFT) != 0)
      {
        directionBits |= kPadLeft;
      }

      // DAT_003555fe. FUN_0023b5d8 runs the movement stick through
      // FUN_0023b4e8 every frame and keeps the result beside the pad word; its
      // gate is 100 of 128, so this only fires on a decisive push.
      input.rawStickDirection =
          orphen::ported::input::FUN_0023b4e8_stick_direction_bits(stick.magnitude, stick.angle);

      // R2 is analog on a DualShock 2 and the original only ever tests the
      // digital bit, so treat anything past half travel as held. Half of
      // SDL's 0..32767 trigger range, well clear of a resting trigger.
      constexpr int kTriggerHeldThreshold = 16384;
      if (SDL_GameControllerGetAxis(controller, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) >
          kTriggerHeldThreshold)
      {
        input.fastForwardHeld = true;
      }
    }

    if (cameraLeftHeld)
    {
      input.rawHeldPad |= orphen::ported::camera::kRawPadL1;
    }
    if (cameraRightHeld)
    {
      input.rawHeldPad |= orphen::ported::camera::kRawPadR1;
    }
    if (triangleHeld)
    {
      input.rawHeldPad |= kRawPadTriangle;
    }
    if (circleHeld)
    {
      input.rawHeldPad |= kRawPadCircle;
    }
    if (crossHeld)
    {
      input.rawHeldPad |= kRawPadCross;
    }
    if (squareHeld)
    {
      input.rawHeldPad |= kRawPadSquare;
    }
    if (startHeld)
    {
      input.rawHeldPad |= kRawPadStart;
    }
    // The bit the original's own fast forward reads, DAT_003555f4 & 2. Nothing
    // ported reads it yet; setting it keeps the pad mapping honest for whatever
    // does first.
    if (input.fastForwardHeld)
    {
      input.rawHeldPad |= kRawPadR2;
    }

    input.rawHeldPad |= directionBits;

    // DAT_003555f6: newly pressed = held & ~previously held.
    input.rawPressedPad = static_cast<std::uint16_t>(input.rawHeldPad & ~previousRawHeldPad_);
    previousRawHeldPad_ = input.rawHeldPad;

    // DAT_00355600 = DAT_003555fe & ~uVar1, the stick word's own edge.
    input.rawPressedStickDirection =
        static_cast<std::uint16_t>(input.rawStickDirection & ~previousRawStickDirection_);
    previousRawStickDirection_ = input.rawStickDirection;

    // FUN_00256bb8 jumps on the mapped action bit 0x80, taken from the newly
    // pressed set. Deriving it here means keyboard and pad share one path --
    // previously the pad set the raw bit but never this flag, so jumping did
    // not work on a controller at all.
    input.jumpRequested = (input.rawPressedPad & kRawPadSquare) != 0;

    if (!usingAnalogStick)
    {
      // The keyboard has no stick, so WASD stands in for one at full
      // deflection -- 128.0, the value FUN_0023B3F0 tops out at. This is a
      // harness substitution and nothing in the original: the D-pad above has
      // no path to DAT_003555E8 at all.
      const float moveLength = std::sqrt(input.moveX * input.moveX + input.moveY * input.moveY);
      if (moveLength > 0.0f)
      {
        input.stickMagnitude = kFullStickMagnitude;
        input.stickAngle = std::atan2(input.moveY, input.moveX);
        if (input.moveY == 0.0f && input.moveX < 0.0f)
        {
          // A dead-level left reads as pi, past the top of the climb's left
          // sector (FUN_002537A0, <= DAT_003528A8 = 0x40490FD8). Hardware's
          // atan2f gives 3.1415925 there and misses it too, but a thumb is
          // never that level; a stick one raw step off is, at atan2(1, -128).
          input.stickAngle = std::atan2(1.0f, -128.0f);
        }
        input.moveX /= moveLength;
        input.moveY /= moveLength;
      }
      else
      {
        input.stickMagnitude = 0.0f;
        input.stickAngle = 0.0f;
      }
      // DAT_003555FE, the same FUN_0023B4E8 quantisation the controller branch
      // runs. Without it the synthesised stick could not cycle a battle target
      // or walk a dialogue choice, both of which read it.
      input.rawStickDirection = orphen::ported::input::FUN_0023b4e8_stick_direction_bits(
          input.stickMagnitude, input.stickAngle);
    }

    if (!usingCameraStick && (keyboardCameraX != 0.0f || keyboardCameraY != 0.0f))
    {
      // Same substitution the movement keys get: full deflection, and the
      // angle straight out of the two axes.
      input.cameraStickMagnitude = kFullStickMagnitude;
      input.cameraStickAngle = std::atan2(keyboardCameraY, keyboardCameraX);
    }
  }

  void SdlGlWindow::setFlyCameraActive(bool active)
  {
    flyCameraActive_ = active;
    if (!active && mouseLookHeld_)
    {
      mouseLookHeld_ = false;
      SDL_SetRelativeMouseMode(SDL_FALSE);
    }
  }

  void SdlGlWindow::beginFrame(float red, float green, float blue)
  {
    glViewport(0, 0, width_, height_);
    glClearColor(red, green, blue, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  }

  void SdlGlWindow::swapBuffers()
  {
    SDL_GL_SwapWindow(static_cast<SDL_Window *>(window_));
  }

  void SdlGlWindow::setInspectorWindowOpen(bool open, const char *title)
  {
    if (!open)
    {
      if (inspectorWindow_ != nullptr)
      {
        SDL_DestroyWindow(static_cast<SDL_Window *>(inspectorWindow_));
        inspectorWindow_ = nullptr;
        inspectorWindowId_ = 0;
        SDL_GL_MakeCurrent(static_cast<SDL_Window *>(window_), glContext_);
      }
      return;
    }
    if (inspectorWindow_ != nullptr)
    {
      SDL_SetWindowTitle(static_cast<SDL_Window *>(inspectorWindow_), title);
      return;
    }

    // Beside the main window when the desktop has room, over its right edge
    // when it does not.
    constexpr int kWidth = 560;
    constexpr int kHeight = 720;
    constexpr int kGap = 8;
    auto *main = static_cast<SDL_Window *>(window_);
    int mainX = 0;
    int mainY = 0;
    int mainWidth = 0;
    int mainHeight = 0;
    SDL_GetWindowPosition(main, &mainX, &mainY);
    SDL_GetWindowSize(main, &mainWidth, &mainHeight);
    int x = mainX + mainWidth + kGap;
    SDL_Rect desktop{};
    if (SDL_GetDisplayUsableBounds(std::max(0, SDL_GetWindowDisplayIndex(main)), &desktop) == 0 &&
        x + kWidth > desktop.x + desktop.w)
    {
      x = std::max(desktop.x, desktop.x + desktop.w - kWidth);
    }
    const int height = std::min(kHeight, std::max(240, mainHeight));

    // The context's pixel format is the one the SDL_GL_* attributes asked
    // for, and those are still set, so this window gets the same one and can
    // share it.
    SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "1");
    auto *inspector = SDL_CreateWindow(title, x, mainY, kWidth, height,
                                       SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_SetHint(SDL_HINT_WINDOW_NO_ACTIVATION_WHEN_SHOWN, "0");
    if (inspector == nullptr)
    {
      return;
    }
    inspectorWindow_ = inspector;
    inspectorWindowId_ = SDL_GetWindowID(inspector);
    SDL_GetWindowSize(inspector, &inspectorWidth_, &inspectorHeight_);
    SDL_RaiseWindow(main);
  }

  void SdlGlWindow::beginInspectorFrame(float red, float green, float blue)
  {
    if (inspectorWindow_ == nullptr)
    {
      return;
    }
    SDL_GL_MakeCurrent(static_cast<SDL_Window *>(inspectorWindow_), glContext_);
    // The main window's swap already waited for the refresh; this one must
    // not wait for a second.
    SDL_GL_SetSwapInterval(0);
    glViewport(0, 0, inspectorWidth_, inspectorHeight_);
    glClearColor(red, green, blue, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
  }

  void SdlGlWindow::endInspectorFrame()
  {
    if (inspectorWindow_ == nullptr)
    {
      return;
    }
    SDL_GL_SwapWindow(static_cast<SDL_Window *>(inspectorWindow_));
    SDL_GL_MakeCurrent(static_cast<SDL_Window *>(window_), glContext_);
    SDL_GL_SetSwapInterval(vsync_ ? 1 : 0);
    glViewport(0, 0, width_, height_);
  }

} // namespace orphen::port
