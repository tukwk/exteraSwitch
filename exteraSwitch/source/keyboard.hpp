#pragma once
#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <string>
#include "theme.hpp"

// Built-in RU (ЙЦУКЕН) / EN (QWERTY) on-screen keyboard with Joy-Con + Touch support,
// plus optional fallback to Horizon OS swkbd.
bool showExteraKeyboard(SDL_Renderer* r, TTF_Font* fontTitle, TTF_Font* fontRegular, TTF_Font* fontSmall,
                        const ThemePalette& pal, PadState* pad, const char* guide,
                        const std::string& initialText, std::string& outText, bool startRussian = true);

bool showSystemKeyboard(const char* guideText, const char* initialText, std::string& outText, int maxLen = 256);
