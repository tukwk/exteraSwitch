#pragma once
#include <SDL2/SDL.h>
#include <string>

struct CachedTex {
    SDL_Texture* tex = nullptr;
    int w = 0;
    int h = 0;
};

void gfxCacheInit();
void gfxCacheShutdown();

// cornerMode: 0=Circle, 1=Squircle, 2=Square (for avatars/badges)
void drawStyledBox(SDL_Renderer* r, int x, int y, int w, int h, int cornerMode, SDL_Color col);
// Rounded rect with fixed pixel radius (for chat bubbles, cards, buttons)
void drawRoundedBox(SDL_Renderer* r, int x, int y, int w, int h, int radiusPx, SDL_Color col);
SDL_Texture* getAvatarTexture(SDL_Renderer* r, const std::string& filePath, int size, int cornerMode);
CachedTex getMediaTexture(SDL_Renderer* r, const std::string& filePath);
