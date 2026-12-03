#include "keyboard.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>

#include <windows.h>

#ifndef GAME_KEYBOARD_INPUTS
#define GAME_KEYBOARD_INPUTS "a b x y lb rb lt rt back start dpad left_stick left_stick_click right_stick right_stick_click"
#endif

namespace keyboard
{
    const char kComment[] = "; Player 1's keys where they aren't the defaults (a control = its keys, separated by commas; none: no key).";

    namespace
    {
        constexpr const char* kNames[kControls] = {
            "a", "b", "x", "y", "lb", "rb", "lt", "rt", "back", "start",
            "dpad_up", "dpad_down", "dpad_left", "dpad_right",
            "left_stick_up", "left_stick_down", "left_stick_left", "left_stick_right", "left_stick_click",
            "right_stick_up", "right_stick_down", "right_stick_left", "right_stick_right", "right_stick_click",
        };

        // XInput's button bits.
        constexpr uint16_t kDpadUpBit = 0x0001, kDpadDownBit = 0x0002, kDpadLeftBit = 0x0004, kDpadRightBit = 0x0008, kStartBit = 0x0010,
                           kBackBit = 0x0020, kLeftThumbBit = 0x0040, kRightThumbBit = 0x0080, kLeftShoulderBit = 0x0100,
                           kRightShoulderBit = 0x0200, kABit = 0x1000, kBBit = 0x2000, kXBit = 0x4000, kYBit = 0x8000;

        std::string Trim(const std::string& s)
        {
            const size_t first = s.find_first_not_of(" \t\r\n"), last = s.find_last_not_of(" \t\r\n");
            return first == std::string::npos ? std::string() : s.substr(first, last - first + 1);
        }

        std::string Lower(std::string s)
        {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
            return s;
        }

        // The keys it names: each with its full name and the short one a key cap shows (empty: the full one).
        struct Key
        {
            uint8_t key;
            std::string name, shortName;
        };

        const std::vector<Key>& Keys()
        {
            static const std::vector<Key> keys = [] {
                std::vector<Key> k;
                for (char c = 'A'; c <= 'Z'; c++)
                    k.push_back({ uint8_t(c), std::string(1, c), {} });
                for (char c = '0'; c <= '9'; c++)
                    k.push_back({ uint8_t(c), std::string(1, c), {} });
                for (int f = 1; f <= 24; f++)
                {
                    if (f != 10)
                        k.push_back({ uint8_t(VK_F1 + f - 1), "F" + std::to_string(f), {} });
                }
                const Key named[] = {
                    { VK_UP, "Up", {} }, { VK_DOWN, "Down", {} }, { VK_LEFT, "Left", {} }, { VK_RIGHT, "Right", {} },
                    { VK_RETURN, "Enter", {} }, { VK_SPACE, "Space", {} }, { VK_BACK, "Backspace", {} }, { VK_TAB, "Tab", {} },
                    { VK_INSERT, "Insert", "Ins" }, { VK_DELETE, "Delete", "Del" }, { VK_HOME, "Home", {} }, { VK_END, "End", {} },
                    { VK_PRIOR, "Page Up", "PgUp" }, { VK_NEXT, "Page Down", "PgDn" }, { VK_CLEAR, "Clear", {} },
                    { VK_LSHIFT, "Left Shift", "L Shift" }, { VK_RSHIFT, "Right Shift", "R Shift" }, { VK_LCONTROL, "Left Ctrl", "L Ctrl" },
                    { VK_RCONTROL, "Right Ctrl", "R Ctrl" }, { VK_CAPITAL, "Caps Lock", "Caps" }, { VK_SCROLL, "Scroll Lock", "ScrLk" },
                    { VK_APPS, "Menu", {} },
                    { VK_DECIMAL, "Numpad .", "Num ." }, { VK_ADD, "Numpad +", "Num +" }, { VK_SUBTRACT, "Numpad -", "Num -" },
                    { VK_MULTIPLY, "Numpad *", "Num *" }, { VK_DIVIDE, "Numpad /", "Num /" },
                    { VK_OEM_1, "Semicolon", {} }, { VK_OEM_PLUS, "Equals", {} }, { VK_OEM_COMMA, "Comma", {} }, { VK_OEM_MINUS, "Minus", {} },
                    { VK_OEM_PERIOD, "Period", {} }, { VK_OEM_2, "Slash", {} }, { VK_OEM_3, "Grave", {} }, { VK_OEM_4, "Left Bracket", "[" },
                    { VK_OEM_5, "Backslash", {} }, { VK_OEM_6, "Right Bracket", "]" }, { VK_OEM_7, "Quote", {} }, { VK_OEM_8, "OEM 8", {} },
                    { VK_OEM_102, "OEM 102", {} },
                };
                k.insert(k.end(), std::begin(named), std::end(named));
                for (int n = 0; n <= 9; n++)
                    k.push_back({ uint8_t(VK_NUMPAD0 + n), "Numpad " + std::to_string(n), "Num " + std::to_string(n) });
                return k;
            }();
            return keys;
        }

