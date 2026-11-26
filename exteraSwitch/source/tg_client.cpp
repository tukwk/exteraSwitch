#include "tg_client.hpp"
#include "logger.hpp"
#include <curl/curl.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace {
size_t writeCallback(void* contents, size_t size, size_t nmemb, void* userp) {
    auto* buf = static_cast<std::string*>(userp);
    buf->append(static_cast<const char*>(contents), size * nmemb);
    return size * nmemb;
}

std::string formatCurrentTime() {
    std::time_t now = std::time(nullptr);
    std::tm* tmNow = std::localtime(&now);
    char buf[16];
    if (tmNow) {
        std::snprintf(buf, sizeof(buf), "%02d:%02d", tmNow->tm_hour, tmNow->tm_min);
    } else {
        std::snprintf(buf, sizeof(buf), "00:00");
    }
    return std::string(buf);
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:   out += c; break;
        }
    }
    return out;
}

std::string extractJsonString(const std::string& json, const std::string& key, size_t startPos = 0) {
    std::string pattern = "\"" + key + "\":\"";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return "";
    pos += pattern.size();
    std::string result;
    while (pos < json.size()) {
        char c = json[pos++];
        if (c == '\\' && pos < json.size()) {
            char next = json[pos++];
            if (next == 'n') result += '\n';
            else result += next;
        } else if (c == '"') {
            break;
        } else {
            result += c;
        }
    }
    return result;
}

int64_t extractJsonInt64(const std::string& json, const std::string& key, size_t startPos = 0) {
    std::string pattern = "\"" + key + "\":";
    size_t pos = json.find(pattern, startPos);
    if (pos == std::string::npos) return 0;
    pos += pattern.size();
    return std::strtoll(json.c_str() + pos, nullptr, 10);
}
} // namespace

TgSwitchClient::TgSwitchClient() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    seedDemoDialogs();
}

TgSwitchClient::~TgSwitchClient() {
    curl_global_cleanup();
}

void TgSwitchClient::seedDemoDialogs() {
    dialogs_.clear();

    ChatDialog welcome;
    welcome.chatId = 1;
    welcome.title = "exteraSwitch Info";
    welcome.lastPreview = "Press [ZL] Phone Login, [L] Logs, [Y] Bypass/Proxy";
    welcome.unreadCount = 1;
    welcome.messages = {
        {1, "exteraSwitch", "Native Switch (.nro) client built with libnx + SDL2.", "18:30", false},
        {2, "exteraSwitch", "Press [L] anytime to view live network/proxy logs.", "18:31", false},
        {3, "exteraSwitch", "Press [Y] to set SOCKS5/HTTP proxy or API mirror.", "18:32", false},
        {4, "exteraSwitch", "Press [ZL] for MTProto Phone Number Login.", "18:33", false}
    };

    ChatDialog devNotes;
    devNotes.chatId = 2;
    devNotes.title = "exteraGram Core";
    devNotes.lastPreview = "MTProto 2.0 + Proxy Bypass ready";
    devNotes.unreadCount = 0;
    devNotes.messages = {
        {1, "Notes", "Official Telegram RSA key & Layer 233 imported from exteraGram.", "18:35", false},
        {2, "You", "Logs saved to sdmc:/switch/exteraSwitch/exteraSwitch.log", "18:36", true}
    };

    dialogs_.push_back(welcome);
    dialogs_.push_back(devNotes);
}

ChatDialog& TgSwitchClient::getOrCreateDialog(int64_t chatId, const std::string& title) {
    for (auto& d : dialogs_) {
        if (d.chatId == chatId) {
            if (!title.empty()) d.title = title;
            return d;
        }
    }
    ChatDialog created;
    created.chatId = chatId;
    created.title = title.empty() ? ("Chat " + std::to_string(chatId)) : title;
    dialogs_.push_back(created);
    return dialogs_.back();
}

std::string TgSwitchClient::baseUrl() const {
    if (!cfg_ || cfg_->apiMirror.empty()) return "https://api.telegram.org";
    std::string u = cfg_->apiMirror;
    while (!u.empty() && u.back() == '/') u.pop_back();
    return u;
}

void TgSwitchClient::applyCurlOptions(void* curlHandle) {
    CURL* curl = static_cast<CURL*>(curlHandle);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 6L);
    long verify = (cfg_ && cfg_->sslVerify) ? 1L : 0L;
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, verify);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, verify ? 2L : 0L);

    if (cfg_ && cfg_->proxyType != ProxyType::None && !cfg_->proxyHost.empty()) {
        std::string proxyAddr = cfg_->proxyHost + ":" + std::to_string(cfg_->proxyPort);
        curl_easy_setopt(curl, CURLOPT_PROXY, proxyAddr.c_str());

        long ptype = CURLPROXY_SOCKS5;
        if (cfg_->proxyType == ProxyType::Socks5RemoteDns) ptype = CURLPROXY_SOCKS5_HOSTNAME;
        else if (cfg_->proxyType == ProxyType::Http) ptype = CURLPROXY_HTTP;
        curl_easy_setopt(curl, CURLOPT_PROXYTYPE, ptype);

        if (!cfg_->proxyUser.empty()) {
            std::string up = cfg_->proxyUser + ":" + cfg_->proxyPass;
            curl_easy_setopt(curl, CURLOPT_PROXYUSERPWD, up.c_str());
        }
    }
}

