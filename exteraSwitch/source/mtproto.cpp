#include "mtproto.hpp"
#include "logger.hpp"
#include "tl_schema.hpp"

#include <switch.h>
#include <zlib.h>
#include <algorithm>
#include <unordered_map>
#include <sys/stat.h>
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <mbedtls/aes.h>
#include <mbedtls/bignum.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <mbedtls/rsa.h>
#include <mbedtls/sha1.h>
#include <mbedtls/sha256.h>

namespace {

// Official Telegram RSA-2048 public key modulus (fingerprint 0xd09d1d85de64fd85, from exteraGram Handshake.cpp)
constexpr uint64_t kTelegramRsaFingerprint = 0xd09d1d85de64fd85ULL;
constexpr const char* kTelegramRsaModulusHex =
    "e8bb3305c0b52c6cf2afdf7637313489e63e05268e5badb601af417786472e5f"
    "93b85438968e20e6729a301c0afc121bf7151f834436f7fda680847a66bf64ac"
    "cec78ee21c0b316f0edafe2f41908da7bd1f4a5107638eeb67040ace472a14f9"
    "0d9f7c2b7def99688ba3073adb5750bb02964902a359fe745d8170e36876d4fd"
    "8a5d41b2a76cbff9a13267eb9580b2d06d10357448d20d9da2191cb5d8c93982"
    "961cdfdeda629e37f1fb09a0722027696032fe61ed663db7a37f6f263d370f69"
    "db53a0dc0a1748bdaaff6209d5645485e6e001d1953255757e4b8e42813347b1"
    "1da6ab500fd0ace7e6dfa3736199ccaf9397ed0745a427dcfa6cd67bcb1acff3";

void randomBytes(uint8_t* out, size_t len) {
    if (R_FAILED(csrngGetRandomBytes(out, len))) {
        randomGet(out, len);
    }
}

void sha1Bytes(const uint8_t* data, size_t len, uint8_t out[20]) {
    mbedtls_sha1_ret(data, len, out);
}

void sha256Bytes(const uint8_t* data, size_t len, uint8_t out[32]) {
    mbedtls_sha256_ret(data, len, out, 0);
}

void srpSh(const uint8_t* data, size_t dataLen, const uint8_t* salt, size_t saltLen, uint8_t out[32]) {
    std::vector<uint8_t> buf(saltLen * 2 + dataLen);
    std::memcpy(buf.data(), salt, saltLen);
    std::memcpy(buf.data() + saltLen, data, dataLen);
    std::memcpy(buf.data() + saltLen + dataLen, salt, saltLen);
    sha256Bytes(buf.data(), buf.size(), out);
}

void pbkdf2HmacSha512(const uint8_t* pass, size_t passLen, const uint8_t* salt, size_t saltLen, uint32_t iters, uint8_t out[64]) {
    const mbedtls_md_info_t* md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA512);
    mbedtls_md_context_t ctx;
    mbedtls_md_init(&ctx);
    mbedtls_md_setup(&ctx, md, 1);

    std::vector<uint8_t> saltBlock(saltLen + 4);
    std::memcpy(saltBlock.data(), salt, saltLen);
    saltBlock[saltLen] = 0;
    saltBlock[saltLen + 1] = 0;
    saltBlock[saltLen + 2] = 0;
    saltBlock[saltLen + 3] = 1;

    uint8_t u[64], t[64];
    mbedtls_md_hmac_starts(&ctx, pass, passLen);
    mbedtls_md_hmac_update(&ctx, saltBlock.data(), saltBlock.size());
    mbedtls_md_hmac_finish(&ctx, u);
    std::memcpy(t, u, 64);

    for (uint32_t i = 1; i < iters; ++i) {
        mbedtls_md_hmac_starts(&ctx, pass, passLen);
        mbedtls_md_hmac_update(&ctx, u, 64);
        mbedtls_md_hmac_finish(&ctx, u);
        for (int j = 0; j < 64; ++j) t[j] ^= u[j];
    }
    std::memcpy(out, t, 64);
    mbedtls_md_free(&ctx);
}

void aes256Ige(const uint8_t* in, uint8_t* out, size_t len, const uint8_t key[32], uint8_t iv[32], bool encrypt) {
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    if (encrypt) {
        mbedtls_aes_setkey_enc(&aes, key, 256);
    } else {
        mbedtls_aes_setkey_dec(&aes, key, 256);
    }

    uint8_t iv1[16], iv2[16];
    std::memcpy(iv1, iv, 16);
    std::memcpy(iv2, iv + 16, 16);

    uint8_t block[16], xPrev[16], yPrev[16];
    if (encrypt) {
        std::memcpy(yPrev, iv1, 16);
        std::memcpy(xPrev, iv2, 16);
        for (size_t i = 0; i < len; i += 16) {
            uint8_t xCur[16];
            std::memcpy(xCur, in + i, 16);
            for (int j = 0; j < 16; ++j) block[j] = xCur[j] ^ yPrev[j];
            mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, block, out + i);
            for (int j = 0; j < 16; ++j) out[i + j] ^= xPrev[j];
            std::memcpy(xPrev, xCur, 16);
            std::memcpy(yPrev, out + i, 16);
        }
    } else {
        std::memcpy(xPrev, iv1, 16);
        std::memcpy(yPrev, iv2, 16);
        for (size_t i = 0; i < len; i += 16) {
            uint8_t yCur[16];
            std::memcpy(yCur, in + i, 16);
            for (int j = 0; j < 16; ++j) block[j] = yCur[j] ^ yPrev[j];
            mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_DECRYPT, block, out + i);
            for (int j = 0; j < 16; ++j) out[i + j] ^= xPrev[j];
            std::memcpy(xPrev, yCur, 16);
            std::memcpy(yPrev, out + i, 16);
        }
    }
    mbedtls_aes_free(&aes);
}

// TL Writer / Reader helpers
void writeU32(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(v & 0xFF);
    buf.push_back((v >> 8) & 0xFF);
    buf.push_back((v >> 16) & 0xFF);
    buf.push_back((v >> 24) & 0xFF);
}

void writeU64(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back((v >> (i * 8)) & 0xFF);
}

void writeBytes(std::vector<uint8_t>& buf, const uint8_t* data, size_t len) {
    if (len < 254) {
        buf.push_back(static_cast<uint8_t>(len));
        buf.insert(buf.end(), data, data + len);
        size_t total = 1 + len;
        while (total % 4 != 0) { buf.push_back(0); total++; }
    } else {
        buf.push_back(254);
        buf.push_back(len & 0xFF);
        buf.push_back((len >> 8) & 0xFF);
        buf.push_back((len >> 16) & 0xFF);
        buf.insert(buf.end(), data, data + len);
        size_t total = 4 + len;
        while (total % 4 != 0) { buf.push_back(0); total++; }
    }
}

void writeString(std::vector<uint8_t>& buf, const std::string& s) {
    writeBytes(buf, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t readU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8);
    return v;
}

bool readBytes(const std::vector<uint8_t>& buf, size_t& off, std::vector<uint8_t>& out) {
    if (off >= buf.size()) return false;
    size_t len = buf[off++];
    size_t hdr = 1;
    if (len == 254) {
        if (off + 3 > buf.size()) return false;
        len = static_cast<size_t>(buf[off]) |
              (static_cast<size_t>(buf[off + 1]) << 8) |
              (static_cast<size_t>(buf[off + 2]) << 16);
        off += 3;
        hdr = 4;
    }
    if (off + len > buf.size()) return false;
    out.assign(buf.begin() + off, buf.begin() + off + len);
    off += len;
    size_t pad = (4 - ((hdr + len) % 4)) % 4;
    off += pad;
    return off <= buf.size();
}

uint64_t mulMod64(uint64_t a, uint64_t b, uint64_t m) {
    return static_cast<uint64_t>((static_cast<unsigned __int128>(a) * b) % m);
}

uint64_t gcd64(uint64_t a, uint64_t b) {
    while (b) { uint64_t t = a % b; a = b; b = t; }
    return a;
}

uint64_t factorizePq(uint64_t n) {
    if (n % 2 == 0) return 2;
    for (uint64_t c = 1; c < 100; ++c) {
        uint64_t x = 2, y = 2, d = 1;
        while (d == 1) {
            x = (mulMod64(x, x, n) + c) % n;
            y = (mulMod64(y, y, n) + c) % n;
            y = (mulMod64(y, y, n) + c) % n;
            uint64_t diff = x > y ? x - y : y - x;
            d = gcd64(diff, n);
        }
        if (d != n) return d;
    }
    return 1;
}

bool sendAll(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recvAll(int fd, uint8_t* data, size_t len, int timeoutMs) {
    size_t recvd = 0;
    while (recvd < len) {
        struct pollfd pfd{fd, POLLIN, 0};
        int pr = ::poll(&pfd, 1, timeoutMs);
        if (pr <= 0) return false;
        ssize_t n = ::recv(fd, data + recvd, len - recvd, 0);
        if (n <= 0) return false;
        recvd += static_cast<size_t>(n);
    }
    return true;
}

void computeMtproto2Keys(const uint8_t authKey[256], const uint8_t msgKey[16], bool fromClient,
                         uint8_t aesKey[32], uint8_t aesIv[32]) {
    int x = fromClient ? 0 : 8;
    uint8_t bufA[52], shaA[32];
    std::memcpy(bufA, msgKey, 16);
    std::memcpy(bufA + 16, authKey + x, 36);
    sha256Bytes(bufA, 52, shaA);

    uint8_t bufB[52], shaB[32];
    std::memcpy(bufB, authKey + 40 + x, 36);
    std::memcpy(bufB + 36, msgKey, 16);
    sha256Bytes(bufB, 52, shaB);

    std::memcpy(aesKey, shaA, 8);
    std::memcpy(aesKey + 8, shaB + 8, 16);
    std::memcpy(aesKey + 24, shaA + 24, 8);

    std::memcpy(aesIv, shaB, 8);
    std::memcpy(aesIv + 8, shaA + 8, 16);
    std::memcpy(aesIv + 24, shaB + 24, 8);
}

bool gunzipBytes(const uint8_t* in, size_t inLen, std::vector<uint8_t>& out) {
    z_stream zs{};
    if (inflateInit2(&zs, 16 + MAX_WBITS) != Z_OK) return false;
    zs.next_in = const_cast<Bytef*>(in);
    zs.avail_in = static_cast<uInt>(inLen);
    out.clear();
    uint8_t buf[16384];
    int ret = Z_OK;
    do {
        zs.next_out = buf;
        zs.avail_out = sizeof(buf);
        ret = inflate(&zs, 0);
        if (out.size() < zs.total_out) {
            out.insert(out.end(), buf, buf + (zs.total_out - out.size()));
        }
    } while (ret == Z_OK);
    inflateEnd(&zs);
    return ret == Z_STREAM_END;
}

std::string formatTgTime(int32_t unixTime, bool showSeconds) {
    if (unixTime <= 0) return "";
    std::time_t t = static_cast<std::time_t>(unixTime);
    std::tm* tmVal = std::localtime(&t);
    if (!tmVal) return "";
    char buf[16];
    if (showSeconds) {
        std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tmVal->tm_hour, tmVal->tm_min, tmVal->tm_sec);
    } else {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", tmVal->tm_hour, tmVal->tm_min);
    }
    return std::string(buf);
}

std::string extractMsgText(const TlVal& msgObj) {
    if (msgObj.ctor == 0x7a800e0au) return "[Service event]";
    if (msgObj.ctor == 0x90a6ca84u) return "[Empty]";
    std::string text = msgObj.getStr("message");
    const TlVal* media = msgObj.getObj("media");
    if (media && media->ctor != 0x3ded6320u) {
        std::string tag = "[Media]";
        if (media->ctor == 0xe216eb63u) tag = "[Photo]";
        else if (media->ctor == 0x52d8ccd9u) tag = "[File/Media]";
        else if (media->ctor == 0x56e0d474u) tag = "[Location]";
        else if (media->ctor == 0x773f4e66u) tag = "[Poll]";
        else if (media->ctor == 0x70322949u) tag = "[Contact]";
        else if (media->ctor == 0xddf10c3bu) tag = text.empty() ? "[Link]" : "";
        if (!tag.empty()) {
            text = text.empty() ? tag : (tag + " " + text);
        }
    }
    if (text.empty()) text = "[Message]";
    return text;
}

std::string filterZalgoUtf8(const std::string& s) {
    // Strips excessive combining diacritical marks (exteraGram ZalgoFilter)
    std::string out;
    out.reserve(s.size());
    int combRun = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char b = static_cast<unsigned char>(s[i]);
        size_t len = 1;
        uint32_t cp = b;
        if ((b & 0xE0) == 0xC0 && i + 1 < s.size()) {
            len = 2;
            cp = ((b & 0x1F) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3F);
        } else if ((b & 0xF0) == 0xE0 && i + 2 < s.size()) {
            len = 3;
            cp = ((b & 0x0F) << 12) | ((static_cast<unsigned char>(s[i + 1]) & 0x3F) << 6) | (static_cast<unsigned char>(s[i + 2]) & 0x3F);
        } else if ((b & 0xF8) == 0xF0 && i + 3 < s.size()) {
            len = 4;
            cp = 0x10000;
        }
        bool isCombining = (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x0483 && cp <= 0x0489) || (cp >= 0xFE20 && cp <= 0xFE2F);
        if (isCombining) {
            combRun++;
            if (combRun <= 1) out.append(s, i, len);
        } else {
            combRun = 0;
            out.append(s, i, len);
        }
        i += len;
    }
    return out;
}

