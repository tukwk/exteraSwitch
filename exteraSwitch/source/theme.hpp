#pragma once
#include <SDL2/SDL.h>

enum class ThemeMode {
    ExteraDark = 0,
    AmoledBlack = 1,
    Cyberpunk = 2
};

struct ThemePalette {
    const char* name;
    SDL_Color bgMain;
    SDL_Color bgSidebar;
    SDL_Color bgHeader;
    SDL_Color bgItemSelected;
    SDL_Color bgBubbleIn;
    SDL_Color bgBubbleOut;
    SDL_Color bgInput;
    SDL_Color accent;       // Inspired by exteraGram colors.xml (ic_background #E83030)
    SDL_Color accentAlt;
    SDL_Color divider;
    SDL_Color textPrimary;
    SDL_Color textSecondary;
    SDL_Color badgeBg;
    SDL_Color badgeText;
};

inline const ThemePalette& getThemePalette(ThemeMode mode) {
    static const ThemePalette kExteraDark = {
        "extera Dark",
        {0x0E, 0x16, 0x21, 255}, // bgMain
        {0x17, 0x21, 0x2B, 255}, // bgSidebar
        {0x1B, 0x26, 0x33, 255}, // bgHeader
        {0x2B, 0x52, 0x78, 255}, // bgItemSelected
        {0x18, 0x25, 0x33, 255}, // bgBubbleIn
        {0x2B, 0x52, 0x78, 255}, // bgBubbleOut
        {0x17, 0x21, 0x2B, 255}, // bgInput
        {0xE8, 0x30, 0x30, 255}, // accent (exteraGram #E83030)
        {0x52, 0x88, 0xC1, 255}, // accentAlt
        {0x10, 0x19, 0x23, 255}, // divider
        {0xF5, 0xF5, 0xF5, 255}, // textPrimary
        {0x8B, 0x8D, 0x8F, 255}, // textSecondary (colors.xml widget_text)
        {0xE8, 0x30, 0x30, 255}, // badgeBg
        {0xFF, 0xFF, 0xFF, 255}  // badgeText
    };

    static const ThemePalette kAmoled = {
        "AMOLED Black",
        {0x00, 0x00, 0x00, 255},
        {0x0A, 0x0A, 0x0A, 255},
        {0x12, 0x12, 0x12, 255},
        {0x24, 0x24, 0x24, 255},
        {0x16, 0x16, 0x16, 255},
        {0x6E, 0x19, 0x19, 255},
        {0x12, 0x12, 0x12, 255},
        {0xE8, 0x30, 0x30, 255},
        {0xEF, 0x9A, 0x9A, 255}, // mRed200
        {0x1E, 0x1E, 0x1E, 255},
        {0xFF, 0xFF, 0xFF, 255},
        {0x96, 0x99, 0x9C, 255},
        {0xE8, 0x30, 0x30, 255},
        {0xFF, 0xFF, 0xFF, 255}
    };

    static const ThemePalette kCyberpunk = {
        "extera Cyberpunk",
        {0x0C, 0x0E, 0x15, 255}, // ic_background_cyberpunk #0C0E15
        {0x12, 0x15, 0x21, 255},
        {0x16, 0x1A, 0x29, 255},
        {0x3A, 0x2E, 0x0D, 255},
        {0x18, 0x1C, 0x2B, 255},
        {0x3B, 0x32, 0x10, 255},
        {0x14, 0x18, 0x24, 255},
        {0xFF, 0xDE, 0x2A, 255}, // ic_background_sus #FFDE2A
        {0x00, 0xE5, 0xFF, 255},
        {0x22, 0x27, 0x3A, 255},
        {0xF5, 0xF7, 0xFF, 255},
        {0x8E, 0x95, 0xB0, 255},
        {0xFF, 0xDE, 0x2A, 255},
        {0x0C, 0x0E, 0x15, 255}
    };

    switch (mode) {
        case ThemeMode::AmoledBlack: return kAmoled;
        case ThemeMode::Cyberpunk:   return kCyberpunk;
        case ThemeMode::ExteraDark:
        default:                     return kExteraDark;
    }
}
