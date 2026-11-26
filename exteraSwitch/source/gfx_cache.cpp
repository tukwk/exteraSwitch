#include "gfx_cache.hpp"
#include <SDL2/SDL_image.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace {
std::unordered_map<std::string, SDL_Texture*> gMaskCache;
std::unordered_map<std::string, SDL_Texture*> gAvatarCache;
std::unordered_map<std::string, CachedTex> gMediaCache;

// Compute alpha (0..255) for a pixel inside w x h with given cornerRadius (anti-aliased)
uint8_t computeCornerAlpha(int px, int py, int w, int h, float rad) {
    if (rad <= 0.5f) return 255;
    float cx = (px < rad) ? rad - 0.5f : (px >= w - rad ? (w - rad) - 0.5f : static_cast<float>(px));
    float cy = (py < rad) ? rad - 0.5f : (py >= h - rad ? (h - rad) - 0.5f : static_cast<float>(py));
    float dx = static_cast<float>(px) - cx;
    float dy = static_cast<float>(py) - cy;
    float dist = std::sqrt(dx * dx + dy * dy);
    if (dist <= rad - 0.75f) return 255;
    if (dist >= rad + 0.75f) return 0;
    float frac = (rad + 0.75f - dist) / 1.5f;
    return static_cast<uint8_t>(std::clamp(frac * 255.0f, 0.0f, 255.0f));
}

float radiusForMode(int w, int h, int cornerMode) {
    int m = std::min(w, h);
    if (cornerMode == 0) return m * 0.5f;      // Circle
    if (cornerMode == 1) return m * 0.28f;     // Squircle (exteraGram style)
    return 0.0f;                               // Square
}

SDL_Texture* getWhiteBoxMask(SDL_Renderer* r, int w, int h, int cornerMode) {
    std::string key = std::to_string(w) + "x" + std::to_string(h) + "_" + std::to_string(cornerMode);
    auto it = gMaskCache.find(key);
    if (it != gMaskCache.end()) return it->second;

    SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA8888);
    if (!surf) return nullptr;
    float rad = radiusForMode(w, h, cornerMode);
    uint32_t* pixels = static_cast<uint32_t*>(surf->pixels);
    int pitchWords = surf->pitch / 4;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t a = computeCornerAlpha(x, y, w, h, rad);
            pixels[y * pitchWords + x] = SDL_MapRGBA(surf->format, 255, 255, 255, a);
        }
    }
    SDL_Texture* tex = SDL_CreateTextureFromSurface(r, surf);
    SDL_FreeSurface(surf);
    if (tex) {
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        gMaskCache[key] = tex;
    }
    return tex;
}
} // namespace

void gfxCacheInit() {
    IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG | IMG_INIT_WEBP);
}

