// Linux US-QWERTY scancode fallback character mapping.

#include "gs/platform/KeyboardLayout.h"

namespace gs::platform {

std::optional<char32_t> layoutCharacter(std::uint16_t scanCode) noexcept
{
    switch (scanCode) {
    case 0x02: return U'1';
    case 0x03: return U'2';
    case 0x04: return U'3';
    case 0x05: return U'4';
    case 0x06: return U'5';
    case 0x07: return U'6';
    case 0x08: return U'7';
    case 0x09: return U'8';
    case 0x0A: return U'9';
    case 0x0B: return U'0';
    case 0x0C: return U'-';
    case 0x0D: return U'=';
    case 0x10: return U'Q';
    case 0x11: return U'W';
    case 0x12: return U'E';
    case 0x13: return U'R';
    case 0x14: return U'T';
    case 0x15: return U'Y';
    case 0x16: return U'U';
    case 0x17: return U'I';
    case 0x18: return U'O';
    case 0x19: return U'P';
    case 0x1A: return U'[';
    case 0x1B: return U']';
    case 0x1E: return U'A';
    case 0x1F: return U'S';
    case 0x20: return U'D';
    case 0x21: return U'F';
    case 0x22: return U'G';
    case 0x23: return U'H';
    case 0x24: return U'J';
    case 0x25: return U'K';
    case 0x26: return U'L';
    case 0x27: return U';';
    case 0x28: return U'\'';
    case 0x29: return U'`';
    case 0x2B: return U'\\';
    case 0x2C: return U'Z';
    case 0x2D: return U'X';
    case 0x2E: return U'C';
    case 0x2F: return U'V';
    case 0x30: return U'B';
    case 0x31: return U'N';
    case 0x32: return U'M';
    case 0x33: return U',';
    case 0x34: return U'.';
    case 0x35: return U'/';
    default: return std::nullopt;
    }
}

}