void extractMediaInfo(const TlVal& msgObj, TgMessage& tm) {
    const TlVal* media = msgObj.getObj("media");
    if (!media) return;
    if (media->ctor == 0xe216eb63u) { // messageMediaPhoto
        const TlVal* ph = media->getObj("photo");
        if (!ph || ph->ctor != 0xfb197a65u) return;
        tm.mediaKind = TgMediaKind::Photo;
        tm.mediaIsPhoto = true;
        tm.mediaId = ph->getInt("id");
        tm.mediaAccessHash = ph->getInt("access_hash");
        tm.mediaDcId = static_cast<int32_t>(ph->getInt("dc_id"));
        std::string fref = ph->getStr("file_reference");
        tm.mediaFileRef.assign(fref.begin(), fref.end());
        if (const auto* sizes = ph->getVec("sizes")) {
            std::string chosen;
            for (const auto& sz : *sizes) {
                if (sz.ctor == 0x75c78e60u || sz.ctor == 0xfa3efb95u || sz.ctor == 0x021e1ad6u) {
                    std::string t = sz.getStr("type");
                    if (t == "m") { chosen = "m"; break; }
                    if (t == "x" && chosen != "m") chosen = "x";
                    if (chosen.empty() && !t.empty()) chosen = t;
                }
            }
            tm.mediaThumbSize = chosen;
        }
        if (tm.mediaThumbSize.empty()) tm.mediaKind = TgMediaKind::None;
    } else if (media->ctor == 0x52d8ccd9u) { // messageMediaDocument
        const TlVal* doc = media->getObj("document");
        if (!doc || doc->ctor != 0x8fd4c4d8u) return;
        std::string mime = doc->getStr("mime_type");
        int64_t docSize = doc->getInt("size");
        bool isSticker = false;
        if (const auto* attrs = doc->getVec("attributes")) {
            for (const auto& a : *attrs) {
                if (a.ctor == 0x6319d612u) { isSticker = true; }
                if (a.ctor == 0x43c57c48u || a.ctor == 0xef02ce6u || a.ctor == 0x0d381762u) { // documentAttributeVideo
                    tm.hasVideo = true;
                    const TlVal* dv = a.get("duration");
                    if (dv) tm.videoDuration = (dv->kind == TlVal::K_F64) ? dv->f64 : static_cast<double>(dv->i64);
                }
            }
        }
        if (mime.rfind("video/", 0) == 0) tm.hasVideo = true;
        if (tm.hasVideo) tm.videoSizeBytes = docSize;

        tm.mediaIsPhoto = false;
        tm.mediaId = doc->getInt("id");
        tm.mediaAccessHash = doc->getInt("access_hash");
        tm.mediaDcId = static_cast<int32_t>(doc->getInt("dc_id"));
        std::string fref = doc->getStr("file_reference");
        tm.mediaFileRef.assign(fref.begin(), fref.end());

        if (isSticker && mime == "image/webp" && docSize > 0 && docSize <= 262144) {
            tm.mediaKind = TgMediaKind::Sticker;
            tm.mediaThumbSize = "";
        } else {
            if (const auto* thumbs = doc->getVec("thumbs")) {
                std::string chosen;
                for (const auto& sz : *thumbs) {
                    if (sz.ctor == 0x75c78e60u || sz.ctor == 0x021e1ad6u) {
                        std::string t = sz.getStr("type");
                        if (t == "m") { chosen = "m"; break; }
                        if (chosen.empty() && !t.empty()) chosen = t;
                    }
                }
                if (!chosen.empty()) {
                    tm.mediaKind = isSticker ? TgMediaKind::Sticker : (tm.hasVideo ? TgMediaKind::Video : TgMediaKind::Thumb);
                    tm.mediaThumbSize = chosen;
                }
            }
            if (tm.mediaKind == TgMediaKind::None && tm.hasVideo) {
                tm.mediaKind = TgMediaKind::Video;
            }
        }
    }
}

void writeInputPeer(std::vector<uint8_t>& out, const TgDialog& dlg) {
    if (dlg.isSelf) {
        writeU32(out, 0x7da07ec9u); // inputPeerSelf
    } else if (dlg.kind == PeerKind::User) {
        writeU32(out, 0xdde8a54cu); // inputPeerUser
        writeU64(out, static_cast<uint64_t>(dlg.id));
        writeU64(out, static_cast<uint64_t>(dlg.accessHash));
    } else if (dlg.kind == PeerKind::Chat) {
        writeU32(out, 0x35a95cb9u); // inputPeerChat
        writeU64(out, static_cast<uint64_t>(dlg.id));
    } else {
        writeU32(out, 0x27bcbbfcu); // inputPeerChannel
        writeU64(out, static_cast<uint64_t>(dlg.id));
        writeU64(out, static_cast<uint64_t>(dlg.accessHash));
    }
}

bool checkRpcErrorBytes(const std::vector<uint8_t>& resp, std::string& outErr) {
    if (resp.size() >= 8 && readU32(resp.data()) == 0x2144ca19u) {
        int32_t errCode = static_cast<int32_t>(readU32(resp.data() + 4));
        size_t off = 8;
        std::vector<uint8_t> errMsg;
        readBytes(resp, off, errMsg);
        outErr = "RPC_ERROR " + std::to_string(errCode) + ": " + std::string(errMsg.begin(), errMsg.end());
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return true;
    }
    return false;
}

constexpr const char* kSessionPath = "sdmc:/switch/exteraSwitch/session.dat";
constexpr uint32_t kSessionMagic = 0x45585331u; // EXS1

} // namespace

MtprotoClient::MtprotoClient() {
    randomBytes(reinterpret_cast<uint8_t*>(&sessionId_), sizeof(sessionId_));
}

MtprotoClient::~MtprotoClient() {
    disconnect();
}

void MtprotoClient::disconnect() {
    if (sock_ >= 0) {
        ::close(sock_);
        sock_ = -1;
    }
    abridgedInit_ = false;
    connectionInited_ = false;
    contentSeqNo_ = 0;
    randomBytes(reinterpret_cast<uint8_t*>(&sessionId_), sizeof(sessionId_));
}

int64_t MtprotoClient::nextMsgId() {
    uint64_t now = static_cast<uint64_t>(std::time(nullptr) + timeOffset_);
    uint64_t msgId = (now << 32) | ((static_cast<uint64_t>(seqNo_++) << 2) & 0xFFFFFFFCULL);
    return static_cast<int64_t>(msgId);
}

bool MtprotoClient::connectTcp(const std::string& host, int port, std::string& outErr) {
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%d", port);

    struct addrinfo* res = nullptr;
    int gai = ::getaddrinfo(host.c_str(), portStr, &hints, &res);
    if (gai != 0 || !res) {
        outErr = "DNS resolve failed for " + host;
        LOG_ERR("MTPROTO", "%s (gai=%d)", outErr.c_str(), gai);
        return false;
    }

    int fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ::freeaddrinfo(res);
        outErr = "socket() failed";
        LOG_ERR("MTPROTO", "%s (errno=%d)", outErr.c_str(), errno);
        return false;
    }

    int nodelay = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));

    // Non-blocking connect with 5s timeout so unreachable/firewalled hosts never freeze the UI
    int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    LOG_INFO("MTPROTO", "Connecting TCP to %s:%d (5s timeout)...", host.c_str(), port);
    int rc = ::connect(fd, res->ai_addr, res->ai_addrlen);
    if (rc != 0 && errno != EINPROGRESS) {
        ::close(fd);
        ::freeaddrinfo(res);
        outErr = "TCP connect failed to " + host + ":" + std::to_string(port);
        LOG_ERR("MTPROTO", "%s (errno=%d)", outErr.c_str(), errno);
        return false;
    }

    if (rc != 0) {
        struct pollfd pfd{fd, POLLOUT, 0};
        int pr = ::poll(&pfd, 1, 5000);
        if (pr <= 0) {
            ::close(fd);
            ::freeaddrinfo(res);
            outErr = "TCP connect timeout to " + host + ":" + std::to_string(port);
            LOG_ERR("MTPROTO", "%s", outErr.c_str());
            return false;
        }
        int soErr = 0;
        socklen_t soLen = sizeof(soErr);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &soErr, &soLen);
        if (soErr != 0) {
            ::close(fd);
            ::freeaddrinfo(res);
            outErr = "TCP connect error (" + std::to_string(soErr) + ") to " + host;
            LOG_ERR("MTPROTO", "%s", outErr.c_str());
            return false;
        }
    }

    if (flags >= 0) {
        ::fcntl(fd, F_SETFL, flags);
    }
    ::freeaddrinfo(res);
    sock_ = fd;
    abridgedInit_ = false;
    LOG_INFO("MTPROTO", "TCP connected to %s:%d", host.c_str(), port);
    return true;
}

bool MtprotoClient::doSocks5Handshake(const std::string& targetHost, int targetPort, std::string& outErr) {
    LOG_INFO("PROXY", "SOCKS5 handshake -> %s:%d", targetHost.c_str(), targetPort);
    const ExteraSwitchConfig* c = activeCfg();
    bool useAuth = c && !c->proxyUser.empty();
    uint8_t greet[4] = {0x05, static_cast<uint8_t>(useAuth ? 2 : 1), 0x00, 0x02};
    if (!sendAll(sock_, greet, useAuth ? 4 : 3)) {
        outErr = "SOCKS5 greeting send failed";
        return false;
    }
    uint8_t resp[2] = {};
    if (!recvAll(sock_, resp, 2, 8000) || resp[0] != 0x05) {
        outErr = "SOCKS5 invalid greeting response";
        return false;
    }
    if (resp[1] == 0x02) {
        if (!useAuth) {
            outErr = "SOCKS5 requires auth";
            return false;
        }
        std::vector<uint8_t> auth;
        auth.push_back(0x01);
        auth.push_back(static_cast<uint8_t>(c->proxyUser.size()));
        auth.insert(auth.end(), c->proxyUser.begin(), c->proxyUser.end());
        auth.push_back(static_cast<uint8_t>(c->proxyPass.size()));
        auth.insert(auth.end(), c->proxyPass.begin(), c->proxyPass.end());
        if (!sendAll(sock_, auth.data(), auth.size())) {
            outErr = "SOCKS5 auth send failed";
            return false;
        }
        uint8_t aresp[2] = {};
        if (!recvAll(sock_, aresp, 2, 8000) || aresp[1] != 0x00) {
            outErr = "SOCKS5 auth rejected";
            return false;
        }
    } else if (resp[1] != 0x00) {
        outErr = "SOCKS5 no acceptable auth method";
        return false;
    }

    std::vector<uint8_t> req = {0x05, 0x01, 0x00, 0x03, static_cast<uint8_t>(targetHost.size())};
    req.insert(req.end(), targetHost.begin(), targetHost.end());
    req.push_back(static_cast<uint8_t>((targetPort >> 8) & 0xFF));
    req.push_back(static_cast<uint8_t>(targetPort & 0xFF));
    if (!sendAll(sock_, req.data(), req.size())) {
        outErr = "SOCKS5 connect req failed";
        return false;
    }
    uint8_t cresp[10] = {};
    if (!recvAll(sock_, cresp, 4, 10000) || cresp[1] != 0x00) {
        outErr = "SOCKS5 connect rejected (code " + std::to_string(cresp[1]) + ")";
        LOG_ERR("PROXY", "%s", outErr.c_str());
        return false;
    }
    if (cresp[3] == 0x01) {
        uint8_t skip[6];
        recvAll(sock_, skip, 6, 5000);
    } else if (cresp[3] == 0x03) {
        uint8_t dlen = 0;
        if (recvAll(sock_, &dlen, 1, 5000)) {
            std::vector<uint8_t> skip(dlen + 2);
            recvAll(sock_, skip.data(), skip.size(), 5000);
        }
    } else if (cresp[3] == 0x04) {
        uint8_t skip[18];
        recvAll(sock_, skip, 18, 5000);
    }
    LOG_INFO("PROXY", "SOCKS5 tunnel established");
    return true;
}

bool MtprotoClient::doHttpConnectHandshake(const std::string& targetHost, int targetPort, std::string& outErr) {
    LOG_INFO("PROXY", "HTTP CONNECT -> %s:%d", targetHost.c_str(), targetPort);
    std::string req = "CONNECT " + targetHost + ":" + std::to_string(targetPort) + " HTTP/1.1\r\nHost: " +
                      targetHost + ":" + std::to_string(targetPort) + "\r\n\r\n";
    if (!sendAll(sock_, reinterpret_cast<const uint8_t*>(req.data()), req.size())) {
        outErr = "HTTP CONNECT send failed";
        return false;
    }
    std::string resp;
    char ch = 0;
    while (resp.size() < 4096) {
        if (!recvAll(sock_, reinterpret_cast<uint8_t*>(&ch), 1, 8000)) break;
        resp.push_back(ch);
        if (resp.size() >= 4 && resp.substr(resp.size() - 4) == "\r\n\r\n") break;
    }
    if (resp.find(" 200 ") == std::string::npos) {
        outErr = "HTTP CONNECT failed";
        LOG_ERR("PROXY", "HTTP CONNECT resp: %s", resp.substr(0, 64).c_str());
        return false;
    }
    LOG_INFO("PROXY", "HTTP CONNECT tunnel established");
    return true;
}

bool MtprotoClient::sendAbridged(const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> pkt;
    if (!abridgedInit_) {
        pkt.push_back(0xef);
        abridgedInit_ = true;
    }
    uint32_t words = static_cast<uint32_t>(payload.size() / 4);
    if (words < 0x7f) {
        pkt.push_back(static_cast<uint8_t>(words));
    } else {
        pkt.push_back(0x7f);
        pkt.push_back(words & 0xFF);
        pkt.push_back((words >> 8) & 0xFF);
        pkt.push_back((words >> 16) & 0xFF);
    }
    pkt.insert(pkt.end(), payload.begin(), payload.end());
    return sendAll(sock_, pkt.data(), pkt.size());
}

