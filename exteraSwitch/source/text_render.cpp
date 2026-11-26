#include "text_render.hpp"
#include "emoji_pack.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <unordered_map>
#include <vector>

namespace {
struct TextPiece {
    SDL_Texture* tex = nullptr;
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
};

struct EmojiPiece {
    uint16_t packId = 0;
    int x = 0;
    int y = 0;
    int size = 18;
};

struct RichLayout {
    int totalW = 0;
    int totalH = 0;
    std::vector<TextPiece> texts;
    std::vector<EmojiPiece> emojis;
};

struct SegToken {
    bool isEmoji = false;
    bool isSpace = false;
    bool isNewline = false;
    uint16_t packId = 0;
    std::string text;
    int width = 0;
};

std::unordered_map<std::string, RichLayout> gRichCache;
std::deque<std::string> gRichOrder;
constexpr size_t kMaxRichCache = 450;

uint32_t decodeUtf8Cp(const std::string& s, size_t pos, size_t& outLen) {
    if (pos >= s.size()) { outLen = 0; return 0; }
    unsigned char b = static_cast<unsigned char>(s[pos]);
    if (b < 0x80) { outLen = 1; return b; }
    if ((b & 0xE0) == 0xC0 && pos + 1 < s.size()) {
        outLen = 2;
        return ((b & 0x1F) << 6) | (static_cast<unsigned char>(s[pos + 1]) & 0x3F);
    }
    if ((b & 0xF0) == 0xE0 && pos + 2 < s.size()) {
        outLen = 3;
        return ((b & 0x0F) << 12) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 2]) & 0x3F);
    }
    if ((b & 0xF8) == 0xF0 && pos + 3 < s.size()) {
        outLen = 4;
        return ((b & 0x07) << 18) |
               ((static_cast<unsigned char>(s[pos + 1]) & 0x3F) << 12) |
               ((static_cast<unsigned char>(s[pos + 2]) & 0x3F) << 6) |
               (static_cast<unsigned char>(s[pos + 3]) & 0x3F);
    }
    outLen = 1;
    return '?';
}

bool isIgnoredFormatCp(uint32_t cp) {
    return cp == 0xFE0E || cp == 0xFE0F || cp == 0x200B || cp == 0x200C || cp == 0x200D ||
           (cp >= 0x1F3FB && cp <= 0x1F3FF);
}

int measureTextWidth(TTF_Font* font, const std::string& s) {
    if (!font || s.empty()) return 0;
    int w = 0, h = 0;
    if (TTF_SizeUTF8(font, s.c_str(), &w, &h) == 0) return w;
    return static_cast<int>(s.size() * 9);
}

std::string makeCacheKey(TTF_Font* font, SDL_Color c, int maxW, const std::string& text) {
    std::string k;
    k.reserve(32 + text.size());
    k.append(reinterpret_cast<const char*>(&font), sizeof(font));
    k.push_back(static_cast<char>(c.r));
    k.push_back(static_cast<char>(c.g));
    k.push_back(static_cast<char>(c.b));
    k.push_back(static_cast<char>(c.a));
    k.append(reinterpret_cast<const char*>(&maxW), sizeof(maxW));
    k.push_back('|');
    k.append(text);
    return k;
}

void freeLayout(RichLayout& lay) {
    for (auto& tp : lay.texts) {
        if (tp.tex) SDL_DestroyTexture(tp.tex);
    }
    lay.texts.clear();
    lay.emojis.clear();
}

