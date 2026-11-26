#include "config.hpp"
#include "logger.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

namespace {
constexpr const char* kConfigDir  = "sdmc:/switch/exteraSwitch";
constexpr const char* kConfigPath = "sdmc:/switch/exteraSwitch/config.ini";

void ensureConfigDir() {
    mkdir("sdmc:/switch", 0777);
    mkdir(kConfigDir, 0777);
}
} // namespace

void ExteraSwitchConfig::load() {
    FILE* f = std::fopen(kConfigPath, "r");
    if (!f) {
        LOG_INFO("CFG", "No config.ini found, using defaults");
        return;
    }

    char line[512];
    while (std::fgets(line, sizeof(line), f)) {
        size_t len = std::strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) {
            line[--len] = '\0';
        }
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char* key = line;
        const char* val = eq + 1;

        if (std::strcmp(key, "theme") == 0) {
            int t = std::atoi(val);
            if (t >= 0 && t <= 2) theme = static_cast<ThemeMode>(t);
        } else if (std::strcmp(key, "square_avatars") == 0) {
            avatarCorners = (std::strcmp(val, "1") == 0) ? 2 : 0;
        } else if (std::strcmp(key, "avatar_corners") == 0) {
            int v = std::atoi(val);
            if (v >= 0 && v <= 2) avatarCorners = v;
        } else if (std::strcmp(key, "show_seconds") == 0) {
            showSeconds = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "hide_phone") == 0) {
            hidePhoneNumber = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "show_id_dc") == 0) {
            int v = std::atoi(val);
            if (v >= 0 && v <= 2) showIdAndDc = v;
        } else if (std::strcmp(key, "disable_rounding") == 0) {
            disableNumberRounding = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "hide_sponsored") == 0) {
            hideSponsored = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "filter_zalgo") == 0) {
            filterZalgo = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "compact_mode") == 0) {
            compactMode = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "autoload_media") == 0) {
            autoLoadMedia = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "use_ru_kbd") == 0) {
            useRuKeyboard = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "show_prefixes") == 0) {
            showChatPrefixes = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "history_limit") == 0) {
            int v = std::atoi(val);
            if (v >= 10 && v <= 100) historyLimit = v;
        } else if (std::strcmp(key, "proxy_type") == 0) {
            int p = std::atoi(val);
            if (p >= 0 && p <= 3) proxyType = static_cast<ProxyType>(p);
        } else if (std::strcmp(key, "proxy_host") == 0) {
            proxyHost = val;
        } else if (std::strcmp(key, "proxy_port") == 0) {
            int p = std::atoi(val);
            if (p > 0 && p <= 65535) proxyPort = p;
        } else if (std::strcmp(key, "proxy_user") == 0) {
            proxyUser = val;
        } else if (std::strcmp(key, "proxy_pass") == 0) {
            proxyPass = val;
        } else if (std::strcmp(key, "api_mirror") == 0) {
            if (val[0] != '\0') apiMirror = val;
        } else if (std::strcmp(key, "ssl_verify") == 0) {
            sslVerify = (std::strcmp(val, "1") == 0);
        } else if (std::strcmp(key, "bot_token") == 0) {
            botToken = val;
        } else if (std::strcmp(key, "api_id") == 0) {
            apiId = std::atoi(val);
        } else if (std::strcmp(key, "api_hash") == 0) {
            apiHash = val;
        } else if (std::strcmp(key, "phone_number") == 0) {
            phoneNumber = val;
        } else if (std::strcmp(key, "dc_ip") == 0) {
            if (val[0] != '\0') dcIp = val;
        } else if (std::strcmp(key, "dc_port") == 0) {
            int p = std::atoi(val);
            if (p > 0 && p <= 65535) dcPort = p;
        } else if (std::strcmp(key, "dc_id") == 0) {
            int d = std::atoi(val);
            if (d >= 1 && d <= 5) dcId = d;
        }
    }
    std::fclose(f);
    LOG_INFO("CFG", "Loaded config (proxy=%s %s:%d, mirror=%s, dc=%d %s:%d)",
             proxyTypeName(proxyType), proxyHost.c_str(), proxyPort,
             apiMirror.c_str(), dcId, dcIp.c_str(), dcPort);
}

void ExteraSwitchConfig::save() const {
    ensureConfigDir();
    FILE* f = std::fopen(kConfigPath, "w");
    if (!f) {
        LOG_ERR("CFG", "Failed to write config.ini");
        return;
    }
    std::fprintf(f, "theme=%d\n", static_cast<int>(theme));
    std::fprintf(f, "avatar_corners=%d\n", avatarCorners);
    std::fprintf(f, "show_seconds=%d\n", showSeconds ? 1 : 0);
    std::fprintf(f, "hide_phone=%d\n", hidePhoneNumber ? 1 : 0);
    std::fprintf(f, "show_id_dc=%d\n", showIdAndDc);
    std::fprintf(f, "disable_rounding=%d\n", disableNumberRounding ? 1 : 0);
    std::fprintf(f, "hide_sponsored=%d\n", hideSponsored ? 1 : 0);
    std::fprintf(f, "filter_zalgo=%d\n", filterZalgo ? 1 : 0);
    std::fprintf(f, "compact_mode=%d\n", compactMode ? 1 : 0);
    std::fprintf(f, "autoload_media=%d\n", autoLoadMedia ? 1 : 0);
    std::fprintf(f, "use_ru_kbd=%d\n", useRuKeyboard ? 1 : 0);
    std::fprintf(f, "show_prefixes=%d\n", showChatPrefixes ? 1 : 0);
    std::fprintf(f, "history_limit=%d\n", historyLimit);
    std::fprintf(f, "proxy_type=%d\n", static_cast<int>(proxyType));
    std::fprintf(f, "proxy_host=%s\n", proxyHost.c_str());
    std::fprintf(f, "proxy_port=%d\n", proxyPort);
    std::fprintf(f, "proxy_user=%s\n", proxyUser.c_str());
    std::fprintf(f, "proxy_pass=%s\n", proxyPass.c_str());
    std::fprintf(f, "api_mirror=%s\n", apiMirror.c_str());
    std::fprintf(f, "ssl_verify=%d\n", sslVerify ? 1 : 0);
    std::fprintf(f, "bot_token=%s\n", botToken.c_str());
    std::fprintf(f, "api_id=%d\n", apiId);
    std::fprintf(f, "api_hash=%s\n", apiHash.c_str());
    std::fprintf(f, "phone_number=%s\n", phoneNumber.c_str());
    std::fprintf(f, "dc_ip=%s\n", dcIp.c_str());
    std::fprintf(f, "dc_port=%d\n", dcPort);
    std::fprintf(f, "dc_id=%d\n", dcId);
    std::fclose(f);
}
