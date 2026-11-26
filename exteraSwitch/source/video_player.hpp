#pragma once
#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>
#include <string>
#include "mtproto.hpp"
#include "theme.hpp"

// Streams a Telegram video directly from MTProto (upload.getFile via AVIOContext)
// without saving the video file to disk or buffering the full file in RAM.
// Supports Pause, Seek (+/-5s & touch progress bar), and Audio playback.
bool playStreamingVideo(SDL_Renderer* r, TTF_Font* fontTitle, TTF_Font* fontRegular, TTF_Font* fontSmall,
                          const ThemePalette& pal, PadState* pad, MtprotoClient& mtproto,
                          const TgMessage& msg, std::string& outErr);
