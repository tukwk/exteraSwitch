#include "video_player.hpp"
#include "gfx_cache.hpp"
#include "logger.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {
constexpr uint32_t kDefaultChunkSize = 524288; // 512 KB aligned for Telegram upload.getFile
constexpr size_t kMaxCachedChunks = 8;        // Max 4 MB in RAM, zero disk writes
constexpr int kPrefetchAhead = 3;             // Keep 3 chunks (1.5 MB) buffered ahead

struct CachedChunk {
    int64_t offset = 0;
    std::vector<uint8_t> data;
    bool isEof = false;
};

struct StreamSource {
    std::unique_ptr<MtprotoClient> netClient;
    int dcId = 2;
    std::vector<uint8_t> loc;
    int64_t totalSize = 0;
    uint32_t chunkSize = kDefaultChunkSize;
    std::atomic<int64_t> pos{0};

    std::mutex mtx;
    std::condition_variable cv;
    std::deque<CachedChunk> cache;
    int64_t urgentOffset = -1;
    std::string lastErr;
    std::atomic<bool> aborted{false};
    std::atomic<bool> failed{false};
};

void writeU32Le(std::vector<uint8_t>& buf, uint32_t v) {
    buf.push_back(v & 0xFF);
    buf.push_back((v >> 8) & 0xFF);
    buf.push_back((v >> 16) & 0xFF);
    buf.push_back((v >> 24) & 0xFF);
}

void writeU64Le(std::vector<uint8_t>& buf, uint64_t v) {
    for (int i = 0; i < 8; ++i) buf.push_back((v >> (i * 8)) & 0xFF);
}