bool MtprotoClient::recvAbridged(std::vector<uint8_t>& outPayload, int timeoutMs) {
    uint8_t hdr = 0;
    if (!recvAll(sock_, &hdr, 1, timeoutMs)) return false;
    uint32_t words = 0;
    if (hdr < 0x7f) {
        words = hdr;
    } else if (hdr == 0x7f) {
        uint8_t b[3] = {};
        if (!recvAll(sock_, b, 3, timeoutMs)) return false;
        words = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) | (static_cast<uint32_t>(b[2]) << 16);
    } else {
        return false;
    }
    if (words == 0 || words > 262144) return false;
    outPayload.resize(words * 4);
    return recvAll(sock_, outPayload.data(), outPayload.size(), timeoutMs);
}

bool MtprotoClient::sendPlainRpc(const std::vector<uint8_t>& body, std::vector<uint8_t>& outResp, std::string& outErr) {
    std::vector<uint8_t> pkt;
    writeU64(pkt, 0); // auth_key_id = 0
    writeU64(pkt, static_cast<uint64_t>(nextMsgId()));
    writeU32(pkt, static_cast<uint32_t>(body.size()));
    pkt.insert(pkt.end(), body.begin(), body.end());

    if (!sendAbridged(pkt)) {
        outErr = "Plain RPC send failed";
        return false;
    }
    std::vector<uint8_t> raw;
    if (!recvAbridged(raw, 10000)) {
        outErr = "Plain RPC recv timeout/closed";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }
    if (raw.size() < 20) {
        int32_t code = raw.size() >= 4 ? static_cast<int32_t>(readU32(raw.data())) : 0;
        outErr = "Plain RPC short packet (len=" + std::to_string(raw.size()) + ", code=" + std::to_string(code) + ")";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }
    uint32_t len = readU32(raw.data() + 16);
    if (20 + len > raw.size()) {
        outErr = "Plain RPC truncated";
        return false;
    }
    outResp.assign(raw.begin() + 20, raw.begin() + 20 + len);
    return true;
}

