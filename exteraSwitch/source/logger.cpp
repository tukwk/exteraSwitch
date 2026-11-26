#include "logger.hpp"
#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <sys/stat.h>

Logger::Logger() {
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/exteraSwitch", 0777);
}

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

void Logger::log(const char* tag, const char* fmt, ...) {
    char msg[512];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, args);
    va_end(args);

    std::time_t now = std::time(nullptr);
    std::tm* tmNow = std::localtime(&now);
    char timeBuf[16] = "00:00:00";
    if (tmNow) {
        std::snprintf(timeBuf, sizeof(timeBuf), "%02d:%02d:%02d",
                      tmNow->tm_hour, tmNow->tm_min, tmNow->tm_sec);
    }

    char fullLine[600];
    std::snprintf(fullLine, sizeof(fullLine), "[%s][%s] %s", timeBuf, tag, msg);

    std::lock_guard<std::mutex> lock(mutex_);
    lines_.emplace_back(fullLine);
    if (lines_.size() > kMaxLines) {
        lines_.erase(lines_.begin());
    }

    FILE* f = std::fopen(logFilePath(), "a");
    if (f) {
        std::fprintf(f, "%s\n", fullLine);
        std::fclose(f);
    }
}

std::vector<std::string> Logger::getLinesSnapshot() {
    std::lock_guard<std::mutex> lock(mutex_);
    return lines_;
}

void Logger::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    lines_.clear();
    FILE* f = std::fopen(logFilePath(), "w");
    if (f) std::fclose(f);
}
