#include <switch.h>
#include <SDL2/SDL.h>
#include <SDL2/SDL_ttf.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "config.hpp"
#include "emoji_pack.hpp"
#include "gfx_cache.hpp"
#include "keyboard.hpp"
#include "logger.hpp"
#include "mtproto.hpp"
#include "text_render.hpp"
#include "theme.hpp"
#include "tg_client.hpp"
#include "video_player.hpp"

namespace {
constexpr int kScreenW = 1280;
constexpr int kScreenH = 720;
constexpr int kSidebarW = 376;
constexpr int kHeaderH = 58;
constexpr int kTabsH = 36;
constexpr int kInputBarH = 58;

enum class OverlayMode {
    None = 0,
    Settings = 1,
    PhoneLogin = 2,
    Logs = 3,
    Profile = 4,
    PhotoViewer = 5,
    MessageActions = 6
};

enum class ChatFilter {
    All = 0,
    DMs = 1,
    Groups = 2,
    Channels = 3
};

struct DrawnBubble {
    SDL_Rect bubbleRect{};
    SDL_Rect mediaRect{};
    size_t msgIdx = 0;
};

struct HitZone {
    SDL_Rect rect{};
    int id = 0;
};

bool pointInRect(int x, int y, const SDL_Rect& rc) {
    return x >= rc.x && x < rc.x + rc.w && y >= rc.y && y < rc.y + rc.h;
}

void setColor(SDL_Renderer* r, SDL_Color c) {
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}

void fillRect(SDL_Renderer* r, int x, int y, int w, int h, SDL_Color c) {
    SDL_Rect rect{x, y, w, h};
    setColor(r, c);
    SDL_RenderFillRect(r, &rect);
}

int drawText(SDL_Renderer* r, TTF_Font* font, const std::string& text, int x, int y, SDL_Color color, int maxW = 0) {
    return drawRichText(r, font, text, x, y, color, maxW);
}

std::string sanitizeSingleLine(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '\n' || c == '\r' || c == '\t') out.push_back(' ');
        else out.push_back(c);
    }
    return out;
}

std::string truncateUtf8(const std::string& raw, size_t maxCodepoints, bool singleLine = true) {
    std::string s = singleLine ? sanitizeSingleLine(raw) : raw;
    size_t count = 0;
    size_t i = 0;
    while (i < s.size()) {
        unsigned char b = static_cast<unsigned char>(s[i]);
        size_t charLen = 1;
        if ((b & 0xE0) == 0xC0) charLen = 2;
        else if ((b & 0xF0) == 0xE0) charLen = 3;
        else if ((b & 0xF8) == 0xF0) charLen = 4;
        if (count + 1 >= maxCodepoints && i + charLen < s.size()) {
            return s.substr(0, i) + "...";
        }
        i += std::min(charLen, s.size() - i);
        count++;
    }
    return s;
}

std::string firstUtf8Char(const std::string& s) {
    if (s.empty()) return "?";
    unsigned char b = static_cast<unsigned char>(s[0]);
    size_t charLen = 1;
    if ((b & 0xE0) == 0xC0) charLen = 2;
    else if ((b & 0xF0) == 0xE0) charLen = 3;
    else if ((b & 0xF8) == 0xF0) charLen = 4;
    if (charLen > s.size()) return "?";
    return s.substr(0, charLen);
}

std::string maskPhone(const std::string& phone, bool hide) {
    if (phone.empty()) return "<Hidden>";
    if (!hide) return phone[0] == '+' ? phone : ("+" + phone);
    if (phone.size() <= 4) return "****";
    return "+" + phone.substr(0, 2) + " *** *** " + phone.substr(phone.size() - 4);
}

std::string fmtDuration(double sec) {
    int t = static_cast<int>(sec);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%d:%02d", t / 60, t % 60);
    return std::string(buf);
}

const char* cornerName(int m) {
    if (m == 0) return "Circle";
    if (m == 1) return "Squircle";
    return "Square";
}

const char* privacyName(int m) {
    if (m == 0) return "Everybody";
    if (m == 1) return "My Contacts";
    if (m == 2) return "Nobody";
    return "Tap [A] to load";
}
} // namespace

