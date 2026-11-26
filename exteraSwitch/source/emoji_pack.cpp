#include "emoji_pack.hpp"
#include "emoji_table.hpp"
#include "emoji_pack_bin.h"
#include "logger.hpp"

#include <webp/decode.h>
#include <zlib.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <unordered_map>
#include <vector>

namespace {
constexpr uint32_t kHeaderSize = 32;
constexpr uint32_t kEntrySize = 20;
constexpr int kSide = 64;
constexpr int kPixels = kSide * kSide;
constexpr uint16_t kNoMask = 0xFFFF;

enum EpkCodec {
    CODEC_DEFLATE = 0,
    CODEC_INDEX_WEBP = 1,
    CODEC_RGBA_WEBP = 2,
    CODEC_FULL_IMAGE = 3,
    CODEC_MAP_REFERENCE = 4
};

const uint8_t* gData = nullptr;
uint32_t gSize = 0;
uint32_t gCount = 0;
uint32_t gEmojiCount = 0;
bool gValid = false;

constexpr int kRootCacheSize = 8;
int gRootIds[kRootCacheSize];
uint64_t gRootAges[kRootCacheSize];
std::array<uint8_t, kPixels> gRootMaps[kRootCacheSize];
uint64_t gAge = 0;

std::unordered_map<uint16_t, SDL_Texture*> gTexCache;

inline uint8_t rdU8(uint32_t off) {
    return gData[off];
}

inline uint16_t rdU16(uint32_t off) {
    return static_cast<uint16_t>(gData[off]) | (static_cast<uint16_t>(gData[off + 1]) << 8);
}

inline uint32_t rdU32(uint32_t off) {
    return static_cast<uint32_t>(gData[off]) |
           (static_cast<uint32_t>(gData[off + 1]) << 8) |
           (static_cast<uint32_t>(gData[off + 2]) << 16) |
           (static_cast<uint32_t>(gData[off + 3]) << 24);
}

inline uint32_t entryOff(int rec) {
    return kHeaderSize + static_cast<uint32_t>(rec) * kEntrySize;
}

int findRecord(uint16_t key, int first, int end) {
    int low = first;
    int high = end - 1;
    while (low <= high) {
        int mid = low + ((high - low) >> 1);
        uint16_t val = rdU16(entryOff(mid));
        if (val < key) low = mid + 1;
        else if (val > key) high = mid - 1;
        else return mid;
    }
    return -1;
}

int sourceIndex(int i, int transform) {
    int x = i & 63;
    int y = i >> 6;
    if (transform & 1) x = 63 - x;
    if (transform & 2) y = 63 - y;
    return (transform & 4) ? ((x << 6) | y) : ((y << 6) | x);
}

uint32_t paletteLength(uint32_t e) {
    if ((rdU8(e + 18) & 128) != 0) {
        uint32_t len = rdU16(rdU32(e + 4));
        return len + 2;
    }
    uint32_t n = static_cast<uint32_t>(rdU16(e + 14)) * (rdU8(e + 18) & 127);
    return (rdU8(e + 19) & 1) ? ((n * 7 + 7) / 8) : n;
}

bool inflateRaw(const uint8_t* src, uint32_t srcLen, uint8_t* dst, uint32_t dstLen) {
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
    zs.next_in = const_cast<Bytef*>(src);
    zs.avail_in = srcLen;
    zs.next_out = dst;
    zs.avail_out = dstLen;
    int rc = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    return (rc == Z_STREAM_END || zs.total_out == dstLen);
}

bool decodeWebpPayload(const uint8_t* payload, uint32_t len, bool rawVp8l, uint32_t* outArgb) {
    const uint8_t* src = payload;
    uint32_t srcLen = len;
    std::vector<uint8_t> wrapped;
    if (rawVp8l) {
        uint32_t pad = len & 1;
        wrapped.resize(20 + len + pad, 0);
        uint32_t riffSz = 12 + len + pad;
        std::memcpy(wrapped.data() + 0, "RIFF", 4);
        wrapped[4] = riffSz & 0xFF; wrapped[5] = (riffSz >> 8) & 0xFF;
        wrapped[6] = (riffSz >> 16) & 0xFF; wrapped[7] = (riffSz >> 24) & 0xFF;
        std::memcpy(wrapped.data() + 8, "WEBP", 4);
        std::memcpy(wrapped.data() + 12, "VP8L", 4);
        wrapped[16] = len & 0xFF; wrapped[17] = (len >> 8) & 0xFF;
        wrapped[18] = (len >> 16) & 0xFF; wrapped[19] = (len >> 24) & 0xFF;
        std::memcpy(wrapped.data() + 20, payload, len);
        src = wrapped.data();
        srcLen = static_cast<uint32_t>(wrapped.size());
    }
    int w = 0, h = 0;
    uint8_t* bgra = WebPDecodeBGRA(src, srcLen, &w, &h);
    if (!bgra) return false;
    if (w == kSide && h == kSide) {
        std::memcpy(outArgb, bgra, kPixels * 4);
    }
    WebPFree(bgra);
    return (w == kSide && h == kSide);
}

bool decodeIndices(int rec, uint8_t* result);

const uint8_t* getRootMap(int rec) {
    int slot = 0;
    for (int i = 0; i < kRootCacheSize; ++i) {
        if (gRootIds[i] == rec) {
            gRootAges[i] = ++gAge;
            return gRootMaps[i].data();
        }
        if (gRootAges[i] < gRootAges[slot]) slot = i;
    }
    gRootIds[slot] = -1;
    if (!decodeIndices(rec, gRootMaps[slot].data())) return nullptr;
    gRootIds[slot] = rec;
    gRootAges[slot] = ++gAge;
    return gRootMaps[slot].data();
}

bool decodeIndices(int rec, uint8_t* result) {
    uint32_t e = entryOff(rec);
    uint8_t pred = rdU8(e + 17);
    const uint8_t* a = nullptr;
    const uint8_t* b = nullptr;
    uint16_t aColors = 0, bColors = 0;
    if (pred != 0) {
        int aId = rdU16(e + 10);
        a = getRootMap(aId);
        if (!a) return false;
        aColors = rdU16(entryOff(aId) + 14);
        if (pred == 3 || pred == 5 || pred == 6) {
            int bId = rdU16(e + 12);
            b = getRootMap(bId);
            if (!b) return false;
            bColors = rdU16(entryOff(bId) + 14);
        }
    }
    int aTr = (rdU8(e + 19) >> 1) & 7;
    int bTr = (rdU8(e + 19) >> 4) & 7;
    if (pred == 4) {
        for (int i = 0; i < kPixels; ++i) result[i] = a[sourceIndex(i, aTr)];
        return true;
    }

    uint32_t lutLen = aColors + bColors;
    uint32_t palLen = paletteLength(e);
    uint32_t off = rdU32(e + 4) + palLen;
    uint32_t len = rdU16(e + 8) - palLen;
    int cut = 32;
    if (pred == 5 || pred == 6) {
        if (len < 2) return false;
        cut = rdU8(off++);
        len--;
    }

    std::vector<uint8_t> dec(lutLen + kPixels);
    if (rdU8(e + 16) == CODEC_DEFLATE) {
        if (!inflateRaw(gData + off, len, dec.data(), lutLen + kPixels)) return false;
        std::memcpy(result, dec.data() + lutLen, kPixels);
    } else {
        if (len <= lutLen) return false;
        std::memcpy(dec.data(), gData + off, lutLen);
        uint32_t tmpArgb[kPixels];
        if (!decodeWebpPayload(gData + off + lutLen, len - lutLen, true, tmpArgb)) return false;
        for (int i = 0; i < kPixels; ++i) result[i] = static_cast<uint8_t>(tmpArgb[i] & 0xFF);
    }

    if (pred == 1 || pred == 2) {
        for (int i = 0; i < kPixels; ++i) {
            uint8_t idx = a[sourceIndex(i, aTr)];
            if (idx >= aColors) return false;
            uint8_t p = dec[idx];
            result[i] = (pred == 1) ? static_cast<uint8_t>(result[i] ^ p)
                                    : static_cast<uint8_t>(result[i] + p);
        }
    } else if (pred == 3 || pred == 5 || pred == 6) {
        for (int i = 0; i < kPixels; ++i) {
            bool left = (pred == 6) ? ((i >> 6) < cut) : ((i & 63) < cut);
            uint8_t idx = left ? a[sourceIndex(i, aTr)] : b[sourceIndex(i, bTr)];
            if (idx >= (left ? aColors : bColors)) return false;
            uint8_t p = dec[(left ? 0 : aColors) + idx];
            result[i] = static_cast<uint8_t>(result[i] + p);
        }
    }
    return true;
}

bool decodePixels(int rec, uint32_t* outArgb) {
    uint32_t e = entryOff(rec);
    uint32_t off = rdU32(e + 4);
    uint32_t len = rdU16(e + 8);
    uint8_t codec = rdU8(e + 16);
    if (codec == CODEC_RGBA_WEBP || codec == CODEC_FULL_IMAGE) {
        return decodeWebpPayload(gData + off, len, codec == CODEC_RGBA_WEBP, outArgb);
    }

    uint8_t indices[kPixels];
    if (!decodeIndices(rec, indices)) return false;

    uint16_t colors = rdU16(e + 14);
    uint8_t channels = rdU8(e + 18) & 127;
    bool compPal = (rdU8(e + 18) & 128) != 0;
    bool sevenBit = (rdU8(e + 19) & 1) != 0;
    uint32_t components = static_cast<uint32_t>(colors) * channels;

    std::vector<uint8_t> decPal;
    const uint8_t* srcPal = gData + off;
    if (compPal) {
        uint32_t compLen = paletteLength(e) - 2;
        uint32_t expLen = sevenBit ? ((components * 7 + 7) / 8) : components;
        decPal.resize(expLen + 4, 0);
        if (!inflateRaw(gData + off + 2, compLen, decPal.data(), expLen)) return false;
        srcPal = decPal.data();
    }

    std::vector<uint8_t> palBytes(components + 4, 0);
    if (sevenBit) {
        for (uint32_t i = 0; i < components; ++i) {
            uint32_t bit = i * 7;
            uint32_t shift = bit & 7;
            uint32_t pos = bit >> 3;
            uint32_t v = srcPal[pos] >> shift;
            if (shift > 1) v |= static_cast<uint32_t>(srcPal[pos + 1]) << (8 - shift);
            v &= 127;
            palBytes[i] = static_cast<uint8_t>((v << 1) | (v >> 6));
        }
    } else if (components > 0) {
        std::memcpy(palBytes.data(), srcPal, components);
    }

    uint32_t pal[256] = {};
    uint32_t cur = 0;
    for (uint16_t i = 0; i < colors; ++i) {
        if (channels == 0) {
            pal[i] = 0xFF000000u | (static_cast<uint32_t>(i) * 0x010101u);
        } else if (channels == 1) {
            uint32_t v = palBytes[cur++];
            pal[i] = 0xFF000000u | (v * 0x010101u);
        } else {
            uint32_t cr = palBytes[cur++];
            uint32_t cg = palBytes[cur++];
            uint32_t cb = palBytes[cur++];
            uint32_t ca = (channels == 4) ? palBytes[cur++] : 255u;
            pal[i] = (ca << 24) | (cr << 16) | (cg << 8) | cb;
        }
    }

    for (int i = 0; i < kPixels; ++i) {
        uint8_t idx = indices[i];
        if (idx >= colors) return false;
        outArgb[i] = pal[idx];
    }
    return true;
}

bool lookupExactEmoji(const std::string& key, uint16_t& outPackId) {
    constexpr size_t N = sizeof(kEmojiTable) / sizeof(kEmojiTable[0]);
    size_t lo = 0, hi = N;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int cmp = std::memcmp(kEmojiTable[mid].utf8, key.data(), std::min<size_t>(kEmojiTable[mid].len, key.size()));
        if (cmp == 0) {
            if (kEmojiTable[mid].len == key.size()) {
                outPackId = kEmojiTable[mid].packId;
                return true;
            }
            cmp = (kEmojiTable[mid].len < key.size()) ? -1 : 1;
        }
        if (cmp < 0) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

size_t utf8CharLen(const std::string& s, size_t pos) {
    if (pos >= s.size()) return 0;
    unsigned char b = static_cast<unsigned char>(s[pos]);
    if ((b & 0x80) == 0) return 1;
    if ((b & 0xE0) == 0xC0) return std::min<size_t>(2, s.size() - pos);
    if ((b & 0xF0) == 0xE0) return std::min<size_t>(3, s.size() - pos);
    if ((b & 0xF8) == 0xF0) return std::min<size_t>(4, s.size() - pos);
    return 1;
}
} // namespace

bool emojiPackInit() {
    gData = emoji_pack_bin;
    gSize = static_cast<uint32_t>(emoji_pack_bin_size);
    if (gSize < kHeaderSize || rdU32(0) != 0x334B5045u) {
        LOG_ERR("EMOJI", "Invalid emoji.pack magic");
        return false;
    }
    gCount = rdU32(16);
    gEmojiCount = rdU32(20);
    for (int i = 0; i < kRootCacheSize; ++i) {
        gRootIds[i] = -1;
        gRootAges[i] = 0;
    }
    gValid = (gCount > 0 && gEmojiCount <= gCount && kHeaderSize + gCount * kEntrySize <= gSize);
    LOG_INFO("EMOJI", "Loaded EPK3 emoji.pack (valid=%d, entries=%u, emojis=%u)", gValid ? 1 : 0, gCount, gEmojiCount);
    return gValid;
}

void emojiPackShutdown() {
    for (auto& kv : gTexCache) {
        if (kv.second) SDL_DestroyTexture(kv.second);
    }
    gTexCache.clear();
}

bool matchEmojiAt(const std::string& utf8, size_t pos, size_t& outConsumed, uint16_t& outPackId) {
    if (!gValid || pos >= utf8.size()) return false;
    // Quick ASCII fast-reject (except digits/#/* followed by U+FE0F/U+20E3 keycaps)
    unsigned char first = static_cast<unsigned char>(utf8[pos]);
    if (first < 0x80) {
        bool maybeKeycap = ((first >= '0' && first <= '9') || first == '#' || first == '*');
        if (!maybeKeycap) return false;
        if (pos + 2 >= utf8.size()) return false;
    }

    // Collect up to 10 UTF-8 codepoints for ZWJ/flag/skin-tone/keycap sequences
    size_t cpEnds[10];
    int cpCount = 0;
    size_t cur = pos;
    while (cur < utf8.size() && cpCount < 10) {
        size_t cl = utf8CharLen(utf8, cur);
        if (cl == 0) break;
        cur += cl;
        cpEnds[cpCount++] = cur;
    }

    for (int k = cpCount; k >= 1; --k) {
        size_t endPos = cpEnds[k - 1];
        std::string raw = utf8.substr(pos, endPos - pos);
        if (lookupExactEmoji(raw, outPackId)) {
            outConsumed = endPos - pos;
            return true;
        }
        // Strip U+FE0F (ef b8 8f) and U+FE0E (ef b8 8e)
        std::string norm;
        norm.reserve(raw.size());
        for (size_t i = 0; i < raw.size();) {
            if (i + 3 <= raw.size() && static_cast<uint8_t>(raw[i]) == 0xEF &&
                static_cast<uint8_t>(raw[i + 1]) == 0xB8 &&
                (static_cast<uint8_t>(raw[i + 2]) == 0x8F || static_cast<uint8_t>(raw[i + 2]) == 0x8E)) {
                i += 3;
            } else {
                norm.push_back(raw[i++]);
            }
        }
        if (!norm.empty() && norm.size() != raw.size() && lookupExactEmoji(norm, outPackId)) {
            outConsumed = endPos - pos;
            return true;
        }
    }
    return false;
}

SDL_Texture* getEmojiTexture(SDL_Renderer* r, uint16_t packId) {
    if (!gValid) return nullptr;
    auto it = gTexCache.find(packId);
    if (it != gTexCache.end()) return it->second;

    int rec = findRecord(packId, 0, static_cast<int>(gEmojiCount));
    if (rec < 0) {
        gTexCache[packId] = nullptr;
        return nullptr;
    }

    uint32_t outPixels[kPixels];
    if (!decodePixels(rec, outPixels)) {
        gTexCache[packId] = nullptr;
        return nullptr;
    }
    uint16_t maskId = rdU16(entryOff(rec) + 2);
    if (maskId != kNoMask) {
        int mrec = findRecord(maskId, static_cast<int>(gEmojiCount), static_cast<int>(gCount));
        if (mrec >= 0) {
            uint32_t maskPixels[kPixels];
            if (decodePixels(mrec, maskPixels)) {
                for (int i = 0; i < kPixels; ++i) {
                    uint32_t c = outPixels[i];
                    uint32_t alpha = (((c >> 24) & 0xFFu) * (maskPixels[i] & 0xFFu) + 127u) / 255u;
                    outPixels[i] = (c & 0x00FFFFFFu) | (alpha << 24);
                }
            }
        }
    }

    SDL_Texture* tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, kSide, kSide);
    if (tex) {
        SDL_UpdateTexture(tex, nullptr, outPixels, kSide * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    }
    if (gTexCache.size() > 600) {
        // Evict one old entry occasionally to keep GPU memory bounded
        auto first = gTexCache.begin();
        if (first->second) SDL_DestroyTexture(first->second);
        gTexCache.erase(first);
    }
    gTexCache[packId] = tex;
    return tex;
}