const RichLayout& getOrBuildLayout(SDL_Renderer* r, TTF_Font* font, const std::string& text,
                                   SDL_Color color, int maxW) {
    static RichLayout kEmpty;
    if (!font || text.empty()) return kEmpty;

    std::string key = makeCacheKey(font, color, maxW, text);
    auto it = gRichCache.find(key);
    if (it != gRichCache.end()) return it->second;

    if (gRichOrder.size() >= kMaxRichCache) {
        const std::string& oldKey = gRichOrder.front();
        auto oit = gRichCache.find(oldKey);
        if (oit != gRichCache.end()) {
            freeLayout(oit->second);
            gRichCache.erase(oit);
        }
        gRichOrder.pop_front();
    }

    int fontH = std::max(12, TTF_FontHeight(font));
    int emojiSz = std::max(14, fontH - 2);
    int lineStep = fontH + 2;

    // 1. Tokenize into newline / space / emoji / word
    std::vector<SegToken> tokens;
    std::string curWord;
    auto flushWord = [&]() {
        if (!curWord.empty()) {
            SegToken t;
            t.text = std::move(curWord);
            t.width = measureTextWidth(font, t.text);
            tokens.push_back(std::move(t));
            curWord.clear();
        }
    };

    for (size_t i = 0; i < text.size();) {
        char ch = text[i];
        if (ch == '\r') { ++i; continue; }
        if (ch == '\n') {
            flushWord();
            SegToken t;
            t.isNewline = true;
            tokens.push_back(std::move(t));
            ++i;
            continue;
        }
        if (ch == ' ' || ch == '\t') {
            flushWord();
            SegToken t;
            t.isSpace = true;
            t.text = " ";
            t.width = measureTextWidth(font, " ");
            tokens.push_back(std::move(t));
            ++i;
            continue;
        }

        size_t emConsumed = 0;
        uint16_t packId = 0;
        if (matchEmojiAt(text, i, emConsumed, packId)) {
            flushWord();
            SegToken t;
            t.isEmoji = true;
            t.packId = packId;
            t.width = emojiSz + 2;
            tokens.push_back(std::move(t));
            i += emConsumed;
            continue;
        }

        size_t cpLen = 0;
        uint32_t cp = decodeUtf8Cp(text, i, cpLen);
        if (cpLen == 0) break;
        if (!isIgnoredFormatCp(cp)) {
            if (cp < 0x80 || TTF_GlyphIsProvided32(font, cp) != 0) {
                curWord.append(text, i, cpLen);
            }
        }
        i += cpLen;
    }
    flushWord();

    // 2. Wrap tokens into visual lines
    struct LineItem {
        bool isEmoji = false;
        uint16_t packId = 0;
        std::string text;
        int w = 0;
    };
    std::vector<std::vector<LineItem>> lines(1);
    int curX = 0;

    auto newLine = [&]() {
        lines.emplace_back();
        curX = 0;
    };

    for (const auto& tok : tokens) {
        if (tok.isNewline) {
            newLine();
            continue;
        }
        if (tok.isSpace) {
            if (lines.back().empty()) continue; // avoid leading spaces on wrapped line
            if (maxW > 0 && curX + tok.width > maxW) {
                newLine();
                continue;
            }
            lines.back().push_back({false, 0, tok.text, tok.width});
            curX += tok.width;
            continue;
        }
        if (tok.isEmoji) {
            if (maxW > 0 && curX > 0 && curX + tok.width > maxW) {
                newLine();
            }
            lines.back().push_back({true, tok.packId, "", tok.width});
            curX += tok.width;
            continue;
        }
        // Regular text word: wrap onto next line if needed, or force-split long URL/word
        if (maxW > 0 && curX > 0 && curX + tok.width > maxW) {
            newLine();
        }
        if (maxW > 0 && tok.width > maxW) {
            std::string chunk;
            int chunkW = 0;
            for (size_t p = 0; p < tok.text.size();) {
                size_t cl = 0;
                decodeUtf8Cp(tok.text, p, cl);
                if (cl == 0) break;
                std::string next = chunk + tok.text.substr(p, cl);
                int nw = measureTextWidth(font, next);
                if (nw > maxW && !chunk.empty()) {
                    lines.back().push_back({false, 0, chunk, chunkW});
                    curX += chunkW;
                    newLine();
                    chunk = tok.text.substr(p, cl);
                    chunkW = measureTextWidth(font, chunk);
                } else {
                    chunk = std::move(next);
                    chunkW = nw;
                }
                p += cl;
            }
            if (!chunk.empty()) {
                lines.back().push_back({false, 0, chunk, chunkW});
                curX += chunkW;
            }
        } else {
            lines.back().push_back({false, 0, tok.text, tok.width});
            curX += tok.width;
        }
    }

    // 3. Build cached textures for each merged text run & emoji positions
    RichLayout lay;
    int maxLineW = 0;
    int y = 0;
    for (const auto& line : lines) {
        int lx = 0;
        std::string runStr;
        int runStartX = 0;

        auto flushRun = [&]() {
            if (runStr.empty()) return;
            SDL_Surface* surf = TTF_RenderUTF8_Blended(font, runStr.c_str(), color);
            if (surf) {
                SDL_Texture* tex = SDL_CreateTextureFromSurface(r, surf);
                if (tex) {
                    lay.texts.push_back({tex, runStartX, y, surf->w, surf->h});
                }
                lx = runStartX + surf->w;
                SDL_FreeSurface(surf);
            } else {
                lx = runStartX + measureTextWidth(font, runStr);
            }
            runStr.clear();
        };

        for (const auto& item : line) {
            if (item.isEmoji) {
                flushRun();
                int ey = y + std::max(0, (fontH - emojiSz) / 2);
                lay.emojis.push_back({item.packId, lx + 1, ey, emojiSz});
                lx += item.w;
            } else {
                if (runStr.empty()) runStartX = lx;
                runStr += item.text;
                lx += item.w;
            }
        }
        flushRun();
        maxLineW = std::max(maxLineW, lx);
        y += lineStep;
    }

    lay.totalW = maxLineW;
    lay.totalH = std::max(lineStep, y);

    gRichOrder.push_back(key);
    auto res = gRichCache.emplace(std::move(key), std::move(lay));
    return res.first->second;
}
} // namespace

void measureRichText(SDL_Renderer* r, TTF_Font* font, const std::string& text,
                     SDL_Color color, int maxW, int& outW, int& outH) {
    const RichLayout& lay = getOrBuildLayout(r, font, text, color, maxW);
    outW = lay.totalW;
    outH = lay.totalH;
}

int drawRichText(SDL_Renderer* r, TTF_Font* font, const std::string& text,
                 int x, int y, SDL_Color color, int maxW) {
    const RichLayout& lay = getOrBuildLayout(r, font, text, color, maxW);
    for (const auto& tp : lay.texts) {
        SDL_Rect dst{x + tp.x, y + tp.y, tp.w, tp.h};
        SDL_RenderCopy(r, tp.tex, nullptr, &dst);
    }
    for (const auto& ep : lay.emojis) {
        SDL_Texture* etex = getEmojiTexture(r, ep.packId);
        if (etex) {
            SDL_Rect dst{x + ep.x, y + ep.y, ep.size, ep.size};
            SDL_RenderCopy(r, etex, nullptr, &dst);
        }
    }
    return lay.totalH;
}

void clearRichTextCache() {
    for (auto& kv : gRichCache) {
        freeLayout(kv.second);
    }
    gRichCache.clear();
    gRichOrder.clear();
}