        const Key* Find(uint8_t key)
        {
            for (const Key& k : Keys())
            {
                if (k.key == key)
                    return &k;
            }
            return nullptr;
        }

        // GAME_KEYBOARD_INPUTS, as a control's bit each.
        uint32_t OfferedBits()
        {
            static const uint32_t bits = [] {
                uint32_t b = 0;
                std::string list = GAME_KEYBOARD_INPUTS;
                std::replace(list.begin(), list.end(), ',', ' ');
                for (size_t at = 0; at < list.size();)
                {
                    const size_t end = std::min(list.find(' ', at), list.size());
                    const std::string word = Lower(list.substr(at, end - at));
                    at = end + 1;
                    if (word == "dpad")
                        b |= 0xFu << kDpadUp;
                    else if (word == "left_stick")
                        b |= 0xFu << kLeftStickUp;
                    else if (word == "right_stick")
                        b |= 0xFu << kRightStickUp;
                    else if (const Control c = ControlNamed(word); c != kControls)
                        b |= 1u << c;
                }
                return b;
            }();
            return bits;
        }
    }

    const char* Name(Control control)
    {
        return control >= 0 && control < kControls ? kNames[control] : "";
    }

    Control ControlNamed(const std::string& name)
    {
        const std::string wanted = Lower(Trim(name));
        for (int c = 0; c < kControls; c++)
        {
            if (wanted == kNames[c])
                return Control(c);
        }
        return kControls;
    }

    bool Offered(Control control)
    {
        return control >= 0 && control < kControls && (OfferedBits() >> control & 1);
    }

    const Mapping& Defaults()
    {
        static const Mapping defaults = [] {
            Mapping m(kControls);
            m[kDpadUp] = { VK_UP, 'W' };
            m[kDpadDown] = { VK_DOWN, 'S' };
            m[kDpadLeft] = { VK_LEFT, 'A' };
            m[kDpadRight] = { VK_RIGHT, 'D' };
            m[kStart] = { VK_RETURN };
            m[kBack] = { VK_BACK };
            m[kA] = { 'Z', 'J', VK_SPACE };
            m[kB] = { 'X', 'K' };
            m[kX] = { 'C', 'U' };
            m[kY] = { 'V', 'I' };
            m[kLB] = { 'Q' };
            m[kRB] = { 'E' };
            m[kLT] = { '1' };
            m[kRT] = { '3' };
            return m;
        }();
        return defaults;
    }

    std::string KeyName(uint8_t key)
    {
        const Key* k = Find(key);
        return k ? k->name : std::string();
    }

    int KeyNamed(const std::string& name)
    {
        const std::string wanted = Lower(Trim(name));
        if (wanted.empty())
            return -1;
        for (const Key& k : Keys())
        {
            if (wanted == Lower(k.name) || (!k.shortName.empty() && wanted == Lower(k.shortName)))
                return k.key;
        }
        return -1;
    }

    std::string ShortName(uint8_t key)
    {
        const Key* k = Find(key);
        return !k ? std::string() : k->shortName.empty() ? k->name : k->shortName;
    }

    const char* Refused(uint8_t key)
    {
        switch (key)
        {
        case VK_MENU:
        case VK_LMENU:
        case VK_RMENU:
            return "Alt can't be bound (reserved for Alt+Enter).";
        case VK_LWIN:
        case VK_RWIN:
            return "Windows keys can't be bound.";
        case VK_F10:
            return "F10 can't be bound (opens the window menu).";
        case VK_NUMLOCK:
            return "Num Lock can't be bound (changes numpad keys).";
        case VK_PAUSE:
        case VK_SNAPSHOT:
            return "Pause and Print Screen can't be bound.";
        case VK_ESCAPE:
            return "Escape cancels key binding.";
        case VK_DELETE:
            return "Delete clears a control's keys.";
        default:
            break;
        }
        if (key >= VK_BROWSER_BACK && key <= VK_LAUNCH_APP2)
            return "Media, volume, and browser keys can't be bound.";
        if (!Find(key))
            return "That key can't be bound.";
        return nullptr;
    }

    std::string Format(const std::vector<uint8_t>& keys)
    {
        if (keys.empty())
            return "none";
        std::string text;
        for (const uint8_t key : keys)
            text += (text.empty() ? "" : ", ") + KeyName(key);
        return text;
    }

    std::vector<uint8_t> Parse(const std::string& value, bool& ok, std::vector<std::string>* unknown)
    {
        std::vector<uint8_t> keys;
        if (Lower(Trim(value)) == "none")
        {
            ok = true;
            return keys;
        }
        for (size_t at = 0; at <= value.size();)
        {
            const size_t end = std::min(value.find(',', at), value.size());
            const std::string word = Trim(value.substr(at, end - at));
            at = end + 1;
            if (word.empty())
                continue;
            const int key = KeyNamed(word);
            if (key < 0)
            {
                if (unknown)
                    unknown->push_back(word);
                continue;
            }
            if (std::find(keys.begin(), keys.end(), uint8_t(key)) == keys.end() && keys.size() < size_t(kMaxKeys))
                keys.push_back(uint8_t(key));
        }
        ok = !keys.empty();
        return keys;
    }

