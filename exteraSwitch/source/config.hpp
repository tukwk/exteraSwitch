#pragma once
#include <cstdint>
#include <string>
#include "theme.hpp"

enum class ProxyType {
    None = 0,
    Socks5 = 1,
    Socks5RemoteDns = 2,
    Http = 3
};

inline const char* proxyTypeName(ProxyType t) {
    switch (t) {
        case ProxyType::Socks5:          return "SOCKS5";
        case ProxyType::Socks5RemoteDns: return "SOCKS5H (Remote DNS)";
        case ProxyType::Http:            return "HTTP";
        case ProxyType::None:
        default:                         return "OFF";
    }
}

struct ExteraSwitchConfig {
    ThemeMode theme = ThemeMode::ExteraDark;
    int avatarCorners = 0; // 0=Circle, 1=Squircle, 2=Square
    bool showSeconds = true;
    bool hidePhoneNumber = true;
    int showIdAndDc = 1; // 0=Hide, 1=Telegram API, 2=Bot API (from exteraGram GeneralPreferences)
    bool disableNumberRounding = true;
    bool hideSponsored = true;
    bool filterZalgo = true;
    bool compactMode = false;
    bool autoLoadMedia = true;
    bool useRuKeyboard = true;
    bool showChatPrefixes = true;
    int historyLimit = 30;

    // Bypass / Proxy settings
    ProxyType proxyType = ProxyType::None;
    std::string proxyHost;
    int proxyPort = 1080;
    std::string proxyUser;
    std::string proxyPass;
    std::string apiMirror = "https://api.telegram.org";
    bool sslVerify = false;

    // Bot API fallback
    std::string botToken;

    // MTProto Phone Auth settings
    int32_t apiId = 0;
    std::string apiHash;
    std::string phoneNumber;
    std::string dcIp = "149.154.167.50"; // Official Telegram DC2
    int dcPort = 443;
    int dcId = 2;

    void load();
    void save() const;
};
