#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include "config.hpp"

enum class AuthState {
    NotStarted = 0,
    CodeSent = 1,
    Need2FA = 2,
    Authorized = 3
};

enum class PeerKind {
    User = 0,
    Chat = 1,
    Channel = 2
};

enum class TgMediaKind {
    None = 0,
    Photo = 1,
    Sticker = 2,
    Thumb = 3,
    Video = 4
};

struct TgUserProfile {
    int64_t userId = 0;
    int64_t photoId = 0;
    int32_t photoDcId = 0;
    std::string firstName;
    std::string lastName;
    std::string username;
    std::string phone;
    std::string about;
    std::string avatarPath;
    bool avatarTried = false;
    bool premium = false;
    bool verified = false;
    int commonChatsCount = 0;
    bool loaded = false;
};

struct TgReaction {
    std::string emoji;
    int32_t count = 0;
    bool chosen = false;
};

struct TgMessage {
    int32_t id = 0;
    int32_t date = 0;
    std::string sender;
    std::string text;
    std::string timeStr;
    bool outgoing = false;

    TgMediaKind mediaKind = TgMediaKind::None;
    bool mediaIsPhoto = true; // true=inputPhotoFileLocation, false=inputDocumentFileLocation
    int64_t mediaId = 0;
    int64_t mediaAccessHash = 0;
    int32_t mediaDcId = 0;
    std::vector<uint8_t> mediaFileRef;
    std::string mediaThumbSize;
    std::string mediaPath;
    bool mediaTried = false;

    bool hasVideo = false;
    int64_t videoSizeBytes = 0;
    double videoDuration = 0.0;

    int32_t replyToMsgId = 0;
    std::string replyToSender;
    std::string replyToText;
    std::vector<TgReaction> reactions;
};

struct TgDialog {
    PeerKind kind = PeerKind::User;
    int64_t id = 0;
    int64_t accessHash = 0;
    int64_t photoId = 0;
    int32_t photoDcId = 0;
    std::string title;
    std::string username;
    std::string lastPreview;
    std::string timeStr;
    std::string avatarPath;
    bool avatarTried = false;
    int32_t topMessageId = 0;
    int32_t unreadCount = 0;
    bool isSelf = false;
    bool isChannel = false;
    bool isGroup = false;
    bool isBot = false;
    bool isVerified = false;
    bool isPinned = false;
    std::vector<std::string> availableReactions;
    bool historyLoaded = false;
    std::vector<TgMessage> messages;
};

class MtprotoClient {
public:
    MtprotoClient();
    ~MtprotoClient();

    void setConfig(const ExteraSwitchConfig* cfg) { cfg_ = cfg; }
    AuthState authState() const { return authState_; }
    const std::string& phoneCodeHash() const { return phoneCodeHash_; }
    const std::string& loggedInUser() const { return loggedInUser_; }
    bool isAuthorized() const { return authState_ == AuthState::Authorized && hasAuthKey_; }

    // Session persistence (sdmc:/switch/exteraSwitch/session.dat)
    bool loadSession();
    bool saveSession() const;
    bool logOut(std::string& outErr);

    // Connects (via SOCKS5/HTTP proxy if configured) & performs MTProto 2.0 DH handshake
    bool ensureConnected(std::string& outErr);
    void disconnect();

    // Auth flow
    bool sendCode(const std::string& phone, std::string& outErr);
    bool signIn(const std::string& phone, const std::string& code, std::string& outErr);
    bool checkPassword(const std::string& password, std::string& outErr);

    // Real Telegram API via MTProto 2.0
    bool fetchProfile(TgUserProfile& outProfile, std::string& outErr);
    bool updateProfile(const std::string& firstName, const std::string& lastName, const std::string& about, std::string& outErr);
    bool updateUsername(const std::string& username, std::string& outErr);
    bool fetchPrivacy(bool phoneKey, int& outMode, std::string& outErr); // 0=All, 1=Contacts, 2=Nobody
    bool setPrivacy(bool phoneKey, int mode, std::string& outErr);
    bool fetchDialogs(std::vector<TgDialog>& outDialogs, int limit, std::string& outErr);
    bool fetchHistory(TgDialog& dlg, int limit, std::string& outErr);
    bool sendPeerMessage(TgDialog& dlg, const std::string& text, std::string& outErr, int32_t replyToMsgId = 0);
    bool forwardPeerMessage(TgDialog& from, const TgMessage& message, TgDialog& to, std::string& outErr);
    bool editPeerMessage(TgDialog& dlg, TgMessage& message, const std::string& text, std::string& outErr);
    bool deletePeerMessage(TgDialog& dlg, const TgMessage& message, std::string& outErr);
    bool sendPeerReaction(TgDialog& dlg, TgMessage& message, const std::string& emoji, std::string& outErr);

    // Media / Avatar downloaders & streaming chunk reader
    bool downloadDialogAvatar(TgDialog& dlg);
    bool downloadProfileAvatar(TgUserProfile& prof);
    bool downloadMessageMedia(TgMessage& msg, bool highRes = false);
    bool readFileChunk(int& ioDcId, const std::vector<uint8_t>& inputFileLoc,
                       int64_t offset, uint32_t limit, std::vector<uint8_t>& outChunk, std::string& outErr);
    std::unique_ptr<MtprotoClient> cloneForDc(int dcId, std::string& outErr);

private:
    const ExteraSwitchConfig* cfg_ = nullptr;
    ExteraSwitchConfig overrideCfg_{};
    bool hasOverrideCfg_ = false;
    int sock_ = -1;
    bool abridgedInit_ = false;
    bool hasAuthKey_ = false;
    uint8_t authKey_[256]{};
    uint64_t authKeyId_ = 0;
    uint64_t serverSalt_ = 0;
    uint64_t sessionId_ = 0;
    uint32_t seqNo_ = 0;
    uint32_t contentSeqNo_ = 0;
    bool connectionInited_ = false;
    int64_t timeOffset_ = 0;

    AuthState authState_ = AuthState::NotStarted;
    std::string phoneCodeHash_;
    std::string loggedInUser_;

    std::map<int, std::unique_ptr<MtprotoClient>> dcPool_;

    const ExteraSwitchConfig* activeCfg() const { return hasOverrideCfg_ ? &overrideCfg_ : cfg_; }
    bool connectTcp(const std::string& host, int port, std::string& outErr);
    bool doSocks5Handshake(const std::string& targetHost, int targetPort, std::string& outErr);
    bool doHttpConnectHandshake(const std::string& targetHost, int targetPort, std::string& outErr);

    bool sendAbridged(const std::vector<uint8_t>& payload);
    bool recvAbridged(std::vector<uint8_t>& outPayload, int timeoutMs = 10000);

    bool performDhHandshake(std::string& outErr);
    bool sendPlainRpc(const std::vector<uint8_t>& body, std::vector<uint8_t>& outResp, std::string& outErr);
    bool sendEncryptedRpc(const std::vector<uint8_t>& body, std::vector<uint8_t>& outResp, std::string& outErr, int retriesLeft = 3);

    bool exportAuthToDc(int dcId, int64_t& outId, std::vector<uint8_t>& outBytes, std::string& outErr);
    bool importAuthFromDc(int64_t id, const std::vector<uint8_t>& bytes, std::string& outErr);
    MtprotoClient* getFileClientForDc(int dcId, std::string& outErr);
    bool downloadLocation(int dcId, const std::vector<uint8_t>& inputFileLoc, const std::string& destPath, size_t maxBytes, std::string& outErr);

    int64_t nextMsgId();
};
