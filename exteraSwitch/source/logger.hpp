#pragma once
#include <mutex>
#include <string>
#include <vector>

class Logger {
public:
    static Logger& instance();

    void log(const char* tag, const char* fmt, ...);
    std::vector<std::string> getLinesSnapshot();
    void clear();
    const char* logFilePath() const { return "sdmc:/switch/exteraSwitch/exteraSwitch.log"; }

private:
    Logger();
    std::mutex mutex_;
    std::vector<std::string> lines_;
    static constexpr size_t kMaxLines = 200;
};

#define LOG_INFO(tag, ...) Logger::instance().log(tag, __VA_ARGS__)
#define LOG_ERR(tag, ...)  Logger::instance().log("ERR/" tag, __VA_ARGS__)