void writeTlBytes(std::vector<uint8_t>& buf, const uint8_t* data, size_t len) {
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

bool hasChunkLocked(const StreamSource* ss, int64_t off) {
    for (const auto& c : ss->cache) {
        if (c.offset == off) return true;
    }
    return false;
}

void prefetchWorker(StreamSource* ss) {
    while (!ss->aborted.load()) {
        int64_t targetOff = -1;
        uint32_t curChunkSz = ss->chunkSize;
        {
            std::unique_lock<std::mutex> lk(ss->mtx);
            ss->cv.wait_for(lk, std::chrono::milliseconds(80), [&]() {
                if (ss->aborted.load()) return true;
                if (ss->urgentOffset >= 0 && !hasChunkLocked(ss, ss->urgentOffset)) return true;
                int64_t baseOff = (ss->pos.load() / curChunkSz) * curChunkSz;
                for (int a = 0; a <= kPrefetchAhead; ++a) {
                    int64_t cand = baseOff + static_cast<int64_t>(a) * curChunkSz;
                    if (ss->totalSize > 0 && cand >= ss->totalSize) break;
                    if (!hasChunkLocked(ss, cand)) return true;
                }
                return false;
            });
            if (ss->aborted.load()) break;

            if (ss->urgentOffset >= 0 && !hasChunkLocked(ss, ss->urgentOffset)) {
                targetOff = ss->urgentOffset;
            } else {
                int64_t baseOff = (ss->pos.load() / curChunkSz) * curChunkSz;
                for (int a = 0; a <= kPrefetchAhead; ++a) {
                    int64_t cand = baseOff + static_cast<int64_t>(a) * curChunkSz;
                    if (ss->totalSize > 0 && cand >= ss->totalSize) break;
                    if (!hasChunkLocked(ss, cand)) {
                        targetOff = cand;
                        break;
                    }
                }
            }
        }
        if (targetOff < 0) continue;

        CachedChunk cc;
        cc.offset = targetOff;
        std::string err;
        bool ok = ss->netClient->readFileChunk(ss->dcId, ss->loc, targetOff, curChunkSz, cc.data, err);
        if (!ok && err.find("LIMIT_INVALID") != std::string::npos && curChunkSz > 65536) {
            std::lock_guard<std::mutex> lk(ss->mtx);
            ss->chunkSize = 131072;
            ss->cache.clear();
            continue;
        }
        if (!ok) {
            LOG_ERR("VIDEO", "Prefetch chunk failed @%lld: %s", static_cast<long long>(targetOff), err.c_str());
            std::lock_guard<std::mutex> lk(ss->mtx);
            ss->lastErr = err;
            ss->failed.store(true);
            ss->cv.notify_all();
            break;
        }
        if (cc.data.size() < curChunkSz) {
            cc.isEof = true;
            if (ss->totalSize <= 0) ss->totalSize = targetOff + static_cast<int64_t>(cc.data.size());
        }

        {
            std::lock_guard<std::mutex> lk(ss->mtx);
            if (!hasChunkLocked(ss, targetOff)) {
                if (ss->cache.size() >= kMaxCachedChunks) ss->cache.pop_front();
                ss->cache.push_back(std::move(cc));
            }
            if (ss->urgentOffset == targetOff) ss->urgentOffset = -1;
        }
        ss->cv.notify_all();
    }
}

int avioReadPacket(void* opaque, uint8_t* buf, int bufSize) {
    auto* ss = static_cast<StreamSource*>(opaque);
    if (!ss || ss->aborted.load() || bufSize <= 0) return AVERROR_EOF;
    int64_t curPos = ss->pos.load();
    if (ss->totalSize > 0 && curPos >= ss->totalSize) return AVERROR_EOF;

    std::unique_lock<std::mutex> lk(ss->mtx);
    uint32_t cs = ss->chunkSize;
    int64_t chunkOff = (curPos / cs) * cs;
    size_t inChunkOff = static_cast<size_t>(curPos - chunkOff);

    const CachedChunk* found = nullptr;
    while (!ss->aborted.load() && !ss->failed.load()) {
        for (const auto& c : ss->cache) {
            if (c.offset == chunkOff) { found = &c; break; }
        }
        if (found) break;
        ss->urgentOffset = chunkOff;
        ss->cv.notify_all();
        ss->cv.wait_for(lk, std::chrono::milliseconds(50));
        // Recompute chunkOff if chunkSize stepped down
        if (ss->chunkSize != cs) {
            cs = ss->chunkSize;
            chunkOff = (curPos / cs) * cs;
            inChunkOff = static_cast<size_t>(curPos - chunkOff);
        }
    }

    if (!found || ss->aborted.load()) return AVERROR_EOF;
    if (inChunkOff >= found->data.size()) return AVERROR_EOF;
    size_t avail = found->data.size() - inChunkOff;
    size_t toCopy = std::min(static_cast<size_t>(bufSize), avail);
    std::memcpy(buf, found->data.data() + inChunkOff, toCopy);
    ss->pos.store(curPos + static_cast<int64_t>(toCopy));
    lk.unlock();
    ss->cv.notify_all();
    return static_cast<int>(toCopy);
}

int64_t avioSeek(void* opaque, int64_t offset, int whence) {
    auto* ss = static_cast<StreamSource*>(opaque);
    if (!ss) return -1;
    if (whence == AVSEEK_SIZE) return ss->totalSize > 0 ? ss->totalSize : -1;

    int64_t cur = ss->pos.load();
    int64_t newPos = cur;
    if (whence == SEEK_SET) newPos = offset;
    else if (whence == SEEK_CUR) newPos = cur + offset;
    else if (whence == SEEK_END) {
        if (ss->totalSize <= 0) return -1;
        newPos = ss->totalSize + offset;
    } else return -1;

    if (newPos < 0) newPos = 0;
    if (ss->totalSize > 0 && newPos > ss->totalSize) newPos = ss->totalSize;
    ss->pos.store(newPos);
    ss->cv.notify_all();
    return newPos;
}

struct HudTextEntry {
    SDL_Texture* tex = nullptr;
    int w = 0;
    int h = 0;
};

void drawHudText(SDL_Renderer* r, TTF_Font* font, std::unordered_map<std::string, HudTextEntry>& cache,
                 const std::string& text, int x, int y, SDL_Color color) {
    if (!font || text.empty()) return;
    std::string key = text + "#" + std::to_string(color.r) + "," + std::to_string(color.g) + "," + std::to_string(color.b);
    auto it = cache.find(key);
    if (it == cache.end()) {
        if (cache.size() > 64) {
            for (auto& kv : cache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
            cache.clear();
        }
        SDL_Surface* surf = TTF_RenderUTF8_Blended(font, text.c_str(), color);
        HudTextEntry e;
        if (surf) {
            e.w = surf->w;
            e.h = surf->h;
            e.tex = SDL_CreateTextureFromSurface(r, surf);
            SDL_FreeSurface(surf);
        }
        it = cache.emplace(std::move(key), e).first;
    }
    if (it->second.tex) {
        SDL_Rect dst{x, y, it->second.w, it->second.h};
        SDL_RenderCopy(r, it->second.tex, nullptr, &dst);
    }
}

std::string fmtSec(double s) {
    if (s < 0) s = 0;
    int tot = static_cast<int>(s);
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%d:%02d", tot / 60, tot % 60);
    return std::string(buf);
}
} // namespace

bool playStreamingVideo(SDL_Renderer* r, TTF_Font* fontTitle, TTF_Font* fontRegular, TTF_Font* fontSmall,
                          const ThemePalette& pal, PadState* pad, MtprotoClient& mtproto,
                          const TgMessage& msg, std::string& outErr) {
    if (!msg.hasVideo || msg.mediaId == 0) {
        outErr = "Not a video message";
        return false;
    }

    std::unordered_map<std::string, HudTextEntry> hudCache;
    auto freeHud = [&]() {
        for (auto& kv : hudCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
        hudCache.clear();
    };

    SDL_SetRenderDrawColor(r, 10, 12, 16, 255);
    SDL_RenderClear(r);
    drawHudText(r, fontTitle, hudCache, "Connecting fast video stream...", 430, 330, pal.accent);
    drawHudText(r, fontSmall, hudCache, "Streaming directly in RAM (no disk save)", 475, 370, pal.textSecondary);
    SDL_RenderPresent(r);

    auto ss = std::make_unique<StreamSource>();
    ss->dcId = msg.mediaDcId;
    ss->netClient = mtproto.cloneForDc(msg.mediaDcId, outErr);
    if (!ss->netClient) {
        freeHud();
        return false;
    }
    ss->totalSize = msg.videoSizeBytes;
    writeU32Le(ss->loc, 0xbad07584u); // inputDocumentFileLocation
    writeU64Le(ss->loc, static_cast<uint64_t>(msg.mediaId));
    writeU64Le(ss->loc, static_cast<uint64_t>(msg.mediaAccessHash));
    writeTlBytes(ss->loc, msg.mediaFileRef.data(), msg.mediaFileRef.size());
    writeTlBytes(ss->loc, nullptr, 0);

    std::thread netThread(prefetchWorker, ss.get());

    constexpr int kAvioBufSize = 131072;
    uint8_t* avioBuf = static_cast<uint8_t*>(av_malloc(kAvioBufSize));
    if (!avioBuf) {
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud(); outErr = "av_malloc failed"; return false;
    }

    AVIOContext* avio = avio_alloc_context(avioBuf, kAvioBufSize, 0, ss.get(), avioReadPacket, nullptr, avioSeek);
    if (!avio) {
        av_free(avioBuf);
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud(); outErr = "avio_alloc_context failed"; return false;
    }

    AVFormatContext* fmt = avformat_alloc_context();
    fmt->pb = avio;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    fmt->probesize = 262144;
    fmt->max_analyze_duration = 500000;

    if (avformat_open_input(&fmt, nullptr, nullptr, nullptr) < 0) {
        outErr = ss->lastErr.empty() ? "Failed to open video stream" : ss->lastErr;
        avformat_free_context(fmt);
        avio_context_free(&avio);
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud();
        return false;
    }
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        outErr = "Failed to probe video stream";
        avformat_close_input(&fmt);
        avio_context_free(&avio);
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud();
        return false;
    }

    int vIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    int aIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (vIdx < 0) {
        outErr = "No video track found";
        avformat_close_input(&fmt);
        avio_context_free(&avio);
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud();
        return false;
    }

    const AVCodec* vCodec = avcodec_find_decoder(fmt->streams[vIdx]->codecpar->codec_id);
    AVCodecContext* vCtx = vCodec ? avcodec_alloc_context3(vCodec) : nullptr;
    if (vCtx) {
        vCtx->thread_count = 3;
        vCtx->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    }
    if (!vCtx || avcodec_parameters_to_context(vCtx, fmt->streams[vIdx]->codecpar) < 0 || avcodec_open2(vCtx, vCodec, nullptr) < 0) {
        outErr = "Unsupported video codec";
        if (vCtx) avcodec_free_context(&vCtx);
        avformat_close_input(&fmt);
        avio_context_free(&avio);
        ss->aborted.store(true); ss->cv.notify_all(); netThread.join();
        freeHud();
        return false;
    }

    AVCodecContext* aCtx = nullptr;
    SwrContext* swr = nullptr;
    SDL_AudioDeviceID audioDev = 0;
    if (aIdx >= 0) {
        const AVCodec* aCodec = avcodec_find_decoder(fmt->streams[aIdx]->codecpar->codec_id);
        if (aCodec) {
            aCtx = avcodec_alloc_context3(aCodec);
            if (aCtx) aCtx->thread_count = 1;
            if (aCtx && avcodec_parameters_to_context(aCtx, fmt->streams[aIdx]->codecpar) >= 0 && avcodec_open2(aCtx, aCodec, nullptr) >= 0) {
                AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, 48000,
                                        &aCtx->ch_layout, aCtx->sample_fmt, aCtx->sample_rate, 0, nullptr) == 0 && swr_init(swr) >= 0) {
                    SDL_AudioSpec want{};
                    want.freq = 48000;
                    want.format = AUDIO_S16SYS;
                    want.channels = 2;
                    want.samples = 2048;
                    audioDev = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
                    if (audioDev != 0) SDL_PauseAudioDevice(audioDev, 0);
                }
            }
        }
    }

    int vw = vCtx->width > 0 ? vCtx->width : 640;
    int vh = vCtx->height > 0 ? vCtx->height : 360;
    SDL_Texture* yuvTex = SDL_CreateTexture(r, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING, vw, vh);
    bool directYuv = (vCtx->pix_fmt == AV_PIX_FMT_YUV420P || vCtx->pix_fmt == AV_PIX_FMT_YUVJ420P);
    SwsContext* sws = nullptr;
    AVFrame* yuvFrame = nullptr;
    uint8_t* yuvBuf = nullptr;
    if (!directYuv) {
        sws = sws_getContext(vw, vh, vCtx->pix_fmt, vw, vh, AV_PIX_FMT_YUV420P, SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        yuvFrame = av_frame_alloc();
        int yuvBytes = av_image_get_buffer_size(AV_PIX_FMT_YUV420P, vw, vh, 1);
        yuvBuf = static_cast<uint8_t*>(av_malloc(yuvBytes));
        av_image_fill_arrays(yuvFrame->data, yuvFrame->linesize, yuvBuf, AV_PIX_FMT_YUV420P, vw, vh, 1);
    }

    AVFrame* vFrame = av_frame_alloc();
    AVFrame* latestFrame = av_frame_alloc();
    AVFrame* aFrame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();

    double totalDur = (fmt->duration > 0) ? (static_cast<double>(fmt->duration) / AV_TIME_BASE) : msg.videoDuration;
    if (totalDur <= 0.1) totalDur = 1.0;

    bool paused = false;
    bool eof = false;
    bool quitting = false;
    double curPts = 0.0;
    double audioClockPts = 0.0;
    bool hasAudioClock = false;
    uint64_t lastTickMs = SDL_GetTicks64();
    double playClockSec = 0.0;

    auto performSeek = [&](double targetSec) {
        if (targetSec < 0.0) targetSec = 0.0;
        if (totalDur > 1.0 && targetSec > totalDur - 0.3) targetSec = totalDur - 0.3;
        int64_t ts = static_cast<int64_t>(targetSec * AV_TIME_BASE);
        av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(vCtx);
        if (aCtx) avcodec_flush_buffers(aCtx);
        if (audioDev) SDL_ClearQueuedAudio(audioDev);
        eof = false;
        curPts = targetSec;
        playClockSec = targetSec;
        hasAudioClock = false;
        lastTickMs = SDL_GetTicks64();
    };

    std::vector<uint8_t> audioOutBuf(48000 * 4);
    bool hasRenderedFrame = false;

    while (!quitting && appletMainLoop()) {
        padUpdate(pad);
        u64 kDown = padGetButtonsDown(pad);
        if (kDown & (HidNpadButton_B | HidNpadButton_Minus | HidNpadButton_Plus)) { quitting = true; break; }
        if (kDown & HidNpadButton_A) {
            paused = !paused;
            if (audioDev) SDL_PauseAudioDevice(audioDev, paused ? 1 : 0);
            lastTickMs = SDL_GetTicks64();
        }
        if (kDown & HidNpadButton_Left) performSeek(curPts - 5.0);
        if (kDown & HidNpadButton_Right) performSeek(curPts + 5.0);

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) { quitting = true; break; }
            if (ev.type == SDL_FINGERDOWN) {
                int tx = static_cast<int>(ev.tfinger.x * 1280);
                int ty = static_cast<int>(ev.tfinger.y * 720);
                if (tx >= 1160 && ty <= 70) { quitting = true; break; }
                if (ty >= 640 && ty <= 695 && tx >= 120 && tx <= 1160) {
                    double frac = static_cast<double>(tx - 120) / 1040.0;
                    performSeek(frac * totalDur);
                } else {
                    paused = !paused;
                    if (audioDev) SDL_PauseAudioDevice(audioDev, paused ? 1 : 0);
                    lastTickMs = SDL_GetTicks64();
                }
            }
        }
        if (quitting) break;

        uint64_t nowMs = SDL_GetTicks64();
        if (!paused) {
            double dt = std::min(0.05, static_cast<double>(nowMs - lastTickMs) / 1000.0);
            if (hasAudioClock && audioDev && SDL_GetQueuedAudioSize(audioDev) > 0) {
                double queuedSec = static_cast<double>(SDL_GetQueuedAudioSize(audioDev)) / (48000.0 * 4.0);
                double aClk = audioClockPts - queuedSec;
                if (std::abs(aClk - playClockSec) < 1.5) playClockSec = aClk;
                else playClockSec += dt;
            } else {
                playClockSec += dt;
            }
        }
        lastTickMs = nowMs;

        // Decode packets cleanly within <=18ms frame budget; only upload the latest frame!
        if (!paused && !eof) {
            bool gotNewFrame = false;
            int safety = 0;
            uint64_t decodeStart = SDL_GetTicks64();
            while ((!hasRenderedFrame || curPts <= playClockSec) && safety < 16) {
                if (hasRenderedFrame && safety > 0 && (SDL_GetTicks64() - decodeStart) > 18) break;
                safety++;
                int rr = av_read_frame(fmt, pkt);
                if (rr < 0) {
                    eof = true;
                    break;
                }
                if (pkt->stream_index == vIdx) {
                    if (avcodec_send_packet(vCtx, pkt) >= 0) {
                        while (avcodec_receive_frame(vCtx, vFrame) >= 0) {
                            av_frame_unref(latestFrame);
                            av_frame_move_ref(latestFrame, vFrame);
                            gotNewFrame = true;
                            if (latestFrame->pts != AV_NOPTS_VALUE) {
                                curPts = static_cast<double>(latestFrame->pts) * av_q2d(fmt->streams[vIdx]->time_base);
                            }
                            if (!hasRenderedFrame) {
                                playClockSec = curPts;
                                hasRenderedFrame = true;
                            }
                        }
                    }
                } else if (pkt->stream_index == aIdx && aCtx && swr && audioDev) {
                    if (avcodec_send_packet(aCtx, pkt) >= 0) {
                        while (avcodec_receive_frame(aCtx, aFrame) >= 0) {
                            if (aFrame->pts != AV_NOPTS_VALUE) {
                                double ap = static_cast<double>(aFrame->pts) * av_q2d(fmt->streams[aIdx]->time_base);
                                double frameDur = static_cast<double>(aFrame->nb_samples) / std::max(1, aCtx->sample_rate);
                                audioClockPts = ap + frameDur;
                                hasAudioClock = true;
                            }
                            int outSamples = av_rescale_rnd(swr_get_delay(swr, aCtx->sample_rate) + aFrame->nb_samples,
                                                            48000, aCtx->sample_rate, AV_ROUND_UP);
                            if (static_cast<size_t>(outSamples * 4) > audioOutBuf.size()) {
                                audioOutBuf.resize(outSamples * 4);
                            }
                            uint8_t* outPtrs[1] = {audioOutBuf.data()};
                            int conv = swr_convert(swr, outPtrs, outSamples,
                                                   const_cast<const uint8_t**>(aFrame->data), aFrame->nb_samples);
                            if (conv > 0 && SDL_GetQueuedAudioSize(audioDev) < 48000 * 4 * 2) {
                                SDL_QueueAudio(audioDev, audioOutBuf.data(), static_cast<Uint32>(conv * 4));
                            }
                        }
                    }
                }
                av_packet_unref(pkt);
            }

            if (gotNewFrame && latestFrame->data[0]) {
                if (directYuv && (latestFrame->format == AV_PIX_FMT_YUV420P || latestFrame->format == AV_PIX_FMT_YUVJ420P)) {
                    SDL_UpdateYUVTexture(yuvTex, nullptr,
                                         latestFrame->data[0], latestFrame->linesize[0],
                                         latestFrame->data[1], latestFrame->linesize[1],
                                         latestFrame->data[2], latestFrame->linesize[2]);
                } else if (sws && yuvFrame) {
                    sws_scale(sws, latestFrame->data, latestFrame->linesize, 0, vh, yuvFrame->data, yuvFrame->linesize);
                    SDL_UpdateYUVTexture(yuvTex, nullptr,
                                         yuvFrame->data[0], yuvFrame->linesize[0],
                                         yuvFrame->data[1], yuvFrame->linesize[1],
                                         yuvFrame->data[2], yuvFrame->linesize[2]);
                }
            }
        }

        // Render video frame centered in 1280x630
        SDL_SetRenderDrawColor(r, 8, 10, 14, 255);
        SDL_RenderClear(r);

        float scale = std::min(1240.0f / vw, 610.0f / vh);
        int dw = static_cast<int>(vw * scale);
        int dh = static_cast<int>(vh * scale);
        SDL_Rect vDst{(1280 - dw) / 2, (635 - dh) / 2, dw, dh};
        SDL_RenderCopy(r, yuvTex, nullptr, &vDst);

        drawRoundedBox(r, 1170, 14, 96, 36, 10, pal.bgHeader);
        drawHudText(r, fontSmall, hudCache, "[B] Close", 1184, 23, pal.textPrimary);

        drawRoundedBox(r, 40, 640, 1200, 66, 12, pal.bgHeader);
        drawHudText(r, fontRegular, hudCache, paused ? "PAUSED" : "PLAY", 58, 650, pal.accent);
        drawHudText(r, fontSmall, hudCache, fmtSec(curPts) + " / " + fmtSec(totalDur), 58, 676, pal.textSecondary);

        drawRoundedBox(r, 180, 658, 980, 10, 5, pal.bgInput);
        double frac = std::clamp(curPts / totalDur, 0.0, 1.0);
        int fillW = static_cast<int>(980.0 * frac);
        if (fillW > 4) drawRoundedBox(r, 180, 658, fillW, 10, 5, pal.accent);
        drawRoundedBox(r, 180 + fillW - 7, 654, 14, 18, 4, pal.accentAlt);

        drawHudText(r, fontSmall, hudCache, "[A] Pause/Play   [Left/Right] -5s/+5s   [Tap Bar] Seek   [B] Exit", 180, 680, pal.textSecondary);
        SDL_RenderPresent(r);
    }

    ss->aborted.store(true);
    ss->cv.notify_all();
    if (netThread.joinable()) netThread.join();

    if (audioDev) SDL_CloseAudioDevice(audioDev);
    if (swr) swr_free(&swr);
    if (aCtx) avcodec_free_context(&aCtx);
    av_packet_free(&pkt);
    if (yuvBuf) av_free(yuvBuf);
    if (yuvFrame) av_frame_free(&yuvFrame);
    av_frame_free(&latestFrame);
    av_frame_free(&vFrame);
    av_frame_free(&aFrame);
    if (sws) sws_freeContext(sws);
    SDL_DestroyTexture(yuvTex);
    avcodec_free_context(&vCtx);
    avformat_close_input(&fmt);
    avio_context_free(&avio);
    freeHud();
    return true;
}
