#pragma once
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <string>
#include <cerrno>

// Producers never take the file lock. Only the writer and explicit user/watchdog
// commands touch disk. Two 2.5 MiB segments each for live and last incident.
class DiagnosticLog {
    static constexpr size_t limit = 2560 * 1024;
    std::mutex queueLock, diskLock;
    std::string base, pending;
    size_t dropped = 0;
    bool ready = false;
    static bool removeFile(const std::string &path) {
        return std::remove(path.c_str()) == 0 || errno == ENOENT;
    }
    bool move(const char *from, const char *to, bool optional = false) {
        const std::string target = base + to;
        if (std::rename((base + from).c_str(), target.c_str()) == 0) return true;
        return optional && errno == ENOENT && removeFile(target);
    }
    bool flushLocked() {
        std::string data;
        {
            std::lock_guard<std::mutex> lock(queueLock);
            pending.swap(data);
            if (dropped) data += "DROPPED " + std::to_string(dropped) + "\n";
            dropped = 0;
        }
        if (data.empty()) return true;
        const std::string path = base + "live.log";
        FILE *out = std::fopen(path.c_str(), "ab");
        if (out && std::fseek(out, 0, SEEK_END) == 0 && size_t(std::ftell(out)) + data.size() > limit - 16384) {
            std::fclose(out);
            out = move("live.log", "older.log") ? std::fopen(path.c_str(), "ab") : nullptr;
        }
        if (!out) return false;
        bool ok = std::fwrite(data.data(), 1, data.size(), out) == data.size();
        return std::fclose(out) == 0 && ok;
    }
public:
    void record(const char *line) {
        using namespace std::chrono;
        auto now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        std::lock_guard<std::mutex> lock(queueLock);
        if (pending.size() >= 256 * 1024) { ++dropped; return; }
        pending += std::to_string(now);
        pending += ' ';
        pending.append(line, std::strcspn(line, "\r\n"));
        pending += '\n';
    }
    bool start(const std::string &prefix) {
        std::lock_guard<std::mutex> guard(diskLock);
        if (ready) return false;
        base = prefix;
        ready = true;
        return true;
    }
    bool command(const std::string &op) {
        std::lock_guard<std::mutex> guard(diskLock);
        if (!ready) return false;
        if (op == "clear") {
            {
                std::lock_guard<std::mutex> lock(queueLock);
                pending.clear();
                dropped = 0;
            }
            bool ok = true;
            for (auto name : {"live.log", "older.log", "incident.log", "incident-old.log"})
                ok = removeFile(base + name) && ok;
            return ok;
        }
        if (op == "flush") return flushLocked();
        if (op.compare(0, 6, "stack ") == 0) {
            FILE *out = std::fopen((base + "incident.log").c_str(), "r+b");
            if (!out) return false;
            bool ok = std::fseek(out, 0, SEEK_END) == 0 && size_t(std::ftell(out)) + op.size() + 1 <= limit &&
                      std::fprintf(out, "%s\n", op.c_str()) > 0;
            return std::fclose(out) == 0 && ok;
        }
        if (op == "trace-on" || op == "trace-off" || op == "session") {
            record(op == "session" ? "Phigros 4.2.0 SESSION" : op.c_str());
            return flushLocked();
        }
        if (op != "FRAME_STUCK" && op != "APP_FREEZE" && op != "APP_CRASH") return false;
        record(op.c_str());
        return flushLocked() && move("older.log", "incident-old.log", true) && move("live.log", "incident.log");
    }
};