bool MtprotoClient::performDhHandshake(std::string& outErr) {
    LOG_INFO("MTPROTO", "Starting DH handshake...");
    uint8_t nonce[16];
    randomBytes(nonce, 16);

    // 1. req_pq_multi (0xbe7e8ef1)
    std::vector<uint8_t> reqPq;
    writeU32(reqPq, 0xbe7e8ef1);
    reqPq.insert(reqPq.end(), nonce, nonce + 16);

    std::vector<uint8_t> resPq;
    if (!sendPlainRpc(reqPq, resPq, outErr)) return false;
    if (resPq.size() < 40 || readU32(resPq.data()) != 0x05162463) {
        outErr = "Invalid resPQ response";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    uint8_t serverNonce[16];
    std::memcpy(serverNonce, resPq.data() + 20, 16);
    size_t off = 36;
    std::vector<uint8_t> pqBytes;
    if (!readBytes(resPq, off, pqBytes) || pqBytes.size() != 8) {
        outErr = "Invalid pq bytes";
        return false;
    }
    uint64_t pq = 0;
    for (uint8_t b : pqBytes) pq = (pq << 8) | b;

    uint64_t p = factorizePq(pq);
    uint64_t q = pq / p;
    if (p > q) std::swap(p, q);
    LOG_INFO("MTPROTO", "Factored pq -> p=%llu q=%llu",
             static_cast<unsigned long long>(p), static_cast<unsigned long long>(q));

    // Match vector<long> fingerprints
    if (off + 8 > resPq.size()) { outErr = "resPQ fingerprints missing"; LOG_ERR("MTPROTO", "%s", outErr.c_str()); return false; }
    uint32_t vecId = readU32(resPq.data() + off); off += 4;
    uint32_t fpCount = readU32(resPq.data() + off); off += 4;
    if (vecId != 0x1cb5c415 || fpCount == 0 || off + fpCount * 8 > resPq.size()) {
        outErr = "Invalid resPQ fingerprint vector";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }
    uint64_t fingerprint = 0;
    for (uint32_t i = 0; i < fpCount; ++i) {
        uint64_t fp = readU64(resPq.data() + off + i * 8);
        if (fp == kTelegramRsaFingerprint) {
            fingerprint = fp;
            break;
        }
    }
    if (fingerprint == 0) {
        uint64_t firstFp = readU64(resPq.data() + off);
        outErr = "Unknown RSA fingerprint";
        LOG_ERR("MTPROTO", "No matching RSA fingerprint (first=%016llx)", static_cast<unsigned long long>(firstFp));
        return false;
    }
    LOG_INFO("MTPROTO", "Got fingerprint=%016llx, RSA_PAD encrypting...", static_cast<unsigned long long>(fingerprint));

    // 2. Build p_q_inner_data_dc (0xa9f55f95)
    uint8_t newNonce[32];
    randomBytes(newNonce, 32);

    auto writeBigIntBe = [](std::vector<uint8_t>& out, uint64_t val) {
        uint8_t tmp[8];
        int n = 0;
        uint64_t v = val;
        while (v > 0) { tmp[7 - n++] = v & 0xFF; v >>= 8; }
        if (n == 0) { tmp[7] = 0; n = 1; }
        writeBytes(out, tmp + (8 - n), n);
    };

    std::vector<uint8_t> inner;
    writeU32(inner, 0xa9f55f95); // p_q_inner_data_dc
    writeBytes(inner, pqBytes.data(), pqBytes.size());
    writeBigIntBe(inner, p);
    writeBigIntBe(inner, q);
    inner.insert(inner.end(), nonce, nonce + 16);
    inner.insert(inner.end(), serverNonce, serverNonce + 16);
    inner.insert(inner.end(), newNonce, newNonce + 32);
    const ExteraSwitchConfig* c = activeCfg();
    writeU32(inner, static_cast<uint32_t>(c ? c->dcId : 2));

    if (inner.size() > 144) {
        outErr = "p_q_inner_data_dc too large";
        LOG_ERR("MTPROTO", "%s (%zu)", outErr.c_str(), inner.size());
        return false;
    }

    // Modern MTProto RSA_PAD (temp_key + AES-256-IGE + SHA256, 256 bytes < N)
    mbedtls_mpi M, N, E, R;
    mbedtls_mpi_init(&M); mbedtls_mpi_init(&N); mbedtls_mpi_init(&E); mbedtls_mpi_init(&R);
    mbedtls_mpi_read_string(&N, 16, kTelegramRsaModulusHex);
    mbedtls_mpi_lset(&E, 65537);

    uint8_t modulusBytes[256];
    mbedtls_mpi_write_binary(&N, modulusBytes, sizeof(modulusBytes));

    uint8_t dataWithPadding[192];
    std::memcpy(dataWithPadding, inner.data(), inner.size());

    uint8_t rsaInput[256];
    for (int attempt = 0; attempt < 64; ++attempt) {
        if (inner.size() < 192) {
            randomBytes(dataWithPadding + inner.size(), 192 - inner.size());
        }

        uint8_t tempKey[32];
        randomBytes(tempKey, sizeof(tempKey));

        // sha256(temp_key || data_with_padding)
        uint8_t shaIn[32 + 192];
        std::memcpy(shaIn, tempKey, 32);
        std::memcpy(shaIn + 32, dataWithPadding, 192);
        uint8_t dataDigest[32];
        sha256Bytes(shaIn, sizeof(shaIn), dataDigest);

        // data_with_padding_rev || dataDigest (224 bytes)
        uint8_t aesBuf[224];
        for (size_t i = 0; i < 192; ++i) {
            aesBuf[i] = dataWithPadding[191 - i];
        }
        std::memcpy(aesBuf + 192, dataDigest, 32);

        uint8_t zeroIv[32] = {};
        aes256Ige(aesBuf, aesBuf, sizeof(aesBuf), tempKey, zeroIv, true);

        uint8_t encDigest[32];
        sha256Bytes(aesBuf, sizeof(aesBuf), encDigest);

        for (size_t i = 0; i < 32; ++i) {
            rsaInput[i] = tempKey[i] ^ encDigest[i];
        }
        std::memcpy(rsaInput + 32, aesBuf, sizeof(aesBuf));

        if (std::memcmp(rsaInput, modulusBytes, 256) < 0) {
            break;
        }
    }

    mbedtls_mpi_read_binary(&M, rsaInput, sizeof(rsaInput));
    int rsaRc = mbedtls_mpi_exp_mod(&R, &M, &E, &N, nullptr);
    uint8_t encryptedData[256];
    mbedtls_mpi_write_binary(&R, encryptedData, sizeof(encryptedData));
    mbedtls_mpi_free(&M); mbedtls_mpi_free(&N); mbedtls_mpi_free(&E); mbedtls_mpi_free(&R);
    if (rsaRc != 0) {
        outErr = "RSA exp_mod failed (" + std::to_string(rsaRc) + ")";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    // 3. req_DH_params (0xd712e4be)
    LOG_INFO("MTPROTO", "Sending req_DH_params...");
    std::vector<uint8_t> reqDh;
    writeU32(reqDh, 0xd712e4be);
    reqDh.insert(reqDh.end(), nonce, nonce + 16);
    reqDh.insert(reqDh.end(), serverNonce, serverNonce + 16);
    writeBigIntBe(reqDh, p);
    writeBigIntBe(reqDh, q);
    writeU64(reqDh, fingerprint);
    writeBytes(reqDh, encryptedData, sizeof(encryptedData));

    std::vector<uint8_t> resDh;
    if (!sendPlainRpc(reqDh, resDh, outErr)) return false;
    if (resDh.size() < 40 || readU32(resDh.data()) != 0xd0e8075c) {
        outErr = "req_DH_params failed (not server_DH_params_ok)";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    size_t dhOff = 36;
    std::vector<uint8_t> encAnswer;
    if (!readBytes(resDh, dhOff, encAnswer) || encAnswer.size() % 16 != 0) {
        outErr = "Invalid encrypted_answer";
        return false;
    }

    // Derive tmp_aes_key & tmp_aes_iv
    uint8_t tmpKey[32], tmpIv[32], ns[48], nn[64], sn[48];
    std::memcpy(ns, newNonce, 32); std::memcpy(ns + 32, serverNonce, 16);
    std::memcpy(sn, serverNonce, 16); std::memcpy(sn + 16, newNonce, 32);
    std::memcpy(nn, newNonce, 32); std::memcpy(nn + 32, newNonce, 32);

    uint8_t h1[20], h2[20], h3[20];
    sha1Bytes(ns, 48, h1);
    sha1Bytes(sn, 48, h2);
    sha1Bytes(nn, 64, h3);

    std::memcpy(tmpKey, h1, 20);
    std::memcpy(tmpKey + 20, h2, 12);
    std::memcpy(tmpIv, h2 + 12, 8);
    std::memcpy(tmpIv + 8, h3, 20);
    std::memcpy(tmpIv + 28, newNonce, 4);

    std::vector<uint8_t> decAnswer(encAnswer.size());
    aes256Ige(encAnswer.data(), decAnswer.data(), encAnswer.size(), tmpKey, tmpIv, false);

    // Skip 20-byte SHA1 prefix -> server_DH_inner_data (0xb5890dba)
    if (decAnswer.size() < 60 || readU32(decAnswer.data() + 20) != 0xb5890dba) {
        outErr = "server_DH_inner_data decrypt failed";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    size_t innerOff = 20 + 4 + 16 + 16; // ctor + nonce + server_nonce
    uint32_t g = readU32(decAnswer.data() + innerOff); innerOff += 4;
    std::vector<uint8_t> dhPrime, gA;
    if (!readBytes(decAnswer, innerOff, dhPrime) || !readBytes(decAnswer, innerOff, gA)) {
        outErr = "Failed to parse dh_prime / g_a";
        return false;
    }
    uint32_t serverTime = readU32(decAnswer.data() + innerOff);
    timeOffset_ = static_cast<int64_t>(serverTime) - static_cast<int64_t>(std::time(nullptr));

    // Compute g_b = g^b mod p and auth_key = g_a^b mod p
    uint8_t bBytes[256];
    randomBytes(bBytes, sizeof(bBytes));

    mbedtls_mpi mpiP, mpiG, mpiB, mpiGa, mpiGb, mpiAuth;
    mbedtls_mpi_init(&mpiP); mbedtls_mpi_init(&mpiG); mbedtls_mpi_init(&mpiB);
    mbedtls_mpi_init(&mpiGa); mbedtls_mpi_init(&mpiGb); mbedtls_mpi_init(&mpiAuth);

    mbedtls_mpi_read_binary(&mpiP, dhPrime.data(), dhPrime.size());
    mbedtls_mpi_lset(&mpiG, static_cast<mbedtls_mpi_sint>(g));
    mbedtls_mpi_read_binary(&mpiB, bBytes, sizeof(bBytes));
    mbedtls_mpi_read_binary(&mpiGa, gA.data(), gA.size());

    int rc1 = mbedtls_mpi_exp_mod(&mpiGb, &mpiG, &mpiB, &mpiP, nullptr);
    int rc2 = mbedtls_mpi_exp_mod(&mpiAuth, &mpiGa, &mpiB, &mpiP, nullptr);

    std::vector<uint8_t> gB(256);
    int rc3 = mbedtls_mpi_write_binary(&mpiGb, gB.data(), gB.size());
    int rc4 = mbedtls_mpi_write_binary(&mpiAuth, authKey_, sizeof(authKey_));

    mbedtls_mpi_free(&mpiP); mbedtls_mpi_free(&mpiG); mbedtls_mpi_free(&mpiB);
    mbedtls_mpi_free(&mpiGa); mbedtls_mpi_free(&mpiGb); mbedtls_mpi_free(&mpiAuth);
    if (rc1 != 0 || rc2 != 0 || rc3 != 0 || rc4 != 0) {
        outErr = "DH MPI exp/write failed (" + std::to_string(rc1) + "," + std::to_string(rc2) + ")";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    // 4. client_DH_inner_data (0x6643b654)
    std::vector<uint8_t> clientDh;
    writeU32(clientDh, 0x6643b654);
    clientDh.insert(clientDh.end(), nonce, nonce + 16);
    clientDh.insert(clientDh.end(), serverNonce, serverNonce + 16);
    writeU64(clientDh, 0); // retry_id = 0
    writeBytes(clientDh, gB.data(), gB.size());

    uint8_t clientDhHash[20];
    sha1Bytes(clientDh.data(), clientDh.size(), clientDhHash);
    std::vector<uint8_t> clientDhPadded;
    clientDhPadded.insert(clientDhPadded.end(), clientDhHash, clientDhHash + 20);
    clientDhPadded.insert(clientDhPadded.end(), clientDh.begin(), clientDh.end());
    while (clientDhPadded.size() % 16 != 0) {
        uint8_t rb = 0;
        randomBytes(&rb, 1);
        clientDhPadded.push_back(rb);
    }

    std::vector<uint8_t> encClientDh(clientDhPadded.size());
    aes256Ige(clientDhPadded.data(), encClientDh.data(), clientDhPadded.size(), tmpKey, tmpIv, true);

    std::vector<uint8_t> setDh;
    writeU32(setDh, 0xf5045f1f);
    setDh.insert(setDh.end(), nonce, nonce + 16);
    setDh.insert(setDh.end(), serverNonce, serverNonce + 16);
    writeBytes(setDh, encClientDh.data(), encClientDh.size());

    std::vector<uint8_t> dhGenResp;
    if (!sendPlainRpc(setDh, dhGenResp, outErr)) return false;
    uint32_t dhCtor = dhGenResp.size() >= 4 ? readU32(dhGenResp.data()) : 0;
    if (dhGenResp.size() < 52 || dhCtor != 0x3bcbf734) {
        outErr = "set_client_DH_params failed (ctor=" + std::to_string(dhCtor) + ")";
        LOG_ERR("MTPROTO", "%s (ctor=%08x len=%zu)", outErr.c_str(), dhCtor, dhGenResp.size());
        return false;
    }

    uint8_t authHash[20];
    sha1Bytes(authKey_, sizeof(authKey_), authHash);
    authKeyId_ = readU64(authHash + 12);

    // Verify new_nonce_hash1 == SHA1(newNonce || 0x01 || auth_key_aux_hash[0..8])[4..20]
    uint8_t nhIn[32 + 1 + 8];
    std::memcpy(nhIn, newNonce, 32);
    nhIn[32] = 0x01;
    std::memcpy(nhIn + 33, authHash, 8);
    uint8_t nhOut[20];
    sha1Bytes(nhIn, sizeof(nhIn), nhOut);
    if (std::memcmp(nhOut + 4, dhGenResp.data() + 36, 16) != 0) {
        outErr = "DH new_nonce_hash1 mismatch!";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        return false;
    }

    uint64_t newNonceLow = readU64(newNonce);
    uint64_t srvNonceLow = readU64(serverNonce);
    serverSalt_ = newNonceLow ^ srvNonceLow;
    hasAuthKey_ = true;

    LOG_INFO("MTPROTO", "DH handshake OK! auth_key_id=%016llx timeOff=%lld",
             static_cast<unsigned long long>(authKeyId_), static_cast<long long>(timeOffset_));
    return true;
}

bool MtprotoClient::ensureConnected(std::string& outErr) {
    const ExteraSwitchConfig* c = activeCfg();
    if (!c) {
        outErr = "No config";
        return false;
    }
    if (sock_ < 0) {
        bool useProxy = (c->proxyType != ProxyType::None && !c->proxyHost.empty());
        const std::string& tcpHost = useProxy ? c->proxyHost : c->dcIp;
        int tcpPort = useProxy ? c->proxyPort : c->dcPort;

        if (!connectTcp(tcpHost, tcpPort, outErr)) return false;

        if (useProxy) {
            if (c->proxyType == ProxyType::Http) {
                if (!doHttpConnectHandshake(c->dcIp, c->dcPort, outErr)) {
                    disconnect();
                    return false;
                }
            } else {
                if (!doSocks5Handshake(c->dcIp, c->dcPort, outErr)) {
                    disconnect();
                    return false;
                }
            }
        }
    }
    if (!hasAuthKey_) {
        if (!performDhHandshake(outErr)) {
            disconnect();
            return false;
        }
    }
    return true;
}

bool MtprotoClient::sendEncryptedRpc(const std::vector<uint8_t>& body, std::vector<uint8_t>& outResp, std::string& outErr, int retriesLeft) {
    const ExteraSwitchConfig* c = activeCfg();
    std::vector<uint8_t> wrapped;
    if (!connectionInited_) {
        // Wrap inside invokeWithLayer(233, initConnection(...))
        writeU32(wrapped, 0xda9b0d0d); // invokeWithLayer
        writeU32(wrapped, 233);        // LAYER 233
        writeU32(wrapped, 0xc1cd5ea9); // initConnection
        writeU32(wrapped, 0);          // flags
        writeU32(wrapped, static_cast<uint32_t>(c ? c->apiId : 0));
        writeString(wrapped, "Nintendo Switch");
        writeString(wrapped, "Horizon OS");
        writeString(wrapped, "0.3.0");
        writeString(wrapped, "ru");
        writeString(wrapped, "");
        writeString(wrapped, "ru");
        wrapped.insert(wrapped.end(), body.begin(), body.end());
    } else {
        wrapped = body;
    }

    uint32_t msgSeq = contentSeqNo_ * 2 + 1;
    contentSeqNo_++;
    uint64_t reqMsgId = static_cast<uint64_t>(nextMsgId());

    std::vector<uint8_t> inner;
    writeU64(inner, serverSalt_);
    writeU64(inner, sessionId_);
    writeU64(inner, reqMsgId);
    writeU32(inner, msgSeq);
    writeU32(inner, static_cast<uint32_t>(wrapped.size()));
    inner.insert(inner.end(), wrapped.begin(), wrapped.end());

    // MTProto 2.0: 12..1024 bytes random padding so total % 16 == 0
    size_t padLen = 12 + (16 - ((inner.size() + 12) % 16)) % 16;
    for (size_t i = 0; i < padLen; ++i) {
        uint8_t r = 0;
        randomBytes(&r, 1);
        inner.push_back(r);
    }

    // msg_key = SHA256(auth_key[88..120] + inner)[8..24]
    std::vector<uint8_t> mkIn(32 + inner.size());
    std::memcpy(mkIn.data(), authKey_ + 88, 32);
    std::memcpy(mkIn.data() + 32, inner.data(), inner.size());
    uint8_t mkHash[32];
    sha256Bytes(mkIn.data(), mkIn.size(), mkHash);
    uint8_t msgKey[16];
    std::memcpy(msgKey, mkHash + 8, 16);

    uint8_t aesKey[32], aesIv[32];
    computeMtproto2Keys(authKey_, msgKey, true, aesKey, aesIv);

    std::vector<uint8_t> enc(inner.size());
    aes256Ige(inner.data(), enc.data(), inner.size(), aesKey, aesIv, true);

    std::vector<uint8_t> pkt;
    writeU64(pkt, authKeyId_);
    pkt.insert(pkt.end(), msgKey, msgKey + 16);
    pkt.insert(pkt.end(), enc.begin(), enc.end());

    LOG_INFO("MTPROTO", "TX enc pkt len=%zu ab=%d akid=%016llx mk=%02x%02x%02x%02x",
             pkt.size(), abridgedInit_ ? 1 : 0, static_cast<unsigned long long>(authKeyId_),
             msgKey[0], msgKey[1], msgKey[2], msgKey[3]);

    if (!sendAbridged(pkt)) {
        outErr = "Encrypted RPC send failed";
        LOG_ERR("MTPROTO", "%s", outErr.c_str());
        disconnect();
        return false;
    }

    auto maybeDecompress = [&](std::vector<uint8_t>& respBuf) {
        if (respBuf.size() >= 8 && readU32(respBuf.data()) == 0x3072cfa1u) { // gzip_packed
            size_t off = 4;
            std::vector<uint8_t> gzData;
            if (readBytes(respBuf, off, gzData)) {
                std::vector<uint8_t> uncomp;
                if (gunzipBytes(gzData.data(), gzData.size(), uncomp)) {
                    respBuf = std::move(uncomp);
                }
            }
        }
    };

    // Process incoming packets up to 128 frames (updates can stream in ahead of rpc_result)
    for (int attempt = 0; attempt < 128; ++attempt) {
        std::vector<uint8_t> raw;
        if (!recvAbridged(raw, 10000)) {
            outErr = "Encrypted RPC recv timeout/closed";
            LOG_ERR("MTPROTO", "%s", outErr.c_str());
            disconnect();
            return false;
        }
        if (raw.size() < 24 || (raw.size() - 24) % 16 != 0) {
            int32_t code = raw.size() >= 4 ? static_cast<int32_t>(readU32(raw.data())) : 0;
            outErr = "Invalid encrypted response (len=" + std::to_string(raw.size()) + ", code=" + std::to_string(code) + ")";
            LOG_ERR("MTPROTO", "%s", outErr.c_str());
            if (code == -404 && !hasOverrideCfg_) {
                bool wasAuth = (authState_ == AuthState::Authorized);
                std::remove(kSessionPath);
                hasAuthKey_ = false;
                authKeyId_ = 0;
                std::memset(authKey_, 0, sizeof(authKey_));
                authState_ = AuthState::NotStarted;
                loggedInUser_.clear();
                outErr = wasAuth ? "Session expired (-404). Press [ZL] to Sign In"
                                 : "Auth key rejected (-404). Check Logs [L]";
            }
            disconnect();
            return false;
        }
        uint8_t rAesKey[32], rAesIv[32];
        computeMtproto2Keys(authKey_, raw.data() + 8, false, rAesKey, rAesIv);

        std::vector<uint8_t> dec(raw.size() - 24);
        aes256Ige(raw.data() + 24, dec.data(), dec.size(), rAesKey, rAesIv, false);
        if (dec.size() < 36) continue;

        uint64_t srvMsgId = readU64(dec.data() + 16);
        uint32_t msgLen = readU32(dec.data() + 28);
        if (32 + msgLen > dec.size()) msgLen = static_cast<uint32_t>(dec.size() - 32);

        std::vector<uint8_t> payload(dec.begin() + 32, dec.begin() + 32 + msgLen);
        maybeDecompress(payload);
        if (payload.size() < 4) continue;

        uint32_t ctor = readU32(payload.data());
        if (ctor == 0xf35c6d01) { // rpc_result
            if (payload.size() >= 12) {
                uint64_t respReqId = readU64(payload.data() + 4);
                if (respReqId == reqMsgId) {
                    connectionInited_ = true;
                    outResp.assign(payload.begin() + 12, payload.end());
                    maybeDecompress(outResp);
                    return true;
                }
            }
        } else if (ctor == 0xedab447b) { // bad_server_salt
            if (payload.size() >= 28 && retriesLeft > 0) {
                serverSalt_ = readU64(payload.data() + 20);
                LOG_INFO("MTPROTO", "Updated server_salt, retrying...");
                if (!hasOverrideCfg_) saveSession();
                return sendEncryptedRpc(body, outResp, outErr, retriesLeft - 1);
            }
        } else if (ctor == 0xa7eff811) { // bad_msg_notification
            uint32_t badSeq = payload.size() >= 16 ? readU32(payload.data() + 12) : 0;
            uint32_t errCode = payload.size() >= 20 ? readU32(payload.data() + 16) : 0;
            if ((errCode == 16 || errCode == 17) && retriesLeft > 0) {
                int64_t srvSec = static_cast<int64_t>(srvMsgId >> 32);
                timeOffset_ = srvSec - static_cast<int64_t>(std::time(nullptr));
                LOG_INFO("MTPROTO", "Clock resynced (code=%u offset=%lld), retrying...", errCode, static_cast<long long>(timeOffset_));
                return sendEncryptedRpc(body, outResp, outErr, retriesLeft - 1);
            }
            outErr = "bad_msg_notification code=" + std::to_string(errCode) + " seq=" + std::to_string(badSeq);
            LOG_ERR("MTPROTO", "%s", outErr.c_str());
            return false;
        } else if (ctor == 0x73f1f8dc) { // msg_container
            size_t pos = 8; // ctor(4) + count(4)
            while (pos + 16 <= payload.size()) {
                uint32_t mLen = readU32(payload.data() + pos + 12);
                pos += 16;
                if (pos + mLen <= payload.size() && mLen >= 4) {
                    std::vector<uint8_t> innerMsg(payload.begin() + pos, payload.begin() + pos + mLen);
                    maybeDecompress(innerMsg);
                    if (innerMsg.size() >= 4) {
                        uint32_t innerCtor = readU32(innerMsg.data());
                        if (innerCtor == 0xf35c6d01 && innerMsg.size() >= 12) {
                            uint64_t respReqId = readU64(innerMsg.data() + 4);
                            if (respReqId == reqMsgId) {
                                connectionInited_ = true;
                                outResp.assign(innerMsg.begin() + 12, innerMsg.end());
                                maybeDecompress(outResp);
                                return true;
                            }
                        } else if (innerCtor == 0xedab447b && innerMsg.size() >= 28 && retriesLeft > 0) {
                            serverSalt_ = readU64(innerMsg.data() + 20);
                            LOG_INFO("MTPROTO", "Updated server_salt from container, retrying...");
                            if (!hasOverrideCfg_) saveSession();
                            return sendEncryptedRpc(body, outResp, outErr, retriesLeft - 1);
                        } else if (innerCtor == 0xa7eff811 && innerMsg.size() >= 20 && retriesLeft > 0) {
                            uint32_t errCode = readU32(innerMsg.data() + 16);
                            if (errCode == 16 || errCode == 17) {
                                int64_t srvSec = static_cast<int64_t>(srvMsgId >> 32);
                                timeOffset_ = srvSec - static_cast<int64_t>(std::time(nullptr));
                                return sendEncryptedRpc(body, outResp, outErr, retriesLeft - 1);
                            }
                        }
                    }
                }
                pos += mLen;
            }
        }
    }

    outErr = "No rpc_result received";
    LOG_ERR("MTPROTO", "%s", outErr.c_str());
    return false;
}

bool MtprotoClient::sendCode(const std::string& phone, std::string& outErr) {
    if (!cfg_ || cfg_->apiId <= 0 || cfg_->apiHash.empty()) {
        outErr = "Set API ID & API Hash in Settings first";
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }
    if (!ensureConnected(outErr)) {
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    LOG_INFO("AUTH", "Sending auth.sendCode for %s...", phone.c_str());
    std::vector<uint8_t> body;
    writeU32(body, 0xa677244f); // auth.sendCode
    writeString(body, phone);
    writeU32(body, static_cast<uint32_t>(cfg_->apiId));
    writeString(body, cfg_->apiHash);
    writeU32(body, 0xad253d78); // TL_codeSettings
    writeU32(body, 0);          // flags

    std::vector<uint8_t> resp;
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (resp.size() < 8) {
        outErr = "Empty auth.sendCode response";
        return false;
    }

    uint32_t ctor = readU32(resp.data());
    if (ctor == 0x2144ca19) { // rpc_error
        uint32_t errCode = readU32(resp.data() + 4);
        size_t off = 8;
        std::vector<uint8_t> errMsg;
        readBytes(resp, off, errMsg);
        std::string msg(errMsg.begin(), errMsg.end());
        outErr = "RPC_ERROR " + std::to_string(errCode) + ": " + msg;
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    // auth.sentCode (0x5e002502): flags(4) + type(obj) + phone_code_hash(string)
    // Extract phone_code_hash by scanning printable ASCII length-prefixed strings or known offset
    // In auth.sentCode: flags at +4, sentCodeType at +8...
    std::string foundHash;
    for (size_t i = 8; i + 16 < resp.size(); ++i) {
        uint8_t l = resp[i];
        if (l >= 12 && l <= 32 && i + 1 + l <= resp.size()) {
            bool alnum = true;
            for (size_t k = 0; k < l; ++k) {
                char c = static_cast<char>(resp[i + 1 + k]);
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) {
                    alnum = false;
                    break;
                }
            }
            if (alnum) {
                foundHash.assign(reinterpret_cast<const char*>(resp.data() + i + 1), l);
                break;
            }
        }
    }

    if (foundHash.empty()) {
        outErr = "Code sent, but failed to parse phone_code_hash";
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    phoneCodeHash_ = foundHash;
    authState_ = AuthState::CodeSent;
    LOG_INFO("AUTH", "auth.sendCode OK! hash=%s", phoneCodeHash_.c_str());
    return true;
}

bool MtprotoClient::signIn(const std::string& phone, const std::string& code, std::string& outErr) {
    if (phoneCodeHash_.empty()) {
        outErr = "Send code first";
        return false;
    }
    if (!ensureConnected(outErr)) {
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    LOG_INFO("AUTH", "Calling auth.signIn...");
    std::vector<uint8_t> body;
    writeU32(body, 0x8d52a951); // auth.signIn
    writeU32(body, 1);          // flags: bit 0 = phone_code present
    writeString(body, phone);
    writeString(body, phoneCodeHash_);
    writeString(body, code);

    std::vector<uint8_t> resp;
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (resp.size() < 8) {
        outErr = "Empty auth.signIn response";
        return false;
    }

    uint32_t ctor = readU32(resp.data());
    if (ctor == 0x2144ca19) { // rpc_error
        uint32_t errCode = readU32(resp.data() + 4);
        size_t off = 8;
        std::vector<uint8_t> errMsg;
        readBytes(resp, off, errMsg);
        std::string msg(errMsg.begin(), errMsg.end());
        if (msg.find("SESSION_PASSWORD_NEEDED") != std::string::npos) {
            authState_ = AuthState::Need2FA;
        }
        outErr = "RPC_ERROR " + std::to_string(errCode) + ": " + msg;
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    authState_ = AuthState::Authorized;
    loggedInUser_ = phone;
    saveSession();
    LOG_INFO("AUTH", "Signed in successfully as %s!", phone.c_str());
    return true;
}

bool MtprotoClient::checkPassword(const std::string& password, std::string& outErr) {
    if (password.empty()) {
        outErr = "Password is empty";
        return false;
    }
    if (!ensureConnected(outErr)) {
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    LOG_INFO("AUTH", "Calling account.getPassword...");
    std::vector<uint8_t> getPwdBody;
    writeU32(getPwdBody, 0x548a30f5); // account.getPassword
    std::vector<uint8_t> resp;
    if (!sendEncryptedRpc(getPwdBody, resp, outErr)) return false;
    if (resp.size() < 16) {
        outErr = "Empty account.getPassword response";
        return false;
    }

    uint32_t ctor = readU32(resp.data());
    if (ctor == 0x2144ca19) { // rpc_error
        uint32_t errCode = readU32(resp.data() + 4);
        size_t off = 8;
        std::vector<uint8_t> errMsg;
        readBytes(resp, off, errMsg);
        outErr = "RPC_ERROR " + std::to_string(errCode) + ": " + std::string(errMsg.begin(), errMsg.end());
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }
    if (ctor != 0x957b50fb && ctor != 0x185b184f) {
        outErr = "Unexpected account.password ctor";
        LOG_ERR("AUTH", "Unexpected account.password ctor=%08x", ctor);
        return false;
    }

    uint32_t flags = readU32(resp.data() + 4);
    if ((flags & 4) == 0) {
        outErr = "Account has no 2FA password";
        return false;
    }

    size_t off = 8;
    if (off + 4 > resp.size()) { outErr = "Truncated current_algo"; return false; }
    uint32_t algoCtor = readU32(resp.data() + off); off += 4;
    if (algoCtor != 0x3a912d4a) {
        outErr = "Unsupported KDF algo";
        LOG_ERR("AUTH", "Unsupported KDF algo=%08x", algoCtor);
        return false;
    }

    std::vector<uint8_t> salt1, salt2, pBytes, srpB;
    if (!readBytes(resp, off, salt1) || !readBytes(resp, off, salt2) || off + 4 > resp.size()) {
        outErr = "Failed to parse KDF salts";
        return false;
    }
    uint32_t gVal = readU32(resp.data() + off); off += 4;
    if (!readBytes(resp, off, pBytes) || !readBytes(resp, off, srpB) || off + 8 > resp.size()) {
        outErr = "Failed to parse SRP params";
        return false;
    }
    uint64_t srpId = readU64(resp.data() + off);

    LOG_INFO("AUTH", "Computing SRP (g=%u, p=%zu, srpId=%llu)...",
             gVal, pBytes.size(), static_cast<unsigned long long>(srpId));

    // Compute x = PH2(password, salt1, salt2)
    uint8_t h1[32], h2[32], pbkdf[64], xBytes[32];
    srpSh(reinterpret_cast<const uint8_t*>(password.data()), password.size(), salt1.data(), salt1.size(), h1);
    srpSh(h1, sizeof(h1), salt2.data(), salt2.size(), h2);
    pbkdf2HmacSha512(h2, sizeof(h2), salt1.data(), salt1.size(), 100000, pbkdf);
    srpSh(pbkdf, sizeof(pbkdf), salt2.data(), salt2.size(), xBytes);

    mbedtls_mpi mpiP, mpiG, mpiX, mpiK, mpiA, mpiCapA, mpiB, mpiU, mpiV, mpiKv, mpiBkgx, mpiUx, mpiExp, mpiS;
    mbedtls_mpi_init(&mpiP); mbedtls_mpi_init(&mpiG); mbedtls_mpi_init(&mpiX);
    mbedtls_mpi_init(&mpiK); mbedtls_mpi_init(&mpiA); mbedtls_mpi_init(&mpiCapA);
    mbedtls_mpi_init(&mpiB); mbedtls_mpi_init(&mpiU); mbedtls_mpi_init(&mpiV);
    mbedtls_mpi_init(&mpiKv); mbedtls_mpi_init(&mpiBkgx); mbedtls_mpi_init(&mpiUx);
    mbedtls_mpi_init(&mpiExp); mbedtls_mpi_init(&mpiS);

    mbedtls_mpi_read_binary(&mpiP, pBytes.data(), pBytes.size());
    mbedtls_mpi_lset(&mpiG, static_cast<mbedtls_mpi_sint>(gVal));
    mbedtls_mpi_read_binary(&mpiX, xBytes, sizeof(xBytes));
    mbedtls_mpi_read_binary(&mpiB, srpB.data(), srpB.size());

    uint8_t p256[256], g256[256], b256[256], a256[256], s256[256];
    mbedtls_mpi_write_binary(&mpiP, p256, 256);
    mbedtls_mpi_write_binary(&mpiG, g256, 256);
    mbedtls_mpi_write_binary(&mpiB, b256, 256);

    uint8_t kgIn[512], kHash[32];
    std::memcpy(kgIn, p256, 256);
    std::memcpy(kgIn + 256, g256, 256);
    sha256Bytes(kgIn, 512, kHash);
    mbedtls_mpi_read_binary(&mpiK, kHash, 32);

    uint8_t aRand[256];
    randomBytes(aRand, sizeof(aRand));
    mbedtls_mpi_read_binary(&mpiA, aRand, sizeof(aRand));
    mbedtls_mpi_exp_mod(&mpiCapA, &mpiG, &mpiA, &mpiP, nullptr);
    mbedtls_mpi_write_binary(&mpiCapA, a256, 256);

    uint8_t abIn[512], uHash[32];
    std::memcpy(abIn, a256, 256);
    std::memcpy(abIn + 256, b256, 256);
    sha256Bytes(abIn, 512, uHash);
    mbedtls_mpi_read_binary(&mpiU, uHash, 32);

    mbedtls_mpi_exp_mod(&mpiV, &mpiG, &mpiX, &mpiP, nullptr);
    mbedtls_mpi_mul_mpi(&mpiKv, &mpiK, &mpiV);
    mbedtls_mpi_mod_mpi(&mpiKv, &mpiKv, &mpiP);
    mbedtls_mpi_sub_mpi(&mpiBkgx, &mpiB, &mpiKv);
    if (mbedtls_mpi_cmp_int(&mpiBkgx, 0) < 0) {
        mbedtls_mpi_add_mpi(&mpiBkgx, &mpiBkgx, &mpiP);
    }

    mbedtls_mpi_mul_mpi(&mpiUx, &mpiU, &mpiX);
    mbedtls_mpi_add_mpi(&mpiExp, &mpiA, &mpiUx);
    mbedtls_mpi_exp_mod(&mpiS, &mpiBkgx, &mpiExp, &mpiP, nullptr);
    mbedtls_mpi_write_binary(&mpiS, s256, 256);

    mbedtls_mpi_free(&mpiP); mbedtls_mpi_free(&mpiG); mbedtls_mpi_free(&mpiX);
    mbedtls_mpi_free(&mpiK); mbedtls_mpi_free(&mpiA); mbedtls_mpi_free(&mpiCapA);
    mbedtls_mpi_free(&mpiB); mbedtls_mpi_free(&mpiU); mbedtls_mpi_free(&mpiV);
    mbedtls_mpi_free(&mpiKv); mbedtls_mpi_free(&mpiBkgx); mbedtls_mpi_free(&mpiUx);
    mbedtls_mpi_free(&mpiExp); mbedtls_mpi_free(&mpiS);

    uint8_t kKey[32], pHash[32], gHash[32], pgXor[32], s1Hash[32], s2Hash[32];
    sha256Bytes(s256, 256, kKey);
    sha256Bytes(p256, 256, pHash);
    sha256Bytes(g256, 256, gHash);
    for (int i = 0; i < 32; ++i) pgXor[i] = pHash[i] ^ gHash[i];
    sha256Bytes(salt1.data(), salt1.size(), s1Hash);
    sha256Bytes(salt2.data(), salt2.size(), s2Hash);

    std::vector<uint8_t> m1In;
    m1In.insert(m1In.end(), pgXor, pgXor + 32);
    m1In.insert(m1In.end(), s1Hash, s1Hash + 32);
    m1In.insert(m1In.end(), s2Hash, s2Hash + 32);
    m1In.insert(m1In.end(), a256, a256 + 256);
    m1In.insert(m1In.end(), b256, b256 + 256);
    m1In.insert(m1In.end(), kKey, kKey + 32);
    uint8_t m1[32];
    sha256Bytes(m1In.data(), m1In.size(), m1);

    LOG_INFO("AUTH", "Sending auth.checkPassword...");
    std::vector<uint8_t> checkBody;
    writeU32(checkBody, 0xd18b4d16); // auth.checkPassword
    writeU32(checkBody, 0xd27ff082); // inputCheckPasswordSRP
    writeU64(checkBody, srpId);
    writeBytes(checkBody, a256, 256);
    writeBytes(checkBody, m1, 32);

    std::vector<uint8_t> authResp;
    if (!sendEncryptedRpc(checkBody, authResp, outErr)) return false;
    if (authResp.size() < 8) {
        outErr = "Empty auth.checkPassword response";
        return false;
    }

    uint32_t authCtor = readU32(authResp.data());
    if (authCtor == 0x2144ca19) { // rpc_error
        uint32_t errCode = readU32(authResp.data() + 4);
        size_t eoff = 8;
        std::vector<uint8_t> errMsg;
        readBytes(authResp, eoff, errMsg);
        outErr = "RPC_ERROR " + std::to_string(errCode) + ": " + std::string(errMsg.begin(), errMsg.end());
        LOG_ERR("AUTH", "%s", outErr.c_str());
        return false;
    }

    authState_ = AuthState::Authorized;
    if (cfg_ && !cfg_->phoneNumber.empty()) loggedInUser_ = cfg_->phoneNumber;
    saveSession();
    LOG_INFO("AUTH", "2FA Signed in successfully!");
    return true;
}

bool MtprotoClient::saveSession() const {
    if (!hasAuthKey_ || authState_ != AuthState::Authorized) return false;
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/exteraSwitch", 0777);
    FILE* f = std::fopen(kSessionPath, "wb");
    if (!f) {
        LOG_ERR("AUTH", "Failed to save session.dat");
        return false;
    }
    uint32_t magic = kSessionMagic;
    uint32_t userLen = static_cast<uint32_t>(loggedInUser_.size());
    std::fwrite(&magic, sizeof(magic), 1, f);
    std::fwrite(&authKeyId_, sizeof(authKeyId_), 1, f);
    std::fwrite(authKey_, 1, sizeof(authKey_), f);
    std::fwrite(&serverSalt_, sizeof(serverSalt_), 1, f);
    std::fwrite(&timeOffset_, sizeof(timeOffset_), 1, f);
    std::fwrite(&userLen, sizeof(userLen), 1, f);
    if (userLen > 0) std::fwrite(loggedInUser_.data(), 1, userLen, f);
    std::fclose(f);
    LOG_INFO("AUTH", "Saved MTProto session (auth_key_id=%016llx)", static_cast<unsigned long long>(authKeyId_));
    return true;
}

bool MtprotoClient::loadSession() {
    FILE* f = std::fopen(kSessionPath, "rb");
    if (!f) return false;
    uint32_t magic = 0, userLen = 0;
    if (std::fread(&magic, sizeof(magic), 1, f) != 1 || magic != kSessionMagic) {
        std::fclose(f);
        return false;
    }
    if (std::fread(&authKeyId_, sizeof(authKeyId_), 1, f) != 1 ||
        std::fread(authKey_, 1, sizeof(authKey_), f) != sizeof(authKey_) ||
        std::fread(&serverSalt_, sizeof(serverSalt_), 1, f) != 1 ||
        std::fread(&timeOffset_, sizeof(timeOffset_), 1, f) != 1 ||
        std::fread(&userLen, sizeof(userLen), 1, f) != 1 ||
        userLen > 128) {
        std::fclose(f);
        return false;
    }
    loggedInUser_.resize(userLen);
    if (userLen > 0 && std::fread(&loggedInUser_[0], 1, userLen, f) != userLen) {
        std::fclose(f);
        return false;
    }
    std::fclose(f);
    hasAuthKey_ = true;
    authState_ = AuthState::Authorized;
    LOG_INFO("AUTH", "Loaded saved session (user=%s, key=%016llx)",
             loggedInUser_.c_str(), static_cast<unsigned long long>(authKeyId_));
    return true;
}

bool MtprotoClient::logOut(std::string& outErr) {
    if (isAuthorized() && ensureConnected(outErr)) {
        std::vector<uint8_t> body, resp;
        writeU32(body, 0x3e72ba19u); // auth.logOut
        sendEncryptedRpc(body, resp, outErr);
    }
    std::remove(kSessionPath);
    disconnect();
    hasAuthKey_ = false;
    authKeyId_ = 0;
    std::memset(authKey_, 0, sizeof(authKey_));
    authState_ = AuthState::NotStarted;
    loggedInUser_.clear();
    phoneCodeHash_.clear();
    LOG_INFO("AUTH", "Logged out and cleared session");
    return true;
}

bool MtprotoClient::fetchProfile(TgUserProfile& outProfile, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xb60f5918u); // users.getFullUser
    writeU32(body, 0xf7c1b13fu); // inputUserSelf
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;

    TlDecoder dec(resp.data(), resp.size());
    TlVal root;
    if (!dec.decodeObject(root)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Decode profile failed (ctor=%08x off=%zu)", dec.unknownCtor(), dec.failOff());
        outErr = buf;
        LOG_ERR("MTPROTO", "%s trace=%s", outErr.c_str(), dec.failTrace().c_str());
        return false;
    }

    const TlVal* fullUser = root.getObj("full_user");
    const auto* usersVec = root.getVec("users");
    if (fullUser) {
        outProfile.userId = fullUser->getInt("id");
        outProfile.about = fullUser->getStr("about");
        outProfile.commonChatsCount = static_cast<int>(fullUser->getInt("common_chats_count"));
    }
    if (usersVec) {
        for (const auto& u : *usersVec) {
            if (u.getInt("id") == outProfile.userId || u.flag(10)) {
                outProfile.userId = u.getInt("id");
                outProfile.firstName = u.getStr("first_name");
                outProfile.lastName = u.getStr("last_name");
                outProfile.username = u.getStr("username");
                outProfile.phone = u.getStr("phone");
                outProfile.verified = u.flag(17);
                outProfile.premium = u.flag(28);
                if (const TlVal* ph = u.getObj("photo")) {
                    if (ph->ctor == 0x82d1f706u) {
                        outProfile.photoId = ph->getInt("photo_id");
                        outProfile.photoDcId = static_cast<int32_t>(ph->getInt("dc_id"));
                    }
                }
                break;
            }
        }
    }
    outProfile.loaded = true;
    if (!outProfile.firstName.empty()) {
        loggedInUser_ = outProfile.firstName + (outProfile.lastName.empty() ? "" : (" " + outProfile.lastName));
    }
    LOG_INFO("MTPROTO", "Loaded profile: id=%lld @%s",
             static_cast<long long>(outProfile.userId), outProfile.username.c_str());
    return true;
}

bool MtprotoClient::updateProfile(const std::string& firstName, const std::string& lastName, const std::string& about, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0x78515775u); // account.updateProfile
    writeU32(body, 7);           // flags: first_name(1) | last_name(2) | about(4)
    writeString(body, firstName);
    writeString(body, lastName);
    writeString(body, about);
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    LOG_INFO("MTPROTO", "Updated TG profile (%s %s)", firstName.c_str(), lastName.c_str());
    return true;
}

bool MtprotoClient::updateUsername(const std::string& username, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::string clean = username;
    if (!clean.empty() && clean[0] == '@') clean.erase(clean.begin());

    std::vector<uint8_t> body, resp;
    writeU32(body, 0x3e0bdd7cu); // account.updateUsername
    writeString(body, clean);
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    LOG_INFO("MTPROTO", "Updated username to @%s", clean.c_str());
    return true;
}

bool MtprotoClient::fetchDialogs(std::vector<TgDialog>& outDialogs, int limit, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    LOG_INFO("MTPROTO", "Fetching dialogs (limit=%d)...", limit);
    std::vector<uint8_t> body, resp;
    writeU32(body, 0xa0f4cb4fu); // messages.getDialogs
    writeU32(body, 0);           // flags
    writeU32(body, 0);           // offset_date
    writeU32(body, 0);           // offset_id
    writeU32(body, 0x7f3b18eau); // offset_peer = inputPeerEmpty
    writeU32(body, static_cast<uint32_t>(limit));
    writeU64(body, 0);           // hash

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;

    TlDecoder dec(resp.data(), resp.size());
    TlVal root;
    if (!dec.decodeObject(root)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Decode dialogs failed (ctor=%08x off=%zu)", dec.unknownCtor(), dec.failOff());
        outErr = buf;
        LOG_ERR("MTPROTO", "%s trace=%s", outErr.c_str(), dec.failTrace().c_str());
        return false;
    }

    struct UserInfo { std::string title, username; int64_t hash = 0, photoId = 0; int32_t photoDcId = 0; bool bot = false, verified = false, self = false; };
    struct ChatInfo { std::string title, username; int64_t hash = 0, photoId = 0; int32_t photoDcId = 0; bool isChannel = false, isGroup = false, verified = false; };
    std::unordered_map<int64_t, UserInfo> usersMap;
    std::unordered_map<int64_t, ChatInfo> chatsMap;

    if (const auto* usersVec = root.getVec("users")) {
        for (const auto& u : *usersVec) {
            int64_t uid = u.getInt("id");
            UserInfo ui;
            std::string fn = u.getStr("first_name");
            std::string ln = u.getStr("last_name");
            ui.title = fn + (ln.empty() ? "" : (" " + ln));
            ui.username = u.getStr("username");
            if (ui.title.empty()) ui.title = ui.username.empty() ? ("User " + std::to_string(uid)) : ("@" + ui.username);
            ui.hash = u.getInt("access_hash");
            ui.bot = u.flag(14);
            ui.verified = u.flag(17);
            ui.self = u.flag(10);
            if (ui.self) ui.title = "Saved Messages";
            if (const TlVal* ph = u.getObj("photo")) {
                if (ph->ctor == 0x82d1f706u) {
                    ui.photoId = ph->getInt("photo_id");
                    ui.photoDcId = static_cast<int32_t>(ph->getInt("dc_id"));
                }
            }
            usersMap[uid] = std::move(ui);
        }
    }

    if (const auto* chatsVec = root.getVec("chats")) {
        for (const auto& c : *chatsVec) {
            int64_t cid = c.getInt("id");
            ChatInfo ci;
            ci.title = c.getStr("title");
            if (ci.title.empty()) ci.title = "Chat " + std::to_string(cid);
            ci.username = c.getStr("username");
            ci.hash = c.getInt("access_hash");
            // TL_channel (broadcast=flag 5, megagroup=flag 8), TL_chat is always a basic group
            bool isChanCtor = (c.ctor == 0x7ad15240u || c.ctor == 0x1981ea7eu || c.ctor == 0x83259464u || c.ctor == 0x17d493d5u);
            if (isChanCtor) {
                ci.isChannel = c.flag(5);
                ci.isGroup = !ci.isChannel;
                ci.verified = c.flag(7);
            } else {
                ci.isGroup = true;
            }
            if (const TlVal* ph = c.getObj("photo")) {
                if (ph->ctor == 0x1c6e1c11u) {
                    ci.photoId = ph->getInt("photo_id");
                    ci.photoDcId = static_cast<int32_t>(ph->getInt("dc_id"));
                }
            }
            chatsMap[cid] = std::move(ci);
        }
    }

    auto peerKey = [](PeerKind k, int64_t id) -> uint64_t {
        return (static_cast<uint64_t>(k) << 60) | (static_cast<uint64_t>(id) & 0x0FFFFFFFFFFFFFFFULL);
    };
    auto parsePeer = [](const TlVal* p, PeerKind& outK, int64_t& outId) -> bool {
        if (!p) return false;
        if (p->ctor == 0x59511722u || p->ctor == 0x9db1bc6du) { outK = PeerKind::User; outId = p->getInt("user_id"); return true; }
        if (p->ctor == 0x36c6019au || p->ctor == 0xbad0e5bbu) { outK = PeerKind::Chat; outId = p->getInt("chat_id"); return true; }
        if (p->ctor == 0xa2a5371eu || p->ctor == 0xbddde532u) { outK = PeerKind::Channel; outId = p->getInt("channel_id"); return true; }
        return false;
    };

    bool showSec = cfg_ ? cfg_->showSeconds : true;
    struct MsgPreview { std::string text, timeStr; };
    std::unordered_map<uint64_t, MsgPreview> topMsgMap;
    if (const auto* msgsVec = root.getVec("messages")) {
        for (const auto& m : *msgsVec) {
            PeerKind mk{};
            int64_t mid = 0;
            if (!parsePeer(m.getObj("peer_id"), mk, mid)) continue;
            int32_t msgId = static_cast<int32_t>(m.getInt("id"));
            uint64_t mapKey = (peerKey(mk, mid) ^ (static_cast<uint64_t>(msgId) * 0x9e3779b97f4a7c15ULL));
            MsgPreview mp;
            mp.text = extractMsgText(m);
            mp.timeStr = formatTgTime(static_cast<int32_t>(m.getInt("date")), showSec);
            topMsgMap[mapKey] = std::move(mp);
        }
    }

    std::vector<TgDialog> parsed;
    if (const auto* dlgsVec = root.getVec("dialogs")) {
        for (const auto& d : *dlgsVec) {
            if (d.ctor == 0x71bd134cu) continue; // skip TL_dialogFolder
            PeerKind pk{};
            int64_t pid = 0;
            if (!parsePeer(d.getObj("peer"), pk, pid)) continue;

            TgDialog dlg;
            dlg.kind = pk;
            dlg.id = pid;
            dlg.topMessageId = static_cast<int32_t>(d.getInt("top_message"));
            dlg.unreadCount = static_cast<int32_t>(d.getInt("unread_count"));
            dlg.isPinned = d.flag(2);

            if (pk == PeerKind::User) {
                auto it = usersMap.find(pid);
                if (it != usersMap.end()) {
                    dlg.title = it->second.title;
                    dlg.username = it->second.username;
                    dlg.accessHash = it->second.hash;
                    dlg.photoId = it->second.photoId;
                    dlg.photoDcId = it->second.photoDcId;
                    dlg.isBot = it->second.bot;
                    dlg.isVerified = it->second.verified;
                    dlg.isSelf = it->second.self;
                } else {
                    dlg.title = "User " + std::to_string(pid);
                }
            } else {
                auto it = chatsMap.find(pid);
                if (it != chatsMap.end()) {
                    dlg.title = it->second.title;
                    dlg.username = it->second.username;
                    dlg.accessHash = it->second.hash;
                    dlg.photoId = it->second.photoId;
                    dlg.photoDcId = it->second.photoDcId;
                    dlg.isChannel = it->second.isChannel;
                    dlg.isGroup = it->second.isGroup;
                    dlg.isVerified = it->second.verified;
                } else {
                    dlg.title = (pk == PeerKind::Channel ? "Channel " : "Group ") + std::to_string(pid);
                    dlg.isChannel = (pk == PeerKind::Channel);
                    dlg.isGroup = (pk == PeerKind::Chat);
                }
            }

            uint64_t mapKey = (peerKey(pk, pid) ^ (static_cast<uint64_t>(dlg.topMessageId) * 0x9e3779b97f4a7c15ULL));
            auto mit = topMsgMap.find(mapKey);
            if (mit != topMsgMap.end()) {
                dlg.lastPreview = mit->second.text;
                dlg.timeStr = mit->second.timeStr;
            }
            parsed.push_back(std::move(dlg));
        }
    }

    for (auto& dialog : parsed) {
        if (dialog.kind == PeerKind::User) continue;
        std::vector<uint8_t> fullBody, fullResp;
        if (dialog.kind == PeerKind::Channel) {
            writeU32(fullBody, 0x08736a09u); // channels.getFullChannel
            writeU32(fullBody, 0xf35aec28u); // inputChannel
            writeU64(fullBody, static_cast<uint64_t>(dialog.id));
            writeU64(fullBody, static_cast<uint64_t>(dialog.accessHash));
        } else if (dialog.kind == PeerKind::Chat) {
            writeU32(fullBody, 0xaeb00b34u); // messages.getFullChat
            writeU64(fullBody, static_cast<uint64_t>(dialog.id));
        } else continue;
        std::string fullErr;
        if (!sendEncryptedRpc(fullBody, fullResp, fullErr) || checkRpcErrorBytes(fullResp, fullErr)) continue;
        TlDecoder fullDec(fullResp.data(), fullResp.size());
        TlVal fullRoot;
        if (!fullDec.decodeObject(fullRoot)) continue;
        const TlVal* chat = fullRoot.getObj("full_chat");
        const TlVal* available = chat ? chat->getObj("available_reactions") : nullptr;
        if (!available) continue;
        if (available->ctor == 0x52928bcau) {
            // All standard reactions are allowed. Use Telegram's canonical emoticon strings
            // (note: "❤" has no U+FE0F variation selector, otherwise the server rejects it).
            dialog.availableReactions = {
                "\xF0\x9F\x91\x8D", "\xF0\x9F\x91\x8E", "\xE2\x9D\xA4", "\xF0\x9F\x94\xA5",
                "\xF0\x9F\xA5\xB0", "\xF0\x9F\x91\x8F", "\xF0\x9F\x98\x81", "\xF0\x9F\xA4\x94",
                "\xF0\x9F\xA4\xAF", "\xF0\x9F\x98\xB1", "\xF0\x9F\xA4\xAC", "\xF0\x9F\x98\xA2",
                "\xF0\x9F\x8E\x89", "\xF0\x9F\xA4\xA9", "\xF0\x9F\xA4\xAE", "\xF0\x9F\x92\xA9",
                "\xF0\x9F\x98\xA1", "\xF0\x9F\xA5\xB1", "\xF0\x9F\xA4\xA1", "\xF0\x9F\xA5\xB4",
                "\xF0\x9F\x98\x8D", "\xF0\x9F\x90\xB3", "\xF0\x9F\x8C\xAD", "\xF0\x9F\x92\xAF",
                "\xE2\x9A\xA1", "\xF0\x9F\x8D\xBE", "\xF0\x9F\x92\x94", "\xF0\x9F\xA4\xA8",
                "\xF0\x9F\x98\x90", "\xF0\x9F\x8C\x9A", "\xF0\x9F\xA4\x93", "\xF0\x9F\x98\x87",
                "\xF0\x9F\x98\xA8", "\xF0\x9F\xA4\x9D", "\xE2\x9C\x8D", "\xF0\x9F\xA5\xB8",
                "\xF0\x9F\x8D\x8C", "\xF0\x9F\x8D\x93", "\xF0\x9F\x92\x85", "\xF0\x9F\xA4\x99",
                "\xF0\x9F\x8E\x85", "\xF0\x9F\x86\x92", "\xF0\x9F\x92\x98"
            };
        } else if (available->ctor == 0x661d4037u) {
            if (const auto* reactions = available->getVec("reactions")) {
                for (const auto& reaction : *reactions) {
                    if (reaction.ctor == 0x1b2286b8u) {
                        std::string emoji = reaction.getStr("emoticon");
                        if (!emoji.empty()) dialog.availableReactions.push_back(std::move(emoji));
                    }
                }
            }
        }
    }

    outDialogs = std::move(parsed);
    LOG_INFO("MTPROTO", "Fetched %zu dialogs OK!", outDialogs.size());
    return true;
}

bool MtprotoClient::fetchHistory(TgDialog& dlg, int limit, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    LOG_INFO("MTPROTO", "Fetching history for %s (id=%lld)...", dlg.title.c_str(), static_cast<long long>(dlg.id));
    std::vector<uint8_t> body, resp;
    writeU32(body, 0x4423e6c5u); // messages.getHistory
    writeInputPeer(body, dlg);
    writeU32(body, 0); // offset_id
    writeU32(body, 0); // offset_date
    writeU32(body, 0); // add_offset
    writeU32(body, static_cast<uint32_t>(limit));
    writeU32(body, 0); // max_id
    writeU32(body, 0); // min_id
    writeU64(body, 0); // hash

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;

    TlDecoder dec(resp.data(), resp.size());
    TlVal root;
    if (!dec.decodeObject(root)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Decode history failed (ctor=%08x off=%zu)", dec.unknownCtor(), dec.failOff());
        outErr = buf;
        LOG_ERR("MTPROTO", "%s trace=%s", outErr.c_str(), dec.failTrace().c_str());
        return false;
    }

    std::unordered_map<int64_t, std::string> namesMap;
    if (const auto* usersVec = root.getVec("users")) {
        for (const auto& u : *usersVec) {
            std::string fn = u.getStr("first_name");
            std::string ln = u.getStr("last_name");
            std::string name = fn + (ln.empty() ? "" : (" " + ln));
            if (name.empty()) name = u.getStr("username", "User");
            namesMap[u.getInt("id")] = name;
        }
    }
    if (const auto* chatsVec = root.getVec("chats")) {
        for (const auto& c : *chatsVec) {
            std::string t = c.getStr("title");
            if (!t.empty()) namesMap[-c.getInt("id")] = t;
        }
    }

    bool showSec = cfg_ ? cfg_->showSeconds : true;
    std::vector<TgMessage> msgs;
    if (const auto* msgsVec = root.getVec("messages")) {
        for (auto it = msgsVec->rbegin(); it != msgsVec->rend(); ++it) {
            const TlVal& m = *it;
            if (m.ctor == 0x90a6ca84u) continue; // skip empty
            TgMessage tm;
            tm.id = static_cast<int32_t>(m.getInt("id"));
            tm.date = static_cast<int32_t>(m.getInt("date"));
            tm.timeStr = formatTgTime(tm.date, showSec);
            tm.outgoing = m.flag(1);
            tm.text = extractMsgText(m);
            if (const TlVal* reactions = m.getObj("reactions")) {
                if (const auto* counts = reactions->getVec("results")) {
                    for (const auto& count : *counts) {
                        const TlVal* reaction = count.getObj("reaction");
                        if (!reaction || reaction->ctor != 0x1b2286b8u) continue;
                        TgReaction r;
                        r.emoji = reaction->getStr("emoticon");
                        r.count = static_cast<int32_t>(count.getInt("count"));
                        r.chosen = (count.getInt("flags") & 1) != 0;
                        if (!r.emoji.empty() && r.count > 0) tm.reactions.push_back(std::move(r));
                    }
                }
            }
            if (cfg_ && cfg_->filterZalgo) {
                tm.text = filterZalgoUtf8(tm.text);
            }
            extractMediaInfo(m, tm);
            if (const TlVal* rep = m.getObj("reply_to")) {
                tm.replyToMsgId = static_cast<int32_t>(rep->getInt("reply_to_msg_id"));
                tm.replyToText = rep->getStr("quote_text");
            }

            if (tm.outgoing && !dlg.isChannel) {
                tm.sender = "You";
            } else if (const TlVal* from = m.getObj("from_id")) {
                if (from->ctor == 0x59511722u) {
                    auto nit = namesMap.find(from->getInt("user_id"));
                    tm.sender = (nit != namesMap.end()) ? nit->second : "User";
                } else if (from->ctor == 0xa2a5371eu) {
                    auto nit = namesMap.find(-from->getInt("channel_id"));
                    tm.sender = (nit != namesMap.end()) ? nit->second : dlg.title;
                } else {
                    tm.sender = dlg.title;
                }
            } else {
                tm.sender = dlg.title;
            }
            msgs.push_back(std::move(tm));
        }
    }

    std::unordered_map<int32_t, size_t> msgIdxById;
    for (size_t i = 0; i < msgs.size(); ++i) msgIdxById[msgs[i].id] = i;
    for (auto& tm : msgs) {
        if (tm.replyToMsgId <= 0) continue;
        auto it = msgIdxById.find(tm.replyToMsgId);
        if (it != msgIdxById.end()) {
            const TgMessage& replied = msgs[it->second];
            tm.replyToSender = replied.sender;
            if (tm.replyToText.empty()) tm.replyToText = replied.text;
        } else {
            tm.replyToSender = "Reply";
            if (tm.replyToText.empty()) tm.replyToText = "Message #" + std::to_string(tm.replyToMsgId);
        }
    }

    dlg.messages = std::move(msgs);
    dlg.historyLoaded = true;
    if (!dlg.messages.empty()) {
        dlg.lastPreview = dlg.messages.back().text;
        dlg.timeStr = dlg.messages.back().timeStr;
    }
    LOG_INFO("MTPROTO", "Fetched %zu messages for %s", dlg.messages.size(), dlg.title.c_str());
    return true;
}

bool MtprotoClient::sendPeerMessage(TgDialog& dlg, const std::string& text, std::string& outErr, int32_t replyToMsgId) {
    if (text.empty()) return false;
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    uint64_t rndId = 0;
    randomBytes(reinterpret_cast<uint8_t*>(&rndId), sizeof(rndId));

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xfef48f62u); // messages.sendMessage
    writeU32(body, replyToMsgId > 0 ? 1u : 0u); // flags: bit 0 = reply_to
    writeInputPeer(body, dlg);
    if (replyToMsgId > 0) {
        writeU32(body, 0x75c1ad70u); // inputReplyToMessage
        writeU32(body, 0); // flags
        writeU32(body, static_cast<uint32_t>(replyToMsgId));
    }
    writeString(body, text);
    writeU64(body, rndId);

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;

    TgMessage tm;
    tm.id = dlg.topMessageId + 1;
    tm.date = static_cast<int32_t>(std::time(nullptr) + timeOffset_);
    tm.timeStr = formatTgTime(tm.date, cfg_ ? cfg_->showSeconds : true);
    tm.sender = "You";
    tm.text = text;
    tm.outgoing = true;
    if (replyToMsgId > 0) {
        tm.replyToMsgId = replyToMsgId;
        for (const auto& replied : dlg.messages) {
            if (replied.id == replyToMsgId) {
                tm.replyToSender = replied.sender;
                tm.replyToText = replied.text;
                break;
            }
        }
        if (tm.replyToSender.empty()) tm.replyToSender = "Reply";
        if (tm.replyToText.empty()) tm.replyToText = "Message #" + std::to_string(replyToMsgId);
    }
    dlg.messages.push_back(std::move(tm));
    dlg.lastPreview = "You: " + text;
    LOG_INFO("MTPROTO", "Sent message to %s", dlg.title.c_str());
    return true;
}

bool MtprotoClient::sendPeerReaction(TgDialog& dlg, TgMessage& message, const std::string& emoji, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (message.id <= 0) { outErr = "Message has no server ID"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xd30d78d4u); // messages.sendReaction
    bool removing = emoji.empty();
    writeU32(body, removing ? 0u : 1u); // flags: reaction vector present only when setting
    writeInputPeer(body, dlg);
    writeU32(body, static_cast<uint32_t>(message.id));
    if (!removing) {
        writeU32(body, 0x1cb5c415u); // Vector
        writeU32(body, 1u);

        writeU32(body, 0x1b2286b8u); // reactionEmoji
        writeString(body, emoji);
    }

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) {
        if (outErr.find("REACTION_INVALID") != std::string::npos)
            outErr = "This reaction is not allowed in this chat/channel";
        return false;
    }
    if (!emoji.empty()) {
        bool found = false;
        for (auto& reaction : message.reactions) {
            if (reaction.emoji == emoji) {
                reaction.chosen = !reaction.chosen;
                if (reaction.chosen) ++reaction.count;
                else reaction.count = std::max(0, reaction.count - 1);
                found = true;
                break;
            }
        }
        if (!found) message.reactions.push_back({emoji, 1, true});
        message.reactions.erase(std::remove_if(message.reactions.begin(), message.reactions.end(),
            [](const TgReaction& r) { return r.count <= 0; }), message.reactions.end());
    } else {
        for (auto& reaction : message.reactions) {
            if (reaction.chosen) reaction.count = std::max(0, reaction.count - 1);
            reaction.chosen = false;
        }
        message.reactions.erase(std::remove_if(message.reactions.begin(), message.reactions.end(),
            [](const TgReaction& r) { return r.count <= 0; }), message.reactions.end());
    }
    return true;
}

bool MtprotoClient::forwardPeerMessage(TgDialog& from, const TgMessage& message, TgDialog& to, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (message.id <= 0) { outErr = "Message has no server ID"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0x33963bf9u); // messages.forwardMessages
    writeU32(body, 0); // flags
    writeU32(body, 0x1cb5c415u); // vector
    writeU32(body, 1);
    writeU32(body, static_cast<uint32_t>(message.id));
    writeU32(body, 0x1cb5c415u); // random_id vector
    writeU32(body, 1);
    uint64_t randomId = 0;
    randomBytes(reinterpret_cast<uint8_t*>(&randomId), sizeof(randomId));
    writeU64(body, randomId);
    writeInputPeer(body, from);
    writeInputPeer(body, to);

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    return true;
}

bool MtprotoClient::editPeerMessage(TgDialog& dlg, TgMessage& message, const std::string& text, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!message.outgoing) { outErr = "Only your own messages can be edited"; return false; }
    if (message.id <= 0) { outErr = "Message has no server ID"; return false; }
    if (text.empty()) { outErr = "Message text cannot be empty"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xb106e66cu); // messages.editMessage
    writeU32(body, 1u << 11); // flags: bit 11 = message present
    writeInputPeer(body, dlg);
    writeU32(body, static_cast<uint32_t>(message.id));
    writeString(body, text);

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    message.text = text;
    if (!dlg.messages.empty() && dlg.messages.back().id == message.id) dlg.lastPreview = text;
    return true;
}

bool MtprotoClient::deletePeerMessage(TgDialog& dlg, const TgMessage& message, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (message.id <= 0) { outErr = "Message has no server ID"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    if (dlg.kind == PeerKind::Channel) {
        writeU32(body, 0x84c1fd4eu); // channels.deleteMessages
        writeU32(body, 0x27bcbbfcu); // inputChannel
        writeU64(body, static_cast<uint64_t>(dlg.id));
        writeU64(body, static_cast<uint64_t>(dlg.accessHash));
        writeU32(body, 0x1cb5c415u); // vector
        writeU32(body, 1);
        writeU32(body, static_cast<uint32_t>(message.id));
    } else {
        writeU32(body, 0xe58e95d2u); // messages.deleteMessages
        writeU32(body, 0); // flags
        writeU32(body, 0x1cb5c415u); // vector
        writeU32(body, 1);
        writeU32(body, static_cast<uint32_t>(message.id));
    }

    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    auto it = std::find_if(dlg.messages.begin(), dlg.messages.end(), [&](const TgMessage& m) { return m.id == message.id; });
    if (it != dlg.messages.end()) dlg.messages.erase(it);
    if (!dlg.messages.empty()) dlg.lastPreview = dlg.messages.back().text;
    else dlg.lastPreview.clear();
    return true;
}

bool MtprotoClient::fetchPrivacy(bool phoneKey, int& outMode, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xdadbc950u); // account.getPrivacy
    writeU32(body, phoneKey ? 0x0352dafau : 0x4f96cb18u);
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;

    TlDecoder dec(resp.data(), resp.size());
    TlVal root;
    if (!dec.decodeObject(root)) { outErr = "Decode privacy failed"; return false; }
    outMode = 1;
    if (const auto* rules = root.getVec("rules")) {
        for (const auto& r : *rules) {
            if (r.ctor == 0x65427b82u) { outMode = 0; break; }
            if (r.ctor == 0xfffe1bacu) { outMode = 1; break; }
            if (r.ctor == 0x8b73e763u) { outMode = 2; break; }
        }
    }
    return true;
}

bool MtprotoClient::setPrivacy(bool phoneKey, int mode, std::string& outErr) {
    if (!isAuthorized()) { outErr = "Not authorized"; return false; }
    if (!ensureConnected(outErr)) return false;

    std::vector<uint8_t> body, resp;
    writeU32(body, 0xc9f81ce8u); // account.setPrivacy
    writeU32(body, phoneKey ? 0x0352dafau : 0x4f96cb18u);
    writeU32(body, 0x1cb5c415u); // vector
    writeU32(body, 1);
    uint32_t ruleCtor = (mode == 0) ? 0x184b35ceu : (mode == 1 ? 0x0d09e07bu : 0xd66b66c9u);
    writeU32(body, ruleCtor);
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    LOG_INFO("MTPROTO", "Updated privacy key=%d mode=%d", phoneKey ? 1 : 0, mode);
    return true;
}

bool MtprotoClient::exportAuthToDc(int dcId, int64_t& outId, std::vector<uint8_t>& outBytes, std::string& outErr) {
    std::vector<uint8_t> body, resp;
    writeU32(body, 0xe5bfffcdu); // auth.exportAuthorization
    writeU32(body, static_cast<uint32_t>(dcId));
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    if (resp.size() < 16 || readU32(resp.data()) != 0xb434e2b8u) {
        outErr = "Invalid exportedAuthorization";
        return false;
    }
    outId = static_cast<int64_t>(readU64(resp.data() + 4));
    size_t off = 12;
    return readBytes(resp, off, outBytes);
}

bool MtprotoClient::importAuthFromDc(int64_t id, const std::vector<uint8_t>& bytes, std::string& outErr) {
    if (!ensureConnected(outErr)) return false;
    std::vector<uint8_t> body, resp;
    writeU32(body, 0xa57a7dadu); // auth.importAuthorization
    writeU64(body, static_cast<uint64_t>(id));
    writeBytes(body, bytes.data(), bytes.size());
    if (!sendEncryptedRpc(body, resp, outErr)) return false;
    if (checkRpcErrorBytes(resp, outErr)) return false;
    authState_ = AuthState::Authorized;
    return true;
}

namespace {
std::string dcHostForId(int dcId, const std::string& baseDcIp) {
    if (baseDcIp.size() >= 7 && baseDcIp.compare(baseDcIp.size() - 7, 7, ".extera") == 0) {
        return "dc" + std::to_string(dcId) + ".extera";
    }
    switch (dcId) {
        case 1: return "149.154.175.53";
        case 3: return "149.154.175.100";
        case 4: return "149.154.167.91";
        case 5: return "91.108.56.130";
        case 2:
        default: return "149.154.167.50";
    }
}
} // namespace

MtprotoClient* MtprotoClient::getFileClientForDc(int dcId, std::string& outErr) {
    const ExteraSwitchConfig* baseCfg = activeCfg();
    if (!baseCfg) { outErr = "No config"; return nullptr; }
    int homeDc = baseCfg->dcId;
    if (dcId <= 0) dcId = homeDc;

    auto it = dcPool_.find(dcId);
    if (it != dcPool_.end() && it->second->isAuthorized()) {
        return it->second.get();
    }

    auto cli = cloneForDc(dcId, outErr);
    if (!cli) return nullptr;

    MtprotoClient* ptr = cli.get();
    dcPool_[dcId] = std::move(cli);
    return ptr;
}

std::unique_ptr<MtprotoClient> MtprotoClient::cloneForDc(int dcId, std::string& outErr) {
    const ExteraSwitchConfig* baseCfg = activeCfg();
    if (!baseCfg) { outErr = "No config"; return nullptr; }
    int homeDc = baseCfg->dcId;
    if (dcId <= 0) dcId = homeDc;

    auto cli = std::make_unique<MtprotoClient>();
    cli->overrideCfg_ = *baseCfg;
    cli->overrideCfg_.dcId = dcId;
    cli->overrideCfg_.dcIp = dcHostForId(dcId, baseCfg->dcIp);
    cli->hasOverrideCfg_ = true;

    if (dcId == homeDc) {
        std::memcpy(cli->authKey_, authKey_, sizeof(authKey_));
        cli->authKeyId_ = authKeyId_;
        cli->serverSalt_ = serverSalt_;
        cli->timeOffset_ = timeOffset_;
        cli->hasAuthKey_ = true;
        cli->authState_ = AuthState::Authorized;
    } else {
        int64_t expId = 0;
        std::vector<uint8_t> expBytes;
        if (!exportAuthToDc(dcId, expId, expBytes, outErr)) return nullptr;
        if (!cli->importAuthFromDc(expId, expBytes, outErr)) return nullptr;
    }
    return cli;
}

bool MtprotoClient::downloadLocation(int dcId, const std::vector<uint8_t>& inputFileLoc, const std::string& destPath, size_t maxBytes, std::string& outErr) {
    struct stat st{};
    if (stat(destPath.c_str(), &st) == 0 && st.st_size > 0) return true;

    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/exteraSwitch", 0777);
    mkdir("sdmc:/switch/exteraSwitch/cache", 0777);

    int curDc = dcId;
    for (int hop = 0; hop < 2; ++hop) {
        MtprotoClient* fc = getFileClientForDc(curDc, outErr);
        if (!fc) return false;
        if (!fc->ensureConnected(outErr)) return false;

        std::vector<uint8_t> fileData;
        size_t offset = 0;
        constexpr uint32_t kChunk = 65536;
        bool migrated = false;

        while (offset < maxBytes) {
            std::vector<uint8_t> body, resp;
            writeU32(body, 0xbe5335beu); // upload.getFile
            writeU32(body, 0);           // flags
            body.insert(body.end(), inputFileLoc.begin(), inputFileLoc.end());
            writeU64(body, static_cast<uint64_t>(offset));
            writeU32(body, kChunk);

            if (!fc->sendEncryptedRpc(body, resp, outErr)) return false;
            if (checkRpcErrorBytes(resp, outErr)) {
                size_t mp = outErr.find("FILE_MIGRATE_");
                if (mp != std::string::npos) {
                    curDc = std::atoi(outErr.c_str() + mp + 13);
                    migrated = true;
                    break;
                }
                return false;
            }
            if (resp.size() < 12 || readU32(resp.data()) != 0x096a18d5u) {
                outErr = "Unexpected upload.getFile ctor";
                return false;
            }
            // skip type(4) + mtime(4)
            size_t boff = 12;
            std::vector<uint8_t> chunkBytes;
            if (!readBytes(resp, boff, chunkBytes)) {
                outErr = "Failed to parse upload.file bytes";
                return false;
            }
            if (chunkBytes.empty()) break;
            fileData.insert(fileData.end(), chunkBytes.begin(), chunkBytes.end());
            offset += chunkBytes.size();
            if (chunkBytes.size() < kChunk) break;
        }
        if (migrated) continue;
        if (fileData.empty()) return false;

        FILE* f = std::fopen(destPath.c_str(), "wb");
        if (!f) { outErr = "Cache fopen failed"; return false; }
        std::fwrite(fileData.data(), 1, fileData.size(), f);
        std::fclose(f);
        LOG_INFO("MEDIA", "Downloaded %zu bytes -> %s", fileData.size(), destPath.c_str());
        return true;
    }
    return false;
}

bool MtprotoClient::downloadDialogAvatar(TgDialog& dlg) {
    if (dlg.avatarTried) return !dlg.avatarPath.empty();
    dlg.avatarTried = true;
    if (dlg.photoId == 0) return false;

    std::string path = "sdmc:/switch/exteraSwitch/cache/av_" +
                       std::to_string(static_cast<int>(dlg.kind)) + "_" +
                       std::to_string(dlg.id) + "_" +
                       std::to_string(dlg.photoId) + ".jpg";
    std::vector<uint8_t> loc;
    writeU32(loc, 0x37257e99u); // inputPeerPhotoFileLocation
    writeU32(loc, 0);           // small (160x160)
    writeInputPeer(loc, dlg);
    writeU64(loc, static_cast<uint64_t>(dlg.photoId));

    std::string err;
    if (downloadLocation(dlg.photoDcId, loc, path, 262144, err)) {
        dlg.avatarPath = path;
        return true;
    }
    return false;
}

bool MtprotoClient::downloadProfileAvatar(TgUserProfile& prof) {
    if (prof.avatarTried) return !prof.avatarPath.empty();
    prof.avatarTried = true;
    if (prof.photoId == 0) return false;

    std::string path = "sdmc:/switch/exteraSwitch/cache/av_self_" + std::to_string(prof.photoId) + ".jpg";
    std::vector<uint8_t> loc;
    writeU32(loc, 0x37257e99u); // inputPeerPhotoFileLocation
    writeU32(loc, 0);
    writeU32(loc, 0x7da07ec9u); // inputPeerSelf
    writeU64(loc, static_cast<uint64_t>(prof.photoId));

    std::string err;
    if (downloadLocation(prof.photoDcId, loc, path, 262144, err)) {
        prof.avatarPath = path;
        return true;
    }
    return false;
}

bool MtprotoClient::downloadMessageMedia(TgMessage& msg, bool highRes) {
    if (!highRes && msg.mediaTried) return !msg.mediaPath.empty();
    msg.mediaTried = true;
    if (msg.mediaKind == TgMediaKind::None || msg.mediaId == 0) return false;
    if (msg.mediaThumbSize.empty() && msg.hasVideo) return false; // video itself is streamed, only download thumb here

    std::string sz = msg.mediaThumbSize;
    if (highRes && msg.mediaIsPhoto) sz = "x";

    std::string path = "sdmc:/switch/exteraSwitch/cache/med_" +
                       std::to_string(msg.mediaId) + "_" +
                       (sz.empty() ? "full" : sz) + ".bin";
    std::vector<uint8_t> loc;
    writeU32(loc, msg.mediaIsPhoto ? 0x40181ffeu : 0xbad07584u);
    writeU64(loc, static_cast<uint64_t>(msg.mediaId));
    writeU64(loc, static_cast<uint64_t>(msg.mediaAccessHash));
    writeBytes(loc, msg.mediaFileRef.data(), msg.mediaFileRef.size());
    writeString(loc, sz);

    std::string err;
    if (downloadLocation(msg.mediaDcId, loc, path, 524288, err)) {
        msg.mediaPath = path;
        return true;
    }
    if (highRes && sz != msg.mediaThumbSize) {
        return downloadMessageMedia(msg, false);
    }
    return false;
}

bool MtprotoClient::readFileChunk(int& ioDcId, const std::vector<uint8_t>& inputFileLoc,
                                  int64_t offset, uint32_t limit, std::vector<uint8_t>& outChunk, std::string& outErr) {
    for (int hop = 0; hop < 2; ++hop) {
        MtprotoClient* fc = getFileClientForDc(ioDcId, outErr);
        if (!fc || !fc->ensureConnected(outErr)) return false;

        std::vector<uint8_t> body, resp;
        writeU32(body, 0xbe5335beu); // upload.getFile
        writeU32(body, 0);           // flags
        body.insert(body.end(), inputFileLoc.begin(), inputFileLoc.end());
        writeU64(body, static_cast<uint64_t>(offset));
        writeU32(body, limit);

        if (!fc->sendEncryptedRpc(body, resp, outErr)) return false;
        if (checkRpcErrorBytes(resp, outErr)) {
            size_t mp = outErr.find("FILE_MIGRATE_");
            if (mp != std::string::npos) {
                ioDcId = std::atoi(outErr.c_str() + mp + 13);
                continue;
            }
            return false;
        }
        if (resp.size() < 12 || readU32(resp.data()) != 0x096a18d5u) {
            outErr = "Unexpected upload.getFile ctor";
            return false;
        }
        size_t boff = 12;
        return readBytes(resp, boff, outChunk);
    }
    return false;
}