int main(int argc, char* argv[]) {
    socketInitializeDefault();
    nifmInitialize(NifmServiceType_User);
    plInitialize(PlServiceType_User);
    csrngInitialize();

    LOG_INFO("APP", "exteraSwitch v0.5.0 starting...");

    NifmInternetConnectionType nifmType{};
    u32 wifiStrength = 0;
    NifmInternetConnectionStatus nifmStatus{};
    Result nifmRc = nifmGetInternetConnectionStatus(&nifmType, &wifiStrength, &nifmStatus);
    LOG_INFO("NET", "NIFM rc=0x%x type=%d wifi=%u status=%d", nifmRc, nifmType, wifiStrength, nifmStatus);

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) < 0) {
        LOG_ERR("APP", "SDL_Init failed: %s", SDL_GetError());
        plExit();
        nifmExit();
        socketExit();
        return 1;
    }
    TTF_Init();
    gfxCacheInit();
    emojiPackInit();

    SDL_Window* window = SDL_CreateWindow(
        "exteraSwitch", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, kScreenW, kScreenH, 0);
    SDL_Renderer* renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);

    PlFontData fontData{};
    TTF_Font* fontRegular = nullptr;
    TTF_Font* fontSmall = nullptr;
    TTF_Font* fontTitle = nullptr;
    if (R_SUCCEEDED(plGetSharedFontByType(&fontData, PlSharedFontType_Standard))) {
        fontRegular = TTF_OpenFontRW(SDL_RWFromMem(fontData.address, static_cast<int>(fontData.size)), 1, 18);
        fontSmall   = TTF_OpenFontRW(SDL_RWFromMem(fontData.address, static_cast<int>(fontData.size)), 1, 14);
        fontTitle   = TTF_OpenFontRW(SDL_RWFromMem(fontData.address, static_cast<int>(fontData.size)), 1, 22);
    }

    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    ExteraSwitchConfig config;
    config.load();

    MtprotoClient mtproto;
    mtproto.setConfig(&config);

    std::vector<TgDialog> tgDialogs;
    TgUserProfile tgProfile;
    int privacyPhone = -1;
    int privacyLastSeen = -1;
    std::string statusMsg = "Ready ([ZL] Auth / [Y] Settings)";

    auto promptInput = [&](const char* guide, const std::string& initial, std::string& out, bool preferRu) -> bool {
        if (config.useRuKeyboard) {
            return showExteraKeyboard(renderer, fontTitle, fontRegular, fontSmall,
                                      getThemePalette(config.theme), &pad, guide, initial, out, preferRu);
        }
        return showSystemKeyboard(guide, initial.c_str(), out, 256);
    };

    auto syncAllTelegram = [&](bool loadProfile) {
        if (!mtproto.isAuthorized()) return;
        std::string err;
        if (loadProfile) {
            if (mtproto.fetchProfile(tgProfile, err)) {
                if (config.autoLoadMedia) mtproto.downloadProfileAvatar(tgProfile);
            } else {
                LOG_ERR("UI", "Profile load err: %s", err.c_str());
            }
        }
        std::vector<TgDialog> fetched;
        if (mtproto.fetchDialogs(fetched, 45, err)) {
            tgDialogs = std::move(fetched);
            statusMsg = "Synced " + std::to_string(tgDialogs.size()) + " chats";
            if (!tgDialogs.empty()) {
                mtproto.fetchHistory(tgDialogs[0], config.historyLimit, err);
            }
        } else {
            statusMsg = err;
        }
    };

    if (mtproto.loadSession()) {
        statusMsg = "Session loaded, syncing...";
        syncAllTelegram(true);
    }

    ChatFilter chatFilter = ChatFilter::All;
    int sidebarScroll = 0;
    size_t selectedFilteredIdx = 0;
    int chatScrollOffset = 0;
    bool msgFocusMode = false; // [Minus] toggles message selection with Joy-Con
    int selectedMsgRel = 0;    // 0 = bottom-most visible message

    int settingsTab = 0;
    int selectedSetting = 0;
    int settingsScroll = 0;
    int selectedLoginRow = 0;
    int selectedProfileRow = 0;
    int logScroll = 0;

    TgMessage photoViewerMsg;
    size_t actionMsgIdx = 0;
    int selectedMsgAction = 0;
    int32_t replyToMsgId = 0;
    std::string replyToLabel;
    std::string smsCodeInput;
    std::string password2faInput;
    OverlayMode overlay = OverlayMode::None;
    bool running = true;

    constexpr int kSettingsVisible = 6;
    constexpr int kLoginRows = 7;
    constexpr int kProfileRows = 7;
    const int tabCounts[3] = {7, 10, 8};

    // Hit zones populated during render for precise touch clicks
    std::vector<HitZone> headerButtons;
    std::vector<DrawnBubble> drawnBubbles;

    // Touch drag tracking
    bool fingerDown = false;
    int fingerStartX = 0, fingerStartY = 0;
    int fingerLastY = 0;
    int fingerDragAccum = 0;
    bool fingerMoved = false;

    auto buildFilteredIndices = [&]() -> std::vector<size_t> {
        std::vector<size_t> idxs;
        for (size_t i = 0; i < tgDialogs.size(); ++i) {
            const auto& d = tgDialogs[i];
            if (chatFilter == ChatFilter::All) idxs.push_back(i);
            else if (chatFilter == ChatFilter::DMs && d.kind == PeerKind::User) idxs.push_back(i);
            else if (chatFilter == ChatFilter::Groups && d.isGroup) idxs.push_back(i);
            else if (chatFilter == ChatFilter::Channels && d.isChannel) idxs.push_back(i);
        }
        return idxs;
    };

    auto drawStatusBanner = [&](const std::string& msg) {
        const ThemePalette& pal = getThemePalette(config.theme);
        fillRect(renderer, 0, kScreenH - 40, kSidebarW - 1, 40, pal.bgHeader);
        drawText(renderer, fontSmall, truncateUtf8(msg, 42), 12, kScreenH - 28, pal.accent);
        SDL_RenderPresent(renderer);
    };

    auto ensureSelectedHistory = [&](const std::vector<size_t>& filtered, bool forceReload = false) {
        if (!mtproto.isAuthorized() || filtered.empty()) return;
        if (selectedFilteredIdx >= filtered.size()) selectedFilteredIdx = 0;
        TgDialog& dlg = tgDialogs[filtered[selectedFilteredIdx]];
        if (!dlg.historyLoaded || forceReload) {
            drawStatusBanner("Loading " + dlg.title + "...");
            std::string err;
            if (!mtproto.fetchHistory(dlg, config.historyLimit, err)) {
                statusMsg = err;
            } else {
                statusMsg = dlg.title + " (" + std::to_string(dlg.messages.size()) + " msgs)";
            }
        }
    };

    auto openMessageMedia = [&](TgMessage& m) {
        if (m.hasVideo && m.mediaId != 0) {
            std::string verr;
            if (!playStreamingVideo(renderer, fontTitle, fontRegular, fontSmall,
                                    getThemePalette(config.theme), &pad, mtproto, m, verr)) {
                statusMsg = verr;
            }
            return true;
        }
        if (m.mediaKind == TgMediaKind::Photo || m.mediaKind == TgMediaKind::Sticker || !m.mediaPath.empty()) {
            photoViewerMsg = m;
            overlay = OverlayMode::PhotoViewer;
            if (m.mediaIsPhoto) {
                drawStatusBanner("Loading HD photo...");
                mtproto.downloadMessageMedia(photoViewerMsg, true);
                m.mediaPath = photoViewerMsg.mediaPath;
            } else if (photoViewerMsg.mediaPath.empty()) {
                mtproto.downloadMessageMedia(photoViewerMsg, false);
            }
            return true;
        }
        return false;
    };

    auto handleSettingsActivate = [&](int idx) {
        std::string tmp, err;
        selectedSetting = idx;
        if (settingsTab == 0) {
            switch (idx) {
                case 0:
                    overlay = OverlayMode::Profile;
                    if (mtproto.isAuthorized() && !tgProfile.loaded) mtproto.fetchProfile(tgProfile, err);
                    break;
                case 1:
                    if (mtproto.isAuthorized()) {
                        if (privacyPhone < 0) mtproto.fetchPrivacy(true, privacyPhone, err);
                        else {
                            int next = (privacyPhone + 1) % 3;
                            if (mtproto.setPrivacy(true, next, err)) privacyPhone = next;
                            else statusMsg = err;
                        }
                    } else statusMsg = "Sign in first";
                    break;
                case 2:
                    if (mtproto.isAuthorized()) {
                        if (privacyLastSeen < 0) mtproto.fetchPrivacy(false, privacyLastSeen, err);
                        else {
                            int next = (privacyLastSeen + 1) % 3;
                            if (mtproto.setPrivacy(false, next, err)) privacyLastSeen = next;
                            else statusMsg = err;
                        }
                    } else statusMsg = "Sign in first";
                    break;
                case 3:
                    if (mtproto.isAuthorized()) syncAllTelegram(true);
                    else statusMsg = "Sign in first via [ZL]";
                    break;
                case 4:
                    config.historyLimit = (config.historyLimit == 20) ? 30 : (config.historyLimit == 30 ? 50 : 20);
                    break;
                case 5:
                    overlay = OverlayMode::PhoneLogin;
                    break;
                case 6:
                    mtproto.logOut(err);
                    tgDialogs.clear();
                    tgProfile = TgUserProfile{};
                    privacyPhone = -1;
                    privacyLastSeen = -1;
                    statusMsg = "Logged out";
                    break;
            }
        } else if (settingsTab == 1) {
            switch (idx) {
                case 0: config.theme = static_cast<ThemeMode>((static_cast<int>(config.theme) + 1) % 3); break;
                case 1: config.avatarCorners = (config.avatarCorners + 1) % 3; break;
                case 2: config.showIdAndDc = (config.showIdAndDc + 1) % 3; break;
                case 3: config.showSeconds = !config.showSeconds; break;
                case 4: config.filterZalgo = !config.filterZalgo; break;
                case 5: config.autoLoadMedia = !config.autoLoadMedia; break;
                case 6: config.useRuKeyboard = !config.useRuKeyboard; break;
                case 7: config.compactMode = !config.compactMode; break;
                case 8: config.hidePhoneNumber = !config.hidePhoneNumber; break;
                case 9: config.showChatPrefixes = !config.showChatPrefixes; break;
            }
        } else {
            switch (idx) {
                case 0: config.proxyType = static_cast<ProxyType>((static_cast<int>(config.proxyType) + 1) % 4); break;
                case 1: if (showSystemKeyboard("Proxy Host / IP", config.proxyHost.c_str(), tmp, 128)) config.proxyHost = tmp; break;
                case 2: if (showSystemKeyboard("Proxy Port (e.g. 443)", std::to_string(config.proxyPort).c_str(), tmp, 8)) { int p = std::atoi(tmp.c_str()); if (p > 0 && p <= 65535) config.proxyPort = p; } break;
                case 3: if (showSystemKeyboard("Proxy Username", config.proxyUser.c_str(), tmp, 64)) config.proxyUser = tmp; break;
                case 4: if (showSystemKeyboard("Proxy Password", config.proxyPass.c_str(), tmp, 64)) config.proxyPass = tmp; break;
                case 5: if (showSystemKeyboard("MTProto DC Host", config.dcIp.c_str(), tmp, 64) && !tmp.empty()) { config.dcIp = tmp; mtproto.disconnect(); } break;
                case 6: if (showSystemKeyboard("API Mirror URL", config.apiMirror.c_str(), tmp, 128) && !tmp.empty()) config.apiMirror = tmp; break;
                case 7: Logger::instance().clear(); statusMsg = "Logs cleared"; break;
            }
        }
        config.save();
    };

    auto handleProfileActivate = [&](int idx) {
        selectedProfileRow = idx;
        std::string tmp, err;
        if (!mtproto.isAuthorized()) { overlay = OverlayMode::PhoneLogin; return; }
        switch (idx) {
            case 0:
                if (promptInput("First Name", tgProfile.firstName, tmp, true) && !tmp.empty()) {
                    if (mtproto.updateProfile(tmp, tgProfile.lastName, tgProfile.about, err)) {
                        tgProfile.firstName = tmp; statusMsg = "First name updated!";
                    } else statusMsg = err;
                }
                break;
            case 1:
                if (promptInput("Last Name", tgProfile.lastName, tmp, true)) {
                    if (mtproto.updateProfile(tgProfile.firstName, tmp, tgProfile.about, err)) {
                        tgProfile.lastName = tmp; statusMsg = "Last name updated!";
                    } else statusMsg = err;
                }
                break;
            case 2:
                if (promptInput("Bio (About)", tgProfile.about, tmp, true)) {
                    if (mtproto.updateProfile(tgProfile.firstName, tgProfile.lastName, tmp, err)) {
                        tgProfile.about = tmp; statusMsg = "Bio updated!";
                    } else statusMsg = err;
                }
                break;
            case 3:
                if (showSystemKeyboard("Username (without @)", tgProfile.username.c_str(), tmp, 32)) {
                    if (mtproto.updateUsername(tmp, err)) {
                        tgProfile.username = (tmp.size() && tmp[0] == '@') ? tmp.substr(1) : tmp;
                        statusMsg = "Username updated!";
                    } else statusMsg = err;
                }
                break;
            case 4:
                config.hidePhoneNumber = !config.hidePhoneNumber; config.save();
                break;
            case 5:
                if (mtproto.fetchProfile(tgProfile, err)) {
                    if (config.autoLoadMedia) mtproto.downloadProfileAvatar(tgProfile);
                    statusMsg = "Profile refreshed";
                } else statusMsg = err;
                break;
            case 6:
                mtproto.logOut(err);
                tgDialogs.clear(); tgProfile = TgUserProfile{};
                overlay = OverlayMode::None; statusMsg = "Logged out";
                break;
        }
    };

    auto handleLoginActivate = [&](int idx) {
        selectedLoginRow = idx;
        std::string tmp;
        switch (idx) {
            case 0:
                if (showSystemKeyboard("Enter my.telegram.org API ID", config.apiId > 0 ? std::to_string(config.apiId).c_str() : "", tmp, 16)) {
                    config.apiId = std::atoi(tmp.c_str()); config.save();
                }
                break;
            case 1:
                if (showSystemKeyboard("Enter my.telegram.org API Hash", config.apiHash.c_str(), tmp, 64)) {
                    config.apiHash = tmp; config.save();
                }
                break;
            case 2:
                if (showSystemKeyboard("Phone Number (+7...)", config.phoneNumber.c_str(), tmp, 24)) {
                    config.phoneNumber = tmp; config.save();
                }
                break;
            case 3: {
                std::string err;
                if (mtproto.sendCode(config.phoneNumber, err)) statusMsg = "SMS/TG code sent!";
                else statusMsg = err;
                break;
            }
            case 4:
                if (showSystemKeyboard("Enter Verification Code", smsCodeInput.c_str(), tmp, 16)) smsCodeInput = tmp;
                break;
            case 5: {
                std::string err;
                if (mtproto.signIn(config.phoneNumber, smsCodeInput, err)) {
                    overlay = OverlayMode::None; syncAllTelegram(true);
                } else if (mtproto.authState() == AuthState::Need2FA) {
                    statusMsg = "2FA Password required";
                    if (showSystemKeyboard("Enter 2FA Cloud Password", password2faInput.c_str(), tmp, 128) && !tmp.empty()) {
                        password2faInput = tmp;
                        std::string err2;
                        if (mtproto.checkPassword(password2faInput, err2)) {
                            overlay = OverlayMode::None; syncAllTelegram(true);
                        } else statusMsg = err2;
                    }
                } else statusMsg = err;
                break;
            }
            case 6: {
                if (showSystemKeyboard("Enter 2FA Cloud Password", password2faInput.c_str(), tmp, 128) && !tmp.empty()) {
                    password2faInput = tmp;
                    std::string err;
                    if (mtproto.checkPassword(password2faInput, err)) {
                        overlay = OverlayMode::None; syncAllTelegram(true);
                    } else statusMsg = err;
                }
                break;
            }
        }
    };

    int frameTick = 0;
    while (running && appletMainLoop()) {
        padUpdate(&pad);
        u64 kDown = padGetButtonsDown(&pad);
        HidAnalogStickState rStick = padGetStickPos(&pad, 1);
        frameTick++;

        if (kDown & HidNpadButton_Plus) running = false;
        if (overlay == OverlayMode::PhotoViewer) {
            if (kDown & (HidNpadButton_B | HidNpadButton_A | HidNpadButton_Minus)) overlay = OverlayMode::None;
        } else if (overlay == OverlayMode::MessageActions) {
            if (kDown & HidNpadButton_Up) selectedMsgAction = (selectedMsgAction + 3) % 4;
            if (kDown & HidNpadButton_Down) selectedMsgAction = (selectedMsgAction + 1) % 4;
            if (kDown & HidNpadButton_B) overlay = OverlayMode::None;
            if (kDown & HidNpadButton_A) {
                auto filtered = buildFilteredIndices();
                if (filtered.empty() || selectedFilteredIdx >= filtered.size() ||
                    actionMsgIdx >= tgDialogs[filtered[selectedFilteredIdx]].messages.size()) {
                    overlay = OverlayMode::None;
                } else {
                    TgDialog& dlg = tgDialogs[filtered[selectedFilteredIdx]];
                    TgMessage& message = dlg.messages[actionMsgIdx];
                    std::string text, err;
                    if (selectedMsgAction == 0) {
                        replyToMsgId = message.id;
                        replyToLabel = message.sender + ": " + truncateUtf8(message.text, 36);
                        statusMsg = "Reply selected; send a message to reply";
                        overlay = OverlayMode::None;
                    } else if (selectedMsgAction == 1) {
                        if (!message.outgoing) statusMsg = "Can only edit your own messages";
                        else if (promptInput("Edit message", message.text, text, true) && !text.empty()) {
                            drawStatusBanner("Editing...");
                            statusMsg = mtproto.editPeerMessage(dlg, message, text, err) ? "Edited!" : err;
                        }
                        overlay = OverlayMode::None;
                    } else if (selectedMsgAction == 2) {
                        auto& emojis = dlg.availableReactions;
                        if (emojis.empty()) {
                            statusMsg = "Reactions are disabled in this chat";
                        } else {
                            int choice = 0;
                            for (size_t i = 0; i < emojis.size(); ++i) {
                                if (std::any_of(message.reactions.begin(), message.reactions.end(), [&](const TgReaction& r) {
                                    return r.emoji == emojis[i] && r.chosen;
                                })) { choice = static_cast<int>(i); break; }
                            }
                            bool chosen = std::any_of(message.reactions.begin(), message.reactions.end(), [&](const TgReaction& r) { return r.emoji == emojis[choice] && r.chosen; });
                            if (showReactionPicker(renderer, fontTitle, fontRegular, fontSmall, getThemePalette(config.theme), &pad, emojis, choice, chosen)) {
                                std::string picked = emojis[choice];
                                bool alreadyChosen = std::any_of(message.reactions.begin(), message.reactions.end(), [&](const TgReaction& r) { return r.emoji == picked && r.chosen; });
                                drawStatusBanner("Updating reaction...");
                                statusMsg = mtproto.sendPeerReaction(dlg, message, alreadyChosen ? "" : picked, err) ? "Reaction updated" : err;
                            }
                        }
                        overlay = OverlayMode::None;
                    } else {
                        drawStatusBanner("Deleting...");
                        statusMsg = mtproto.deletePeerMessage(dlg, message, err) ? "Deleted!" : err;
                        overlay = OverlayMode::None;
                    }
                }
            }
        } else {
            if (kDown & HidNpadButton_Y) overlay = (overlay == OverlayMode::Settings) ? OverlayMode::None : OverlayMode::Settings;
            if (kDown & HidNpadButton_L) overlay = (overlay == OverlayMode::Logs) ? OverlayMode::None : OverlayMode::Logs;
            if (kDown & HidNpadButton_ZL) overlay = (overlay == OverlayMode::PhoneLogin) ? OverlayMode::None : OverlayMode::PhoneLogin;
            if (kDown & HidNpadButton_ZR) {
                if (overlay == OverlayMode::Profile) overlay = OverlayMode::None;
                else {
                    overlay = OverlayMode::Profile;
                    if (mtproto.isAuthorized() && !tgProfile.loaded) {
                        std::string err;
                        if (mtproto.fetchProfile(tgProfile, err) && config.autoLoadMedia) mtproto.downloadProfileAvatar(tgProfile);
                    }
                }
            }

            if (overlay == OverlayMode::Settings) {
                int cnt = tabCounts[settingsTab];
                if (kDown & HidNpadButton_Left)  { settingsTab = (settingsTab + 2) % 3; selectedSetting = 0; settingsScroll = 0; }
                if (kDown & HidNpadButton_Right) { settingsTab = (settingsTab + 1) % 3; selectedSetting = 0; settingsScroll = 0; }
                if (kDown & HidNpadButton_Up) {
                    selectedSetting = (selectedSetting - 1 + cnt) % cnt;
                    if (selectedSetting < settingsScroll) settingsScroll = selectedSetting;
                    if (selectedSetting >= settingsScroll + kSettingsVisible) settingsScroll = selectedSetting - kSettingsVisible + 1;
                }
                if (kDown & HidNpadButton_Down) {
                    selectedSetting = (selectedSetting + 1) % cnt;
                    if (selectedSetting < settingsScroll) settingsScroll = selectedSetting;
                    if (selectedSetting >= settingsScroll + kSettingsVisible) settingsScroll = selectedSetting - kSettingsVisible + 1;
                }
                if (kDown & HidNpadButton_B) overlay = OverlayMode::None;
                if (kDown & HidNpadButton_A) handleSettingsActivate(selectedSetting);
            } else if (overlay == OverlayMode::Profile) {
                if (kDown & HidNpadButton_Up) selectedProfileRow = (selectedProfileRow - 1 + kProfileRows) % kProfileRows;
                if (kDown & HidNpadButton_Down) selectedProfileRow = (selectedProfileRow + 1) % kProfileRows;
                if (kDown & HidNpadButton_B) overlay = OverlayMode::None;
                if (kDown & HidNpadButton_A) handleProfileActivate(selectedProfileRow);
            } else if (overlay == OverlayMode::PhoneLogin) {
                if (kDown & HidNpadButton_Up) selectedLoginRow = (selectedLoginRow - 1 + kLoginRows) % kLoginRows;
                if (kDown & HidNpadButton_Down) selectedLoginRow = (selectedLoginRow + 1) % kLoginRows;
                if (kDown & HidNpadButton_B) overlay = OverlayMode::None;
                if (kDown & HidNpadButton_A) handleLoginActivate(selectedLoginRow);
            } else if (mtproto.isAuthorized()) {
                if ((kDown & HidNpadButton_B) && replyToMsgId > 0) {
                    replyToMsgId = 0;
                    replyToLabel.clear();
                    statusMsg = "Reply cancelled";
                }
                if (kDown & HidNpadButton_Minus) {
                    msgFocusMode = !msgFocusMode;
                    selectedMsgRel = 0;
                    statusMsg = msgFocusMode ? "Message Select: [Up/Down] Pick, [A] Open Photo/Video" : "Chat List mode";
                }
                if (kDown & HidNpadButton_Left) {
                    chatFilter = static_cast<ChatFilter>((static_cast<int>(chatFilter) + 3) % 4);
                    selectedFilteredIdx = 0; sidebarScroll = 0; chatScrollOffset = 0; msgFocusMode = false;
                    ensureSelectedHistory(buildFilteredIndices());
                }
                if (kDown & HidNpadButton_Right) {
                    chatFilter = static_cast<ChatFilter>((static_cast<int>(chatFilter) + 1) % 4);
                    selectedFilteredIdx = 0; sidebarScroll = 0; chatScrollOffset = 0; msgFocusMode = false;
                    ensureSelectedHistory(buildFilteredIndices());
                }

                auto filtered = buildFilteredIndices();
                if (!filtered.empty()) {
                    TgDialog& activeDlg = tgDialogs[filtered[selectedFilteredIdx]];
                    if (msgFocusMode) {
                        if (kDown & HidNpadButton_B) msgFocusMode = false;
                        if (kDown & HidNpadButton_Up && !drawnBubbles.empty()) {
                            selectedMsgRel = std::min(static_cast<int>(drawnBubbles.size()) - 1, selectedMsgRel + 1);
                        }
                        if (kDown & HidNpadButton_Down) {
                            selectedMsgRel = std::max(0, selectedMsgRel - 1);
                        }
                        if ((kDown & HidNpadButton_A) && selectedMsgRel < static_cast<int>(drawnBubbles.size())) {
                            size_t mi = drawnBubbles[selectedMsgRel].msgIdx;
                            if (mi < activeDlg.messages.size()) {
                                TgMessage& message = activeDlg.messages[mi];
                                if (message.hasVideo || message.mediaKind == TgMediaKind::Photo) openMessageMedia(message);
                                else { actionMsgIdx = mi; selectedMsgAction = 0; overlay = OverlayMode::MessageActions; }
                            }
                        }
                    } else {
                        if (kDown & HidNpadButton_Up) {
                            selectedFilteredIdx = (selectedFilteredIdx == 0) ? (filtered.size() - 1) : (selectedFilteredIdx - 1);
                            chatScrollOffset = 0;
                            tgDialogs[filtered[selectedFilteredIdx]].unreadCount = 0;
                            ensureSelectedHistory(filtered);
                        }
                        if (kDown & HidNpadButton_Down) {
                            selectedFilteredIdx = (selectedFilteredIdx + 1) % filtered.size();
                            chatScrollOffset = 0;
                            tgDialogs[filtered[selectedFilteredIdx]].unreadCount = 0;
                            ensureSelectedHistory(filtered);
                        }
                        if (kDown & HidNpadButton_A) {
                            chatScrollOffset = 0;
                            ensureSelectedHistory(filtered, true);
                        }
                    }
                    if (kDown & HidNpadButton_X) {
                        if (msgFocusMode && selectedMsgRel < static_cast<int>(drawnBubbles.size())) {
                            actionMsgIdx = drawnBubbles[selectedMsgRel].msgIdx;
                            selectedMsgAction = 0;
                            overlay = OverlayMode::MessageActions;
                        } else {
                            std::string msgText, err;
                            std::string prompt = replyToMsgId > 0 ? "Reply: " + replyToLabel : "Send message";
                            if (promptInput(prompt.c_str(), "", msgText, true) && !msgText.empty()) {
                                drawStatusBanner("Sending...");
                                if (mtproto.sendPeerMessage(tgDialogs[filtered[selectedFilteredIdx]], msgText, err, replyToMsgId)) {
                                    chatScrollOffset = 0;
                                    replyToMsgId = 0;
                                    replyToLabel.clear();
                                    statusMsg = "Sent!";
                                } else statusMsg = err;
                            }
                        }
                    }
                }
                if (kDown & HidNpadButton_R) {
                    drawStatusBanner("Syncing all chats...");
                    syncAllTelegram(true);
                }
                if (frameTick % 5 == 0) {
                    if (rStick.y > 16000) chatScrollOffset++;
                    else if (rStick.y < -16000 && chatScrollOffset > 0) chatScrollOffset--;
                }
            }
        }

        // Full Touch Events (Swipe Scroll + Tap Anywhere)
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_QUIT) running = false;
            else if (ev.type == SDL_FINGERDOWN) {
                fingerDown = true;
                fingerMoved = false;
                fingerStartX = static_cast<int>(ev.tfinger.x * kScreenW);
                fingerStartY = static_cast<int>(ev.tfinger.y * kScreenH);
                fingerLastY = fingerStartY;
                fingerDragAccum = 0;
            } else if (ev.type == SDL_FINGERMOTION && fingerDown) {
                int cy = static_cast<int>(ev.tfinger.y * kScreenH);
                int dy = cy - fingerLastY;
                fingerLastY = cy;
                if (std::abs(cy - fingerStartY) > 14) fingerMoved = true;
                if (!fingerMoved) continue;

                fingerDragAccum += dy;
                if (overlay == OverlayMode::None && mtproto.isAuthorized()) {
                    if (fingerStartX < kSidebarW) {
                        while (fingerDragAccum <= -38) {
                            fingerDragAccum += 38;
                            auto filtered = buildFilteredIndices();
                            if (sidebarScroll + 5 < static_cast<int>(filtered.size())) sidebarScroll++;
                        }
                        while (fingerDragAccum >= 38) {
                            fingerDragAccum -= 38;
                            if (sidebarScroll > 0) sidebarScroll--;
                        }
                    } else {
                        while (fingerDragAccum >= 38) {
                            fingerDragAccum -= 38;
                            chatScrollOffset++;
                        }
                        while (fingerDragAccum <= -38) {
                            fingerDragAccum += 38;
                            if (chatScrollOffset > 0) chatScrollOffset--;
                        }
                    }
                } else if (overlay == OverlayMode::Settings) {
                    int cnt = tabCounts[settingsTab];
                    while (fingerDragAccum <= -55) {
                        fingerDragAccum += 55;
                        if (settingsScroll + kSettingsVisible < cnt) settingsScroll++;
                    }
                    while (fingerDragAccum >= 55) {
                        fingerDragAccum -= 55;
                        if (settingsScroll > 0) settingsScroll--;
                    }
                } else if (overlay == OverlayMode::Logs) {
                    while (fingerDragAccum >= 26) { fingerDragAccum -= 26; logScroll++; }
                    while (fingerDragAccum <= -26) { fingerDragAccum += 26; logScroll = std::max(0, logScroll - 1); }
                }
            } else if (ev.type == SDL_FINGERUP && fingerDown) {
                fingerDown = false;
                if (fingerMoved) continue;
                int tx = static_cast<int>(ev.tfinger.x * kScreenW);
                int ty = static_cast<int>(ev.tfinger.y * kScreenH);

                if (overlay == OverlayMode::PhotoViewer) {
                    overlay = OverlayMode::None;
                } else if (overlay == OverlayMode::Settings) {
                    if (!pointInRect(tx, ty, {160, 60, 960, 600}) || (tx >= 1000 && ty <= 114)) {
                        overlay = OverlayMode::None;
                    } else if (ty >= 122 && ty <= 158) {
                        for (int t = 0; t < 3; ++t) {
                            if (tx >= 180 + t * 305 && tx < 475 + t * 305) {
                                settingsTab = t; selectedSetting = 0; settingsScroll = 0; break;
                            }
                        }
                    } else {
                        for (int v = 0; v < kSettingsVisible; ++v) {
                            int sy = 174 + v * 76;
                            int idx = settingsScroll + v;
                            if (idx < tabCounts[settingsTab] && pointInRect(tx, ty, {184, sy, 912, 64})) {
                                handleSettingsActivate(idx);
                                break;
                            }
                        }
                    }
                } else if (overlay == OverlayMode::Profile) {
                    if (!pointInRect(tx, ty, {180, 65, 920, 590}) || (tx >= 980 && ty <= 119)) {
                        overlay = OverlayMode::None;
                    } else {
                        for (int i = 0; i < kProfileRows; ++i) {
                            if (pointInRect(tx, ty, {204, 252 + i * 56, 872, 48})) {
                                handleProfileActivate(i);
                                break;
                            }
                        }
                    }
                } else if (overlay == OverlayMode::PhoneLogin) {
                    if (!pointInRect(tx, ty, {200, 80, 880, 560}) || (tx >= 960 && ty <= 136)) {
                        overlay = OverlayMode::None;
                    } else {
                        for (int i = 0; i < kLoginRows; ++i) {
                            if (pointInRect(tx, ty, {220, 152 + i * 66, 840, 56})) {
                                handleLoginActivate(i);
                                break;
                            }
                        }
                    }
                } else if (overlay == OverlayMode::Logs) {
                    if (!pointInRect(tx, ty, {60, 50, 1160, 620}) || (tx >= 1100 && ty <= 102)) {
                        overlay = OverlayMode::None;
                    } else if (pointInRect(tx, ty, {960, 55, 130, 42})) {
                        Logger::instance().clear();
                    }
                } else {
                    // Check clickable header pills
                    bool handled = false;
                    for (const auto& hz : headerButtons) {
                        if (pointInRect(tx, ty, hz.rect)) {
                            handled = true;
                            if (hz.id == 1) {
                                overlay = OverlayMode::Profile;
                                if (mtproto.isAuthorized() && !tgProfile.loaded) {
                                    std::string err;
                                    if (mtproto.fetchProfile(tgProfile, err) && config.autoLoadMedia) mtproto.downloadProfileAvatar(tgProfile);
                                }
                            } else if (hz.id == 2) overlay = OverlayMode::Settings;
                            else if (hz.id == 3) overlay = OverlayMode::PhoneLogin;
                            else if (hz.id == 4) overlay = OverlayMode::Logs;
                            else if (hz.id == 5 && mtproto.isAuthorized()) { drawStatusBanner("Syncing..."); syncAllTelegram(true); }
                            break;
                        }
                    }
                    if (!handled && mtproto.isAuthorized()) {
                        int itemH = config.compactMode ? 58 : 72;
                        if (tx < kSidebarW && ty >= kHeaderH && ty < kHeaderH + kTabsH) {
                            int tabW = kSidebarW / 4;
                            chatFilter = static_cast<ChatFilter>(std::min(3, std::max(0, tx / tabW)));
                            selectedFilteredIdx = 0; sidebarScroll = 0; chatScrollOffset = 0;
                            ensureSelectedHistory(buildFilteredIndices());
                        } else if (tx < kSidebarW && ty >= kHeaderH + kTabsH && ty < kScreenH - 40) {
                            auto filtered = buildFilteredIndices();
                            size_t idx = static_cast<size_t>(sidebarScroll + (ty - kHeaderH - kTabsH) / itemH);
                            if (idx < filtered.size()) {
                                selectedFilteredIdx = idx;
                                chatScrollOffset = 0;
                                tgDialogs[filtered[idx]].unreadCount = 0;
                                ensureSelectedHistory(filtered);
                            }
                        } else if (tx >= kSidebarW && ty >= kScreenH - kInputBarH) {
                            auto filtered = buildFilteredIndices();
                            if (!filtered.empty()) {
                                std::string msgText, err;
                                std::string prompt = replyToMsgId > 0 ? "Reply: " + replyToLabel : "Send message";
                                if (promptInput(prompt.c_str(), "", msgText, true) && !msgText.empty()) {
                                    drawStatusBanner("Sending...");
                                    if (mtproto.sendPeerMessage(tgDialogs[filtered[selectedFilteredIdx]], msgText, err, replyToMsgId)) {
                                        chatScrollOffset = 0;
                                        replyToMsgId = 0;
                                        replyToLabel.clear();
                                        statusMsg = "Sent!";
                                    } else statusMsg = err;
                                }
                            }
                        } else if (tx >= kSidebarW && ty >= kHeaderH && ty < kScreenH - kInputBarH) {
                            auto filtered = buildFilteredIndices();
                            if (!filtered.empty()) {
                                TgDialog& activeDlg = tgDialogs[filtered[selectedFilteredIdx]];
                                for (const auto& db : drawnBubbles) {
                                    if (pointInRect(tx, ty, db.bubbleRect) && db.msgIdx < activeDlg.messages.size()) {
                                        TgMessage& message = activeDlg.messages[db.msgIdx];
                                        if (message.hasVideo || message.mediaKind == TgMediaKind::Photo) openMessageMedia(message);
                                        else { actionMsgIdx = db.msgIdx; selectedMsgAction = 0; overlay = OverlayMode::MessageActions; }
                                        break;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        // Progressive non-blocking background fetch
        if (overlay == OverlayMode::None && mtproto.isAuthorized() && config.autoLoadMedia && (frameTick % 4 == 0)) {
            bool didOne = false;
            auto filtered = buildFilteredIndices();
            if (!filtered.empty() && selectedFilteredIdx < filtered.size()) {
                TgDialog& active = tgDialogs[filtered[selectedFilteredIdx]];
                for (auto it = active.messages.rbegin(); it != active.messages.rend(); ++it) {
                    if (it->mediaKind != TgMediaKind::None && !it->mediaTried) {
                        mtproto.downloadMessageMedia(*it, false);
                        didOne = true;
                        break;
                    }
                }
            }
            if (!didOne && !filtered.empty()) {
                for (size_t fi = static_cast<size_t>(sidebarScroll); fi < filtered.size() && fi < static_cast<size_t>(sidebarScroll + 10); ++fi) {
                    TgDialog& d = tgDialogs[filtered[fi]];
                    if (d.photoId != 0 && !d.avatarTried) {
                        mtproto.downloadDialogAvatar(d);
                        break;
                    }
                }
            }
        }

        // Render
        const ThemePalette& pal = getThemePalette(config.theme);
        fillRect(renderer, 0, 0, kScreenW, kScreenH, pal.bgMain);

        // Sidebar
        fillRect(renderer, 0, 0, kSidebarW, kScreenH, pal.bgSidebar);
        fillRect(renderer, 0, 0, kSidebarW, kHeaderH, pal.bgHeader);
        drawText(renderer, fontTitle, "exteraSwitch", 14, 15, pal.accent);
        if (mtproto.isAuthorized()) {
            std::string sub = tgProfile.username.empty() ? mtproto.loggedInUser() : ("@" + tgProfile.username);
            drawText(renderer, fontSmall, truncateUtf8(sub, 18), 186, 22, pal.textSecondary);
        }
        fillRect(renderer, kSidebarW - 1, 0, 1, kScreenH, pal.divider);

        // Folder Tabs
        fillRect(renderer, 0, kHeaderH, kSidebarW - 1, kTabsH, pal.bgInput);
        const char* tabNames[4] = {"All", "DMs", "Groups", "Channels"};
        int tabW = (kSidebarW - 1) / 4;
        for (int t = 0; t < 4; ++t) {
            bool activeTab = (static_cast<int>(chatFilter) == t);
            if (activeTab) drawStyledBox(renderer, t * tabW + 4, kHeaderH + 4, tabW - 8, kTabsH - 8, 1, pal.bgItemSelected);
            drawText(renderer, fontSmall, tabNames[t], t * tabW + 16, kHeaderH + 9, activeTab ? pal.accent : pal.textSecondary);
        }
        fillRect(renderer, 0, kHeaderH + kTabsH - 1, kSidebarW - 1, 1, pal.divider);

        int listTop = kHeaderH + kTabsH;
        int itemH = config.compactMode ? 58 : 72;
        int avSize = config.compactMode ? 38 : 46;
        int visibleItems = (kScreenH - 40 - listTop) / itemH;

        if (mtproto.isAuthorized()) {
            auto filtered = buildFilteredIndices();
            if (selectedFilteredIdx >= filtered.size() && !filtered.empty()) selectedFilteredIdx = filtered.size() - 1;
            if (!fingerMoved && static_cast<int>(selectedFilteredIdx) < sidebarScroll) sidebarScroll = static_cast<int>(selectedFilteredIdx);
            if (!fingerMoved && static_cast<int>(selectedFilteredIdx) >= sidebarScroll + visibleItems && selectedFilteredIdx < filtered.size()) {
                // Keep manual touch scrolling intact unless navigating by D-pad
            }

            for (int v = 0; v < visibleItems; ++v) {
                size_t fi = static_cast<size_t>(sidebarScroll + v);
                if (fi >= filtered.size()) break;
                const auto& dlg = tgDialogs[filtered[fi]];
                int itemY = listTop + v * itemH;
                if (fi == selectedFilteredIdx) fillRect(renderer, 0, itemY, kSidebarW - 1, itemH - 1, pal.bgItemSelected);

                int avY = itemY + (itemH - avSize) / 2;
                SDL_Texture* avTex = getAvatarTexture(renderer, dlg.avatarPath, avSize, config.avatarCorners);
                if (avTex) {
                    SDL_Rect avDst{12, avY, avSize, avSize};
                    SDL_RenderCopy(renderer, avTex, nullptr, &avDst);
                } else {
                    SDL_Color avColor = dlg.isChannel ? pal.accentAlt : (dlg.isGroup ? pal.accent : pal.badgeBg);
                    drawStyledBox(renderer, 12, avY, avSize, avSize, config.avatarCorners, avColor);
                    drawText(renderer, fontTitle, firstUtf8Char(dlg.title), 12 + avSize / 2 - 7, avY + avSize / 2 - 12, pal.badgeText);
                }

                std::string prefix = config.showChatPrefixes ? (dlg.isChannel ? "[CH] " : (dlg.isGroup ? "[GR] " : (dlg.isBot ? "[BOT] " : ""))) : "";
                int txX = 12 + avSize + 12;
                drawText(renderer, fontRegular, truncateUtf8(prefix + dlg.title, 22), txX, itemY + (config.compactMode ? 6 : 10), pal.textPrimary);
                drawText(renderer, fontSmall, truncateUtf8(dlg.lastPreview, 30), txX, itemY + (config.compactMode ? 30 : 38), pal.textSecondary);

                if (dlg.unreadCount > 0) {
                    drawStyledBox(renderer, kSidebarW - 44, itemY + itemH / 2 - 11, 30, 22, 0, pal.badgeBg);
                    drawText(renderer, fontSmall, std::to_string(std::min(dlg.unreadCount, 99)), kSidebarW - 36, itemY + itemH / 2 - 8, pal.badgeText);
                }
                fillRect(renderer, txX, itemY + itemH - 1, kSidebarW - txX - 10, 1, pal.divider);
            }
        }

        fillRect(renderer, 0, kScreenH - 40, kSidebarW - 1, 40, pal.bgHeader);
        drawText(renderer, fontSmall, truncateUtf8(statusMsg, 42), 12, kScreenH - 28, pal.textSecondary);

        // Right pane header + touchable action pills
        fillRect(renderer, kSidebarW, 0, kScreenW - kSidebarW, kHeaderH, pal.bgHeader);
        headerButtons.clear();
        struct BtnDef { int id; const char* lbl; int w; };
        BtnDef btns[5] = {{5, "[R] Sync", 76}, {1, "[ZR] Prof", 82}, {2, "[Y] Prefs", 80}, {3, "[ZL] Auth", 80}, {4, "[L] Logs", 74}};
        int bx = kScreenW - 14;
        for (int bi = 4; bi >= 0; --bi) {
            bx -= btns[bi].w;
            SDL_Rect br{bx, 13, btns[bi].w - 6, 32};
            drawStyledBox(renderer, br.x, br.y, br.w, br.h, 1, pal.bgInput);
            drawText(renderer, fontSmall, btns[bi].lbl, br.x + 7, br.y + 8, pal.textSecondary);
            headerButtons.push_back({br, btns[bi].id});
        }

        drawnBubbles.clear();
        if (mtproto.isAuthorized()) {
            auto filtered = buildFilteredIndices();
            if (!filtered.empty() && selectedFilteredIdx < filtered.size()) {
                const auto& active = tgDialogs[filtered[selectedFilteredIdx]];
                std::string hdr = truncateUtf8(active.title, 20);
                if (config.showIdAndDc > 0) {
                    int64_t showId = (config.showIdAndDc == 2 && (active.isChannel || active.isGroup)) ? (-1000000000000LL - active.id) : active.id;
                    hdr += " (" + std::to_string(showId) + ")";
                }
                drawText(renderer, fontRegular, hdr, kSidebarW + 16, 18, pal.textPrimary);

                const auto& msgs = active.messages;
                size_t total = msgs.size();
                size_t endIdx = total > static_cast<size_t>(chatScrollOffset) ? total - static_cast<size_t>(chatScrollOffset) : 0;
                int curBottomY = kScreenH - kInputBarH - 10;
                int topBound = kHeaderH + 4;
                SDL_Rect chatClip{kSidebarW, kHeaderH, kScreenW - kSidebarW, kScreenH - kHeaderH - kInputBarH};
                SDL_RenderSetClipRect(renderer, &chatClip);

                int visIdx = 0;
                for (size_t idx = endIdx; idx > 0 && curBottomY > topBound; --idx) {
                    size_t msgIdx = idx - 1;
                    const auto& msg = msgs[msgIdx];
                    CachedTex mtex = getMediaTexture(renderer, msg.mediaPath);
                    int drawW = 0, drawH = 0;
                    if (mtex.tex) {
                        int maxW = (msg.mediaKind == TgMediaKind::Sticker) ? 132 : 240;
                        int maxH = (msg.mediaKind == TgMediaKind::Sticker) ? 132 : 165;
                        float scale = std::min(static_cast<float>(maxW) / std::max(1, mtex.w),
                                               static_cast<float>(maxH) / std::max(1, mtex.h));
                        if (scale > 1.0f && msg.mediaKind != TgMediaKind::Sticker) scale = 1.0f;
                        drawW = std::max(32, static_cast<int>(mtex.w * scale));
                        drawH = std::max(32, static_cast<int>(mtex.h * scale));
                    }

                    std::string dispText = truncateUtf8(msg.text, 450, false);
                    bool hideText = (mtex.tex != nullptr &&
                        ((msg.mediaKind == TgMediaKind::Sticker && dispText == "[File/Media]") ||
                         (msg.mediaKind == TgMediaKind::Photo && dispText == "[Photo]")));
                    if (msg.hasVideo && dispText == "[File/Media]") {
                        dispText = "[Video " + fmtDuration(msg.videoDuration) + "]  Tap to Stream";
                    }

                    std::string senderLine = truncateUtf8(msg.sender, 28) + "  " + msg.timeStr;
                    int senderW = 0, senderH = 0;
                    measureRichText(renderer, fontSmall, senderLine, pal.accentAlt, 560, senderW, senderH);

                    constexpr int kMaxTextW = 580;
                    int textW = 0, textH = 0;
                    if (!hideText && !dispText.empty()) {
                        measureRichText(renderer, fontRegular, dispText, pal.textPrimary, kMaxTextW, textW, textH);
                    }

                    int replyW = 0;
                    if (msg.replyToMsgId > 0) {
                        int hw = 0, hh = 0, rw = 0, rh = 0;
                        measureRichText(renderer, fontSmall, msg.replyToSender, pal.accent, 520, hw, hh);
                        measureRichText(renderer, fontSmall, msg.replyToText, pal.textSecondary, 520, rw, rh);
                        replyW = std::max(hw, rw) + 12;
                    }
                    std::string reactionLine;
                    for (const auto& reaction : msg.reactions) {
                        if (!reactionLine.empty()) reactionLine += "  ";
                        reactionLine += reaction.emoji + " " + std::to_string(reaction.count);
                    }
                    int reactionW = 0, reactionH = 0;
                    if (!reactionLine.empty()) measureRichText(renderer, fontSmall, reactionLine, pal.textPrimary, 520, reactionW, reactionH);
                    int contentW = std::max({senderW, replyW, drawW, msg.hasVideo ? 216 : 0, textW, reactionW});
                    int bubbleW = std::clamp(contentW + 28, 220, kMaxTextW + 28);
                    int bubbleH = 8 + senderH + 6 +
                                  (msg.replyToMsgId > 0 ? 34 : 0) +
                                  (drawH > 0 ? drawH + 8 : 0) +
                                  (msg.hasVideo ? 30 : 0) +
                                  ((!hideText && textH > 0) ? textH + 8 : 4) +
                                  (!reactionLine.empty() ? reactionH + 8 : 0);
                    int bubbleY = curBottomY - bubbleH;

                    int bubbleX = msg.outgoing ? (kScreenW - bubbleW - 22) : (kSidebarW + 22);
                    bool isMsgSel = (msgFocusMode && visIdx == selectedMsgRel);
                    SDL_Rect bRect{bubbleX, bubbleY, bubbleW, bubbleH};
                    SDL_Rect mRect{};

                    if (msg.mediaKind == TgMediaKind::Sticker && mtex.tex && hideText) {
                        if (isMsgSel) drawRoundedBox(renderer, bubbleX - 4, bubbleY - 4, drawW + 8, drawH + 28, 12, pal.bgItemSelected);
                        SDL_Rect dst{bubbleX, bubbleY + 24, drawW, drawH};
                        SDL_RenderCopy(renderer, mtex.tex, nullptr, &dst);
                        mRect = dst;
                        drawText(renderer, fontSmall, senderLine, bubbleX, bubbleY + 2, pal.accentAlt);
                    } else {
                        SDL_Color bg = isMsgSel ? pal.bgItemSelected : (msg.outgoing ? pal.bgBubbleOut : pal.bgBubbleIn);
                        drawRoundedBox(renderer, bubbleX, bubbleY, bubbleW, bubbleH, 14, bg);
                        drawText(renderer, fontSmall, senderLine, bubbleX + 14, bubbleY + 7, pal.accentAlt, bubbleW - 28);
                        int cy = bubbleY + 8 + senderH + 5;
                        if (msg.replyToMsgId > 0) {
                            fillRect(renderer, bubbleX + 14, cy, 3, 28, pal.accent);
                            drawText(renderer, fontSmall, truncateUtf8(msg.replyToSender, 26), bubbleX + 22, cy - 1, pal.accent, bubbleW - 36);
                            drawText(renderer, fontSmall, truncateUtf8(msg.replyToText, 44), bubbleX + 22, cy + 14, pal.textSecondary, bubbleW - 36);
                            cy += 34;
                        }
                        if (mtex.tex && drawW > 0) {
                            SDL_Rect dst{bubbleX + 14, cy, drawW, drawH};
                            SDL_RenderCopy(renderer, mtex.tex, nullptr, &dst);
                            mRect = dst;
                            cy += drawH + 8;
                        }
                        if (msg.hasVideo) {
                            drawRoundedBox(renderer, bubbleX + 14, cy, 214, 24, 10, pal.accent);
                            drawText(renderer, fontSmall, "PLAY STREAM (" + fmtDuration(msg.videoDuration) + ")", bubbleX + 24, cy + 4, pal.badgeText);
                            cy += 30;
                        }
                        if (!hideText && !dispText.empty()) {
                            drawText(renderer, fontRegular, dispText, bubbleX + 14, cy, pal.textPrimary, kMaxTextW);
                            cy += textH + 8;
                        }
                        if (!reactionLine.empty()) {
                            drawText(renderer, fontSmall, reactionLine, bubbleX + 14, cy, pal.accentAlt, bubbleW - 28);
                        }
                    }

                    SDL_Rect hitRect{};
                    if (SDL_IntersectRect(&bRect, &chatClip, &hitRect)) {
                        drawnBubbles.push_back({hitRect, mRect, msgIdx});
                    }
                    visIdx++;
                    curBottomY = bubbleY - 8;
                }
                SDL_RenderSetClipRect(renderer, nullptr);
                if (msgs.empty()) {
                    drawText(renderer, fontRegular, "No messages loaded. Tap [A] to retry or check [L] Logs.", kSidebarW + 28, kHeaderH + 40, pal.textSecondary);
                }
            } else {
                drawText(renderer, fontRegular, "No chats in this filter. Switch with [Left/Right] or [R] Sync.", kSidebarW + 24, kHeaderH + 40, pal.textSecondary);
            }
        } else {
            drawText(renderer, fontTitle, "Not Signed In", kSidebarW + 20, 16, pal.textPrimary);
            drawText(renderer, fontRegular, "Press [ZL] (or tap Auth) to Sign In with your Telegram phone number.", kSidebarW + 28, kHeaderH + 40, pal.textSecondary);
        }

        fillRect(renderer, kSidebarW, kScreenH - kInputBarH, kScreenW - kSidebarW, kInputBarH, pal.bgInput);
        fillRect(renderer, kSidebarW, kScreenH - kInputBarH, kScreenW - kSidebarW, 1, pal.divider);
        drawText(renderer, fontRegular, "[X] Write (RU/EN)   [Touch] Swipe & Tap Photo/Video   [-] Select Msg", kSidebarW + 20, kScreenH - 39, pal.textSecondary);

        // Overlays
        if (overlay == OverlayMode::PhotoViewer) {
            fillRect(renderer, 0, 0, kScreenW, kScreenH, {8, 10, 14, 255});
            CachedTex pt = getMediaTexture(renderer, photoViewerMsg.mediaPath);
            if (pt.tex) {
                float sc = std::min(1220.0f / std::max(1, pt.w), 610.0f / std::max(1, pt.h));
                int dw = static_cast<int>(pt.w * sc);
                int dh = static_cast<int>(pt.h * sc);
                SDL_Rect dst{(kScreenW - dw) / 2, (kScreenH - 50 - dh) / 2, dw, dh};
                SDL_RenderCopy(renderer, pt.tex, nullptr, &dst);
            } else {
                drawText(renderer, fontTitle, "Loading image...", 540, 340, pal.accent);
            }
            fillRect(renderer, 0, kScreenH - 52, kScreenW, 52, pal.bgHeader);
            std::string cap = (photoViewerMsg.text == "[Photo]" || photoViewerMsg.text == "[File/Media]") ? "" : photoViewerMsg.text;
            drawText(renderer, fontRegular, truncateUtf8(cap.empty() ? photoViewerMsg.sender : cap, 70), 24, kScreenH - 36, pal.textPrimary);
            drawText(renderer, fontSmall, "[B] / Tap anywhere to close", kScreenW - 230, kScreenH - 34, pal.accentAlt);
        } else if (overlay == OverlayMode::Settings) {
            drawStyledBox(renderer, 160, 60, 960, 600, 1, pal.bgSidebar);
            fillRect(renderer, 160, 60, 960, 54, pal.bgHeader);
            drawText(renderer, fontTitle, "exteraGram & Telegram Settings", 184, 72, pal.accent);
            drawText(renderer, fontSmall, "[Left/Right] Tab   [A]/Tap Edit   [B/Y] Close", 760, 78, pal.textSecondary);

            const char* sTabs[3] = {"1. Telegram", "2. exteraGram", "3. Proxy & Bypass"};
            for (int t = 0; t < 3; ++t) {
                int tx = 180 + t * 305;
                drawStyledBox(renderer, tx, 122, 295, 36, 1, t == settingsTab ? pal.bgItemSelected : pal.bgInput);
                drawText(renderer, fontRegular, sTabs[t], tx + 16, 129, t == settingsTab ? pal.accent : pal.textSecondary);
            }

            std::vector<std::string> labels, values;
            if (settingsTab == 0) {
                labels = {
                    "My Telegram Profile", "Privacy: Phone Number", "Privacy: Last Seen",
                    "Sync Chats & Channels", "History Message Limit", "Phone / 2FA Auth Menu", "Log Out Session"
                };
                values = {
                    tgProfile.loaded ? truncateUtf8(tgProfile.firstName, 16) : "Open [ZR]",
                    privacyName(privacyPhone), privacyName(privacyLastSeen),
                    mtproto.isAuthorized() ? "Run Sync" : "Sign in first",
                    std::to_string(config.historyLimit) + " msgs",
                    mtproto.isAuthorized() ? "Authorized" : "Open [ZL]",
                    "Disconnect & Wipe"
                };
            } else if (settingsTab == 1) {
                const char* idOpts[3] = {"Hide", "Telegram API", "Bot API"};
                labels = {
                    "Theme Palette", "Avatar Corners", "Show ID & DC",
                    "Format Time with Seconds", "Filter Zalgo Text", "Auto-Load Photos & Stickers",
                    "Keyboard Mode", "Compact Chat List", "Hide Phone Number", "Chat Type Prefixes"
                };
                values = {
                    pal.name, cornerName(config.avatarCorners), idOpts[config.showIdAndDc],
                    config.showSeconds ? "12:34:56" : "12:34", config.filterZalgo ? "ON" : "OFF",
                    config.autoLoadMedia ? "ON" : "OFF",
                    config.useRuKeyboard ? "Built-in RU/EN" : "System swkbd",
                    config.compactMode ? "ON" : "OFF", config.hidePhoneNumber ? "ON" : "OFF",
                    config.showChatPrefixes ? "ON" : "OFF"
                };
            } else {
                labels = {
                    "Proxy Bypass Mode", "Proxy Host / IP", "Proxy Port",
                    "Proxy Username", "Proxy Password", "MTProto DC Host",
                    "API Mirror URL", "Clear Log File"
                };
                values = {
                    proxyTypeName(config.proxyType), config.proxyHost.empty() ? "<None>" : config.proxyHost, std::to_string(config.proxyPort),
                    config.proxyUser.empty() ? "<None>" : config.proxyUser, config.proxyPass.empty() ? "<None>" : "***", config.dcIp,
                    truncateUtf8(config.apiMirror, 24), "Wipe"
                };
            }

            int cnt = static_cast<int>(labels.size());
            for (int v = 0; v < kSettingsVisible; ++v) {
                int idx = settingsScroll + v;
                if (idx >= cnt) break;
                int sy = 174 + v * 76;
                if (idx == selectedSetting) drawStyledBox(renderer, 184, sy, 912, 64, 1, pal.bgItemSelected);
                drawText(renderer, fontRegular, labels[idx], 204, sy + 19, pal.textPrimary);
                drawText(renderer, fontRegular, values[idx], 700, sy + 19, pal.accentAlt);
            }
        } else if (overlay == OverlayMode::Profile) {
            drawStyledBox(renderer, 180, 65, 920, 590, 1, pal.bgSidebar);
            fillRect(renderer, 180, 65, 920, 54, pal.bgHeader);
            drawText(renderer, fontTitle, "Telegram Profile", 204, 77, pal.accent);
            drawText(renderer, fontSmall, "[A]/Tap Edit   [B/ZR] Close", 830, 84, pal.textSecondary);

            fillRect(renderer, 204, 132, 872, 108, pal.bgHeader);
            std::string fullName = tgProfile.firstName + (tgProfile.lastName.empty() ? "" : (" " + tgProfile.lastName));
            if (fullName.empty()) fullName = mtproto.isAuthorized() ? mtproto.loggedInUser() : "Guest (Sign in via [ZL])";

            SDL_Texture* pAv = getAvatarTexture(renderer, tgProfile.avatarPath, 76, config.avatarCorners);
            if (pAv) {
                SDL_Rect dst{222, 148, 76, 76};
                SDL_RenderCopy(renderer, pAv, nullptr, &dst);
            } else {
                drawStyledBox(renderer, 222, 148, 76, 76, config.avatarCorners, pal.accent);
                drawText(renderer, fontTitle, firstUtf8Char(fullName), 248, 170, pal.badgeText);
            }

            drawText(renderer, fontTitle, truncateUtf8(fullName, 30) + (tgProfile.premium ? " [Premium]" : ""), 316, 146, pal.textPrimary);
            std::string handle = tgProfile.username.empty() ? "No @username" : ("@" + tgProfile.username);
            std::string phoneDisp = maskPhone(tgProfile.phone.empty() ? config.phoneNumber : tgProfile.phone, config.hidePhoneNumber);
            drawText(renderer, fontRegular, handle + "   |   " + phoneDisp, 316, 178, pal.accentAlt);
            if (config.showIdAndDc > 0 && tgProfile.userId != 0) {
                drawText(renderer, fontSmall, "ID: " + std::to_string(tgProfile.userId) + "   DC" + std::to_string(config.dcId) +
                         "   Common chats: " + std::to_string(tgProfile.commonChatsCount), 316, 208, pal.textSecondary);
            }

            const char* pLabels[kProfileRows] = {
                "First Name", "Last Name", "Bio / About", "Username (@)",
                "Hide Phone Number", "Refresh Profile from TG", "Log Out Account"
            };
            std::string pVals[kProfileRows] = {
                tgProfile.firstName.empty() ? "<Empty>" : truncateUtf8(tgProfile.firstName, 22),
                tgProfile.lastName.empty() ? "<Empty>" : truncateUtf8(tgProfile.lastName, 22),
                tgProfile.about.empty() ? "<No bio>" : truncateUtf8(tgProfile.about, 24),
                tgProfile.username.empty() ? "<None>" : ("@" + tgProfile.username),
                config.hidePhoneNumber ? "Hidden" : "Visible",
                "Sync Now", "Sign Out & Wipe Session"
            };
            for (int i = 0; i < kProfileRows; ++i) {
                int sy = 252 + i * 56;
                if (i == selectedProfileRow) drawStyledBox(renderer, 204, sy, 872, 48, 1, pal.bgItemSelected);
                drawText(renderer, fontRegular, pLabels[i], 224, sy + 12, pal.textPrimary);
                drawText(renderer, fontRegular, pVals[i], 680, sy + 12, pal.accentAlt);
            }
        } else if (overlay == OverlayMode::PhoneLogin) {
            drawStyledBox(renderer, 200, 80, 880, 560, 1, pal.bgSidebar);
            fillRect(renderer, 200, 80, 880, 56, pal.bgHeader);
            drawText(renderer, fontTitle, "Phone Login (MTProto 2.0)", 224, 94, pal.accent);
            drawText(renderer, fontSmall, "[A]/Tap Edit/Run   [L] Logs   [B] Close", 760, 100, pal.textSecondary);

            const char* labels[kLoginRows] = {
                "1. API ID (my.telegram.org)", "2. API Hash (my.telegram.org)",
                "3. Phone Number (+7...)", "4. Send Verification Code",
                "5. Verification Code", "6. Sign In", "7. 2FA Cloud Password"
            };
            std::string vals[kLoginRows] = {
                config.apiId > 0 ? std::to_string(config.apiId) : "<Not Set>",
                config.apiHash.empty() ? "<Not Set>" : truncateUtf8(config.apiHash, 18),
                config.phoneNumber.empty() ? "<Not Set>" : config.phoneNumber,
                mtproto.authState() == AuthState::CodeSent ? "Code Sent (Resend)" : "Send Code",
                smsCodeInput.empty() ? "<Enter Code>" : smsCodeInput,
                mtproto.authState() == AuthState::Authorized ? ("Signed in: " + mtproto.loggedInUser()) : "Submit Sign In",
                mtproto.authState() == AuthState::Need2FA ? "Required! Press [A]" : (password2faInput.empty() ? "<Optional>" : "********")
            };

            for (int i = 0; i < kLoginRows; ++i) {
                int sy = 152 + i * 66;
                if (i == selectedLoginRow) drawStyledBox(renderer, 220, sy, 840, 56, 1, pal.bgItemSelected);
                drawText(renderer, fontRegular, labels[i], 240, sy + 15, pal.textPrimary);
                drawText(renderer, fontRegular, vals[i], 680, sy + 15, pal.accentAlt);
            }
        } else if (overlay == OverlayMode::MessageActions) {
            drawStyledBox(renderer, 320, 180, 640, 360, 1, pal.bgSidebar);
            fillRect(renderer, 320, 180, 640, 52, pal.bgHeader);
            drawText(renderer, fontTitle, "Message Actions", 342, 192, pal.accent);
            auto filtered = buildFilteredIndices();
            if (!filtered.empty() && selectedFilteredIdx < filtered.size() &&
                actionMsgIdx < tgDialogs[filtered[selectedFilteredIdx]].messages.size()) {
                const TgMessage& message = tgDialogs[filtered[selectedFilteredIdx]].messages[actionMsgIdx];
                drawText(renderer, fontSmall, truncateUtf8(message.sender + ": " + message.text, 64), 342, 246, pal.textSecondary);
                const char* labels[4] = {"Reply to message", "Edit own message", "React / remove", "Delete message"};
                for (int i = 0; i < 4; ++i) {
                    int y = 286 + i * 64;
                    if (i == selectedMsgAction) drawStyledBox(renderer, 342, y, 596, 52, 1, pal.bgItemSelected);
                    drawText(renderer, fontRegular, labels[i], 362, y + 14, pal.textPrimary);
                }
            }
            drawText(renderer, fontSmall, "[Up/Down] Select  [A] Confirm  [B] Close", 342, 500, pal.textSecondary);
        } else if (overlay == OverlayMode::Logs) {
            drawStyledBox(renderer, 60, 50, 1160, 620, 1, pal.bgSidebar);
            fillRect(renderer, 60, 50, 1160, 52, pal.bgHeader);
            drawText(renderer, fontTitle, "Live Logs (sdmc:/switch/exteraSwitch/exteraSwitch.log)", 80, 62, pal.accent);
            drawText(renderer, fontSmall, "[X] Clear", 980, 68, pal.accentAlt);
            drawText(renderer, fontSmall, "[B] Close", 1115, 68, pal.textSecondary);

            auto lines = Logger::instance().getLinesSnapshot();
            constexpr int kMaxShow = 22;
            int maxScroll = std::max(0, static_cast<int>(lines.size()) - kMaxShow);
            if (logScroll > maxScroll) logScroll = maxScroll;
            int start = std::max(0, static_cast<int>(lines.size()) - kMaxShow - logScroll);
            int ly = 114;
            for (int i = start; i < static_cast<int>(lines.size()) && ly < 650; ++i) {
                SDL_Color c = (lines[i].find("[ERR/") != std::string::npos) ? pal.accent : pal.textPrimary;
                drawText(renderer, fontSmall, truncateUtf8(lines[i], 118), 78, ly, c);
                ly += 24;
            }
        }

        SDL_RenderPresent(renderer);
    }

    LOG_INFO("APP", "Exiting cleanly...");
    clearRichTextCache();
    emojiPackShutdown();
    gfxCacheShutdown();
    if (fontRegular) TTF_CloseFont(fontRegular);
    if (fontSmall) TTF_CloseFont(fontSmall);
    if (fontTitle) TTF_CloseFont(fontTitle);
    TTF_Quit();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    plExit();
    csrngExit();
    nifmExit();
    socketExit();
    return 0;
}
