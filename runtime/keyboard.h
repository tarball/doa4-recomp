#pragma once

// The keyboard as player 1's controller: which keys press which of the pad's inputs. The game polls them
// (xam/input.cpp); settings.ini's [keyboard] keeps those that differ from the defaults (settings_file.h), which the
// launcher's Options window's Keyboard tab and its --keys write. The launcher compiles this on its own, as it does
// settings_file.cpp.
//
// A key is a Windows virtual key, as the game reads keys (GetAsyncKeyState): a letter is the key that types it in the
// player's layout. Left and right Shift and Ctrl are told apart; Enter is the main one's and the numpad's alike.
// [keyboard]'s lines name a control and its keys (a = Z, J, Space; none for no key). A control not listed has its
// defaults, as has one whose line is empty or names no key the launcher knows; more than kMaxKeys keys: the first
// count. The game offers the controls its code reads (GAME_KEYBOARD_INPUTS, CMakeLists.txt): another's line is as an
// unknown control's, ignored (the game logs it), and --keys refuses it.
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace keyboard
{
    // The pad's inputs a key can press.
    enum Control : int
    {
        kA,
        kB,
        kX,
        kY,
        kLB,
        kRB,
        kLT,
        kRT,
        kBack,
        kStart,
        kDpadUp,
        kDpadDown,
        kDpadLeft,
        kDpadRight,
        kLeftStickUp,
        kLeftStickDown,
        kLeftStickLeft,
        kLeftStickRight,
        kLeftStickClick,
        kRightStickUp,
        kRightStickDown,
        kRightStickLeft,
        kRightStickRight,
        kRightStickClick,
        kControls,
    };
    constexpr int kMaxKeys = 3; // a control's keys at most (A's defaults are three)

    // A control's name in settings.ini ("a", "dpad_up", "left_stick_click"), and the control a name is, or kControls.
    const char* Name(Control control);
    Control ControlNamed(const std::string& name);
    // Whether the game offers it (GAME_KEYBOARD_INPUTS: names, "dpad" for its four directions and "left_stick" and
    // "right_stick" for theirs, separated by spaces or commas).
    bool Offered(Control control);

    // Each control's keys, at most kMaxKeys, in their order.
    using Mapping = std::vector<std::vector<uint8_t>>;
    // The keyboard's keys before there was a mapping: arrows and W A S D the D-pad, Enter Start, Backspace Back, Z J
    // Space A, X K B, C U X, V I Y, Q E the bumpers, 1 3 the triggers (the number row's); no stick.
    const Mapping& Defaults();

    // A key's name in settings.ini and the launcher's lines ("Z", "Space", "Left Shift", "Numpad 0", "Semicolon"),
    // or empty for one it doesn't name. KeyNamed takes those and the caps' short ones, in any case; -1 if none.
    std::string KeyName(uint8_t key);
    int KeyNamed(const std::string& name);
    // The short name a key cap shows where the full one is long ("L Shift", "PgDn", "Num 0"), else the full one.
    std::string ShortName(uint8_t key);

    // Why a key can't be pressed for a control, or nullptr if it can: Alt (the game ignores keys while it's held),
    // the Windows keys, F10 (the game window's menu), Num Lock (it changes the numpad's keys), Pause and Print Screen
    // (Windows doesn't report them held), Escape (the Keyboard tab's cancel), media and browser keys, and keys it has
    // no name for.
    const char* Refused(uint8_t key);

    // A control's keys as a line's value ("G, H"; "none"), and a value's keys: empty, or `ok` false, where it names no
    // key (keeps the control's defaults). Names it doesn't know are skipped, each reported in `unknown`.
    std::string Format(const std::vector<uint8_t>& keys);
    std::vector<uint8_t> Parse(const std::string& value, bool& ok, std::vector<std::string>* unknown = nullptr);

    // [keyboard]'s lines (settings_file.h's Values::keyboard) as a mapping, from the defaults; each line it can't take
    // described in `problems`.
    Mapping Read(const std::vector<std::pair<std::string, std::string>>& lines, std::vector<std::string>* problems = nullptr);
    // The lines that make `mapping`: those of the controls whose keys aren't their defaults, in the controls' order.
    std::vector<std::pair<std::string, std::string>> Lines(const Mapping& mapping);
    // The names of every control's line, which [keyboard] is the launcher's for, and the comment it writes above them.
    std::vector<std::string> LineNames();
    extern const char kComment[];

    // Gives `control` the key, in place of its keys or (`add`) after them, unless it has it or kMaxKeys already. The key
    // is taken off the control that had it, which is returned (kControls: none). False in `changed` if nothing changed.
    Control Assign(Mapping& mapping, Control control, uint8_t key, bool add, bool* changed = nullptr);

    // The pad state the keys held give: buttons in XInput's bits, the triggers pulled, and each stick's axes. An axis
    // with no key held is left as the pad has it (kFree); one with both of its keys held is centered.
    enum class Axis : int8_t
    {
        kFree,
        kNegative, // left, down
        kPositive, // right, up
        kCentered,
    };
    struct Pad
    {
        uint16_t buttons = 0;
        bool leftTrigger = false, rightTrigger = false;
        Axis leftX = Axis::kFree, leftY = Axis::kFree, rightX = Axis::kFree, rightY = Axis::kFree;
        bool any = false; // anything held
    };
    Pad Poll(const Mapping& mapping, const std::function<bool(uint8_t key)>& held);
}