std::string TgSwitchClient::httpGet(const std::string& url, long& outCode, std::string& outCurlErr) {
    outCode = 0;
    CURL* curl = curl_easy_init();
    if (!curl) {
        outCurlErr = "curl_easy_init failed";
        return "";
    }
    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    applyCurlOptions(curl);

    CURLcode res = curl_easy_perform(curl);
    if (res == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &outCode);
    } else {
        outCurlErr = curl_easy_strerror(res);
        LOG_ERR("NET", "GET failed: %s (%s)", outCurlErr.c_str(), url.c_str());
    }
    curl_easy_cleanup(curl);
    return response;
}

std::string TgSwitchClient::httpPostJson(const std::string& url, const std::string& body, long& outCode, std::string& outCurlErr) {
    outCode = 0;
    CURL* curl = curl_easy_init();
    if (!curl) {
        outCurlErr = "curl_easy_init failed";
        return "";
    }
    std::string response;
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeCallback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    applyCurlOptions(curl);

    CURLcode res = curl_easy_perform(curl);
    if (res == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &outCode);
    } else {
        outCurlErr = curl_easy_strerror(res);
        LOG_ERR("NET", "POST failed: %s", outCurlErr.c_str());
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return response;
}

bool TgSwitchClient::testConnection(std::string& outStatus) {
    if (!hasToken()) {
        outStatus = "No Bot Token (use [ZL] Phone Login or set Token)";
        LOG_INFO("NET", "%s", outStatus.c_str());
        return false;
    }
    long code = 0;
    std::string err;
    std::string url = baseUrl() + "/bot" + cfg_->botToken + "/getMe";
    LOG_INFO("NET", "Testing %s/bot***/getMe (proxy=%s)", baseUrl().c_str(), proxyTypeName(cfg_->proxyType));
    std::string resp = httpGet(url, code, err);
    if (code == 200 && resp.find("\"ok\":true") != std::string::npos) {
        std::string uname = extractJsonString(resp, "username");
        outStatus = "Connected: @" + (uname.empty() ? std::string("bot") : uname);
        LOG_INFO("NET", "%s", outStatus.c_str());
        return true;
    }
    outStatus = err.empty() ? ("HTTP " + std::to_string(code)) : err;
    LOG_ERR("NET", "testConnection failed: %s", outStatus.c_str());
    return false;
}

bool TgSwitchClient::pollUpdates(std::string& outStatus) {
    if (!hasToken()) {
        outStatus = "Demo mode";
        return false;
    }
    long code = 0;
    std::string err;
    std::string url = baseUrl() + "/bot" + cfg_->botToken + "/getUpdates?timeout=0&offset=" + std::to_string(lastUpdateId_ + 1);
    std::string resp = httpGet(url, code, err);
    if (code != 200 || resp.find("\"ok\":true") == std::string::npos) {
        outStatus = err.empty() ? ("Sync HTTP " + std::to_string(code)) : err;
        return false;
    }

    int count = 0;
    size_t pos = 0;
    while ((pos = resp.find("\"update_id\":", pos)) != std::string::npos) {
        int64_t updateId = extractJsonInt64(resp, "update_id", pos);
        if (updateId > lastUpdateId_) lastUpdateId_ = updateId;

        size_t chatPos = resp.find("\"chat\":{", pos);
        size_t nextUpdate = resp.find("\"update_id\":", pos + 12);
        if (chatPos != std::string::npos && (nextUpdate == std::string::npos || chatPos < nextUpdate)) {
            int64_t chatId = extractJsonInt64(resp, "id", chatPos);
            std::string title = extractJsonString(resp, "title", chatPos);
            if (title.empty()) title = extractJsonString(resp, "first_name", chatPos);
            if (title.empty()) title = extractJsonString(resp, "username", chatPos);
            std::string text = extractJsonString(resp, "text", pos);

            if (chatId != 0 && !text.empty()) {
                ChatDialog& dlg = getOrCreateDialog(chatId, title);
                dlg.messages.push_back({updateId, title, text, formatCurrentTime(), false});
                dlg.lastPreview = text;
                dlg.unreadCount++;
                count++;
            }
        }
        pos += 12;
    }
    outStatus = count > 0 ? ("Synced +" + std::to_string(count) + " msg") : "Up to date";
    LOG_INFO("NET", "pollUpdates: %s", outStatus.c_str());
    return true;
}

bool TgSwitchClient::sendMessage(int64_t chatId, const std::string& text, std::string& outStatus) {
    if (text.empty()) return false;

    ChatDialog& dlg = getOrCreateDialog(chatId, "");
    if (!hasToken() || chatId <= 2) {
        dlg.messages.push_back({static_cast<int64_t>(dlg.messages.size() + 1), "You", text, formatCurrentTime(), true});
        dlg.lastPreview = "You: " + text;
        outStatus = "Sent (local)";
        return true;
    }

    long code = 0;
    std::string err;
    std::string url = baseUrl() + "/bot" + cfg_->botToken + "/sendMessage";
    std::string body = "{\"chat_id\":" + std::to_string(chatId) + ",\"text\":\"" + jsonEscape(text) + "\"}";
    std::string resp = httpPostJson(url, body, code, err);
    if (code == 200 && resp.find("\"ok\":true") != std::string::npos) {
        dlg.messages.push_back({static_cast<int64_t>(dlg.messages.size() + 1), "You", text, formatCurrentTime(), true});
        dlg.lastPreview = "You: " + text;
        outStatus = "Sent via Telegram API";
        return true;
    }
    outStatus = err.empty() ? ("Send HTTP " + std::to_string(code)) : err;
    return false;
}