    Mapping Read(const std::vector<std::pair<std::string, std::string>>& lines, std::vector<std::string>* problems)
    {
        Mapping mapping = Defaults();
        const auto problem = [&](const std::string& text) {
            if (problems)
                problems->push_back(text);
        };
        for (const auto& [name, value] : lines)
        {
            const Control control = ControlNamed(name);
            if (control == kControls || !Offered(control))
            {
                problem("no control named " + name);
                continue;
            }
            if (Trim(value).empty())
                continue; // the default, as an empty value is everywhere in settings.ini
            bool ok = false;
            std::vector<std::string> unknown;
            std::vector<uint8_t> keys = Parse(value, ok, &unknown);
            for (const std::string& word : unknown)
                problem(name + ": no key named " + word);
            if (!ok)
            {
                problem(name + ": no key it knows, so its defaults");
                continue;
            }
            mapping[control] = std::move(keys);
        }
        return mapping;
    }

    std::vector<std::pair<std::string, std::string>> Lines(const Mapping& mapping)
    {
        std::vector<std::pair<std::string, std::string>> lines;
        for (int c = 0; c < kControls && c < int(mapping.size()); c++)
        {
            if (mapping[c] != Defaults()[c])
                lines.emplace_back(kNames[c], Format(mapping[c]));
        }
        return lines;
    }

    std::vector<std::string> LineNames()
    {
        return std::vector<std::string>(std::begin(kNames), std::end(kNames));
    }

    Control Assign(Mapping& mapping, Control control, uint8_t key, bool add, bool* changed)
    {
        bool did = false;
        Control from = kControls;
        std::vector<uint8_t>& keys = mapping[control];
        const bool has = std::find(keys.begin(), keys.end(), key) != keys.end();
        if (add && (has || keys.size() >= size_t(kMaxKeys)))
        {
            if (changed)
                *changed = false;
            return kControls;
        }
        for (int c = 0; c < kControls; c++)
        {
            if (c == control)
                continue;
            std::vector<uint8_t>& other = mapping[c];
            if (const auto it = std::find(other.begin(), other.end(), key); it != other.end())
            {
                other.erase(it);
                if (from == kControls)
                    from = Control(c);
                did = true;
            }
        }
        if (add)
        {
            keys.push_back(key);
            did = true;
        }
        else if (keys != std::vector<uint8_t>{ key })
        {
            keys = { key };
            did = true;
        }
        if (changed)
            *changed = did;
        return from;
    }

    Pad Poll(const Mapping& mapping, const std::function<bool(uint8_t key)>& held)
    {
        Pad pad;
        bool sticks[2][4] = {}; // left, right: up, down, left, right
        for (int c = 0; c < kControls && c < int(mapping.size()); c++)
        {
            bool down = false;
            for (const uint8_t key : mapping[c])
            {
                if (held(key))
                {
                    down = true;
                    break;
                }
            }
            if (!down)
                continue;
            pad.any = true;
            switch (Control(c))
            {
            case kA: pad.buttons |= kABit; break;
            case kB: pad.buttons |= kBBit; break;
            case kX: pad.buttons |= kXBit; break;
            case kY: pad.buttons |= kYBit; break;
            case kLB: pad.buttons |= kLeftShoulderBit; break;
            case kRB: pad.buttons |= kRightShoulderBit; break;
            case kLT: pad.leftTrigger = true; break;
            case kRT: pad.rightTrigger = true; break;
            case kBack: pad.buttons |= kBackBit; break;
            case kStart: pad.buttons |= kStartBit; break;
            case kDpadUp: pad.buttons |= kDpadUpBit; break;
            case kDpadDown: pad.buttons |= kDpadDownBit; break;
            case kDpadLeft: pad.buttons |= kDpadLeftBit; break;
            case kDpadRight: pad.buttons |= kDpadRightBit; break;
            case kLeftStickClick: pad.buttons |= kLeftThumbBit; break;
            case kRightStickClick: pad.buttons |= kRightThumbBit; break;
            default:
                if (c >= kLeftStickUp && c <= kLeftStickRight)
                    sticks[0][c - kLeftStickUp] = true;
                else if (c >= kRightStickUp && c <= kRightStickRight)
                    sticks[1][c - kRightStickUp] = true;
                break;
            }
        }
        const auto axis = [](bool negative, bool positive) {
            return negative && positive ? Axis::kCentered : negative ? Axis::kNegative : positive ? Axis::kPositive : Axis::kFree;
        };
        pad.leftX = axis(sticks[0][2], sticks[0][3]);
        pad.leftY = axis(sticks[0][1], sticks[0][0]);
        pad.rightX = axis(sticks[1][2], sticks[1][3]);
        pad.rightY = axis(sticks[1][1], sticks[1][0]);
        return pad;
    }
}
