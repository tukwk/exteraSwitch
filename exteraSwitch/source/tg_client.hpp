#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "config.hpp"

struct ChatMessage {
    int64_t id = 0;
    std::string sender;
    std::string text;
    std::string timeStr;
    bool outgoing = false;
};

struct ChatDialog {
    int64_t chatId = 0;
    std::string title;
    std::string lastPreview;
    int unreadCount = 0;
    std::vector<ChatMessage> messages;
};

class TgSwitchClient {
public:
    TgSwitchClient();
    ~TgSwitchClient();

    void setConfig(const ExteraSwitchConfig* cfg) { cfg_ = cfg; }
    bool hasToken() const { return cfg_ && !cfg_->botToken.empty(); }

    // Checks <apiMirror>/bot<TOKEN>/getMe (with configured proxy bypass)
    bool testConnection(std::string& outStatus);

    // Polls getUpdates and appends new incoming messages
    bool pollUpdates(std::string& outStatus);

    // Sends a message to chatId (via sendMessage if token is set, or local echo in demo mode)
    bool sendMessage(int64_t chatId, const std::string& text, std::string& outStatus);

    std::vector<ChatDialog>& dialogs() { return dialogs_; }
    const std::vector<ChatDialog>& dialogs() const { return dialogs_; }

private:
    const ExteraSwitchConfig* cfg_ = nullptr;
    int64_t lastUpdateId_ = 0;
    std::vector<ChatDialog> dialogs_;

    void seedDemoDialogs();
    ChatDialog& getOrCreateDialog(int64_t chatId, const std::string& title);
    std::string baseUrl() const;
    std::string httpGet(const std::string& url, long& outCode, std::string& outCurlErr);
    std::string httpPostJson(const std::string& url, const std::string& body, long& outCode, std::string& outCurlErr);
    void applyCurlOptions(void* curlHandle);
};
