#pragma once
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <string>

void measureRichText(SDL_Renderer* r, TTF_Font* font, const std::string& text,
                     SDL_Color color, int maxW, int& outW, int& outH);

int drawRichText(SDL_Renderer* r, TTF_Font* font, const std::string& text,
                 int x, int y, SDL_Color color, int maxW = 0);

void clearRichTextCache();