void gfxCacheShutdown() {
    for (auto& kv : gMaskCache) if (kv.second) SDL_DestroyTexture(kv.second);
    for (auto& kv : gAvatarCache) if (kv.second) SDL_DestroyTexture(kv.second);
    for (auto& kv : gMediaCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    gMaskCache.clear();
    gAvatarCache.clear();
    gMediaCache.clear();
    IMG_Quit();
}

void drawRoundedBox(SDL_Renderer* r, int x, int y, int w, int h, int radiusPx, SDL_Color col) {
    if (w <= 0 || h <= 0) return;
    int rad = std::min(radiusPx, std::min(w, h) / 2);
    if (rad <= 1) {
        SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
        SDL_Rect rect{x, y, w, h};
        SDL_RenderFillRect(r, &rect);
        return;
    }

    int dia = rad * 2;
    std::string key = "rnd_" + std::to_string(dia);
    SDL_Texture* circleTex = nullptr;
    auto it = gMaskCache.find(key);
    if (it != gMaskCache.end()) {
        circleTex = it->second;
    } else {
        SDL_Surface* surf = SDL_CreateRGBSurfaceWithFormat(0, dia, dia, 32, SDL_PIXELFORMAT_RGBA8888);
        if (surf) {
            uint32_t* px = static_cast<uint32_t*>(surf->pixels);
            int pw = surf->pitch / 4;
            for (int py = 0; py < dia; ++py) {
                for (int pxX = 0; pxX < dia; ++pxX) {
                    uint8_t a = computeCornerAlpha(pxX, py, dia, dia, static_cast<float>(rad));
                    px[py * pw + pxX] = SDL_MapRGBA(surf->format, 255, 255, 255, a);
                }
            }
            circleTex = SDL_CreateTextureFromSurface(r, surf);
            SDL_FreeSurface(surf);
            if (circleTex) {
                SDL_SetTextureBlendMode(circleTex, SDL_BLENDMODE_BLEND);
                gMaskCache[key] = circleTex;
            }
        }
    }

    SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
    SDL_Rect center{x, y + rad, w, h - 2 * rad};
    if (center.h > 0) SDL_RenderFillRect(r, &center);
    SDL_Rect topBar{x + rad, y, w - 2 * rad, rad};
    if (topBar.w > 0) SDL_RenderFillRect(r, &topBar);
    SDL_Rect botBar{x + rad, y + h - rad, w - 2 * rad, rad};
    if (botBar.w > 0) SDL_RenderFillRect(r, &botBar);

    if (circleTex) {
        SDL_SetTextureColorMod(circleTex, col.r, col.g, col.b);
        SDL_SetTextureAlphaMod(circleTex, col.a);
        SDL_Rect sTL{0, 0, rad, rad}, dTL{x, y, rad, rad};
        SDL_Rect sTR{rad, 0, rad, rad}, dTR{x + w - rad, y, rad, rad};
        SDL_Rect sBL{0, rad, rad, rad}, dBL{x, y + h - rad, rad, rad};
        SDL_Rect sBR{rad, rad, rad, rad}, dBR{x + w - rad, y + h - rad, rad, rad};
        SDL_RenderCopy(r, circleTex, &sTL, &dTL);
        SDL_RenderCopy(r, circleTex, &sTR, &dTR);
        SDL_RenderCopy(r, circleTex, &sBL, &dBL);
        SDL_RenderCopy(r, circleTex, &sBR, &dBR);
    }
}

void drawStyledBox(SDL_Renderer* r, int x, int y, int w, int h, int cornerMode, SDL_Color col) {
    if (cornerMode == 2) {
        SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
        SDL_Rect rect{x, y, w, h};
        SDL_RenderFillRect(r, &rect);
        return;
    }
    if (w > h * 2 || h > w * 2 || std::min(w, h) > 96) {
        drawRoundedBox(r, x, y, w, h, (cornerMode == 0) ? 16 : 12, col);
        return;
    }
    SDL_Texture* mask = getWhiteBoxMask(r, w, h, cornerMode);
    if (!mask) {
        SDL_SetRenderDrawColor(r, col.r, col.g, col.b, col.a);
        SDL_Rect rect{x, y, w, h};
        SDL_RenderFillRect(r, &rect);
        return;
    }
    SDL_SetTextureColorMod(mask, col.r, col.g, col.b);
    SDL_SetTextureAlphaMod(mask, col.a);
    SDL_Rect dst{x, y, w, h};
    SDL_RenderCopy(r, mask, nullptr, &dst);
}

SDL_Texture* getAvatarTexture(SDL_Renderer* r, const std::string& filePath, int size, int cornerMode) {
    if (filePath.empty()) return nullptr;
    std::string key = filePath + "_" + std::to_string(size) + "_" + std::to_string(cornerMode);
    auto it = gAvatarCache.find(key);
    if (it != gAvatarCache.end()) return it->second;

    SDL_Surface* raw = IMG_Load(filePath.c_str());
    if (!raw) {
        gAvatarCache[key] = nullptr;
        return nullptr;
    }
    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(raw, SDL_PIXELFORMAT_RGBA8888, 0);
    SDL_FreeSurface(raw);
    if (!rgba) {
        gAvatarCache[key] = nullptr;
        return nullptr;
    }

    SDL_Surface* scaled = SDL_CreateRGBSurfaceWithFormat(0, size, size, 32, SDL_PIXELFORMAT_RGBA8888);
    if (!scaled) {
        SDL_FreeSurface(rgba);
        return nullptr;
    }
    SDL_BlitScaled(rgba, nullptr, scaled, nullptr);
    SDL_FreeSurface(rgba);

    if (cornerMode != 2) {
        float rad = radiusForMode(size, size, cornerMode);
        uint32_t* px = static_cast<uint32_t*>(scaled->pixels);
        int pitchW = scaled->pitch / 4;
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                uint8_t cr, cg, cb, ca;
                SDL_GetRGBA(px[y * pitchW + x], scaled->format, &cr, &cg, &cb, &ca);
                uint8_t ma = computeCornerAlpha(x, y, size, size, rad);
                uint8_t outA = static_cast<uint8_t>((static_cast<uint32_t>(ca) * ma) / 255);
                px[y * pitchW + x] = SDL_MapRGBA(scaled->format, cr, cg, cb, outA);
            }
        }
    }

    SDL_Texture* tex = SDL_CreateTextureFromSurface(r, scaled);
    SDL_FreeSurface(scaled);
    if (tex) SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    gAvatarCache[key] = tex;
    return tex;
}

CachedTex getMediaTexture(SDL_Renderer* r, const std::string& filePath) {
    if (filePath.empty()) return {};
    auto it = gMediaCache.find(filePath);
    if (it != gMediaCache.end()) return it->second;

    SDL_Surface* surf = IMG_Load(filePath.c_str());
    if (!surf) {
        gMediaCache[filePath] = {};
        return {};
    }
    CachedTex ct;
    ct.w = surf->w;
    ct.h = surf->h;
    ct.tex = SDL_CreateTextureFromSurface(r, surf);
    SDL_FreeSurface(surf);
    if (ct.tex) SDL_SetTextureBlendMode(ct.tex, SDL_BLENDMODE_BLEND);
    gMediaCache[filePath] = ct;
    return ct;
}
