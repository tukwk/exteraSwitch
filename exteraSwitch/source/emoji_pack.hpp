#pragma once
#include <SDL2/SDL.h>
#include <cstdint>
#include <string>

bool emojiPackInit();
void emojiPackShutdown();

// Match longest emoji UTF-8 sequence starting at `pos` (handles optional U+FE0F / skin-tone fallback).
// Returns true and sets outConsumed (bytes) and outPackId if found in kEmojiTable.
bool matchEmojiAt(const std::string& utf8, size_t pos, size_t& outConsumed, uint16_t& outPackId);

// Decode and cache 64x64 RGBA SDL_Texture for a packId from embedded exteraGram emoji.pack.
SDL_Texture* getEmojiTexture(SDL_Renderer* r, uint16_t packId);
