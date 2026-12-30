// SPDX-License-Identifier: GPL-3.0-or-later
// See nvn_shader_convert.h. The protocol is described in the translator's Serve.cs.
#include "nvn_shader_convert.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <optional>
#include <vector>

#include <nxrt/config.h>
#include <nxrt/log.h>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace nxrt::nvn::be {
namespace {
constexpr int kMaxStarts = 3;
constexpr uint32_t kMaxAnswer = 64u << 20;
constexpr char kHex[] = "0123456789abcdef";

uint32_t get32(const char* p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
void put32(std::string& s, uint32_t v) { s.append(reinterpret_cast<const char*>(&v), 4); }
}  // namespace

ShaderConverter::ShaderConverter(std::string program, std::function<void(const std::string&, const ConvertedShader&)> on_result)
    : program_(std::move(program)), on_result_(std::move(on_result)) {}

#ifdef _WIN32
// Windows: not ported (posix_spawn and a socket pair here).
std::string ShaderConverter::find_program() { return {}; }
ShaderConverter::~ShaderConverter() = default;
bool ShaderConverter::start_locked() { return false; }
void ShaderConverter::stop_locked(std::unique_lock<std::mutex>&) {}
void ShaderConverter::read_answers(int, int) {}
ConvertedShader ShaderConverter::convert(const std::string&, const uint8_t*, uint32_t, const uint8_t*, uint32_t, int) {
    ConvertedShader r;
    r.error = "no shader converter on this system";
    return r;
}
#else

std::string ShaderConverter::find_program() {
    const std::string configured = nxrt::config_get_str("nvn", "shader_converter", "auto");
    if (configured.empty() || configured == "off" || configured == "0") return {};
    if (configured != "auto") {
        if (::access(configured.c_str(), X_OK) == 0) return configured;
        NXLOG_W("nvn", "[nvn] shader_converter: %s is not a program that can be started", configured.c_str());
        return {};
    }
    std::vector<std::filesystem::path> places;
    std::error_code ec;
    if (const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec); !ec) {
        places.push_back(exe.parent_path() / "spirv_harness");
        places.push_back(exe.parent_path() / "../../tools/shader-converter/bin/spirv_harness");   // <install>/build/boot/xc3_boot
    }
    for (const auto& p : places)
        if (std::filesystem::is_regular_file(p, ec) && ::access(p.c_str(), X_OK) == 0) return std::filesystem::absolute(p, ec).lexically_normal().string();
    return {};
}

namespace {
bool send_all(int fd, const std::string& data) {
    for (size_t at = 0; at < data.size();) {
        const ssize_t n = ::send(fd, data.data() + at, data.size() - at, MSG_NOSIGNAL);   // no SIGPIPE when the translator is gone
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += static_cast<size_t>(n);
    }
    return true;
}

bool recv_all(int fd, char* out, size_t size) {
    for (size_t at = 0; at < size;) {
        const ssize_t n = ::recv(fd, out + at, size - at, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        at += static_cast<size_t>(n);
    }
    return true;
}
}  // namespace

bool ShaderConverter::start_locked() {
    if (starts_ >= kMaxStarts) return false;
    ++starts_;
    int sv[2];
    if (::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) {
        NXLOG_W("nvn", "shader converter: no socket pair (%s)", std::strerror(errno));
        return false;
    }
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 0);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 1);
#if defined(__GLIBC__) && __GLIBC_PREREQ(2, 34)
    posix_spawn_file_actions_addclosefrom_np(&fa, 3);   // none of the game's files and devices
#endif
    // the runtime's own signal handling (write watch, guest threads) is not the child's
    sigset_t none, all;
    sigemptyset(&none);
    sigfillset(&all);
    sigdelset(&all, SIGKILL);
    sigdelset(&all, SIGSTOP);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &all);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    // An environment without what the game was started with for itself (overlays, profilers), and one garbage collector heap, not one per core.
    std::vector<std::string> keep = {"DOTNET_gcServer=0"};
    for (char** e = environ; e && *e; ++e)
        for (const char* name : {"PATH=", "HOME=", "LANG=", "TMPDIR="})
            if (std::strncmp(*e, name, std::strlen(name)) == 0) keep.emplace_back(*e);
    std::vector<char*> env;
    for (std::string& s : keep) env.push_back(s.data());
    env.push_back(nullptr);
    std::string prog = program_, arg = "--serve";
    char* argv[] = {prog.data(), arg.data(), nullptr};
    pid_t pid = -1;
    const int rc = posix_spawn(&pid, prog.c_str(), &fa, &at, argv, env.data());
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    ::close(sv[1]);
    if (rc != 0) {
        ::close(sv[0]);
        NXLOG_W("nvn", "shader converter: %s does not start (%s)", program_.c_str(), std::strerror(rc));
        return false;
    }
    // One that hangs and reads nothing: the send fails (after twice this: the first one ends with what the socket took), and it is ended like
    // one that died.
    const timeval send_limit{2, 0};
    ::setsockopt(sv[0], SOL_SOCKET, SO_SNDTIMEO, &send_limit, sizeof send_limit);
    fd_ = sv[0];
    pid_ = pid;
    reader_ = std::thread([this, fd = fd_, start = starts_] { read_answers(fd, start); });
    NXLOG_I("nvn", "shader converter: started %s (process %d)", program_.c_str(), static_cast<int>(pid));
    return true;
}

// The translator is gone, or is to go: joins the reader, fails what is still pending.
void ShaderConverter::stop_locked(std::unique_lock<std::mutex>& lk) {
    if (fd_ < 0) return;
    const int fd = fd_, pid = pid_;
    fd_ = pid_ = -1;
    std::thread reader = std::move(reader_);
    ::shutdown(fd, SHUT_RDWR);   // its end of input: it leaves by itself
    lk.unlock();
    if (reader.joinable()) reader.join();
    int status = 0;
    bool gone = false;
    for (int i = 0; i < 100 && !gone; ++i) {
        gone = ::waitpid(pid, &status, WNOHANG) != 0;
        if (!gone) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (!gone) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, &status, 0);
    }
    lk.lock();
    ended_.push_back(fd);
}

void ShaderConverter::read_answers(int fd, int start) {
    for (;;) {
        char head[20];
        if (!recv_all(fd, head, sizeof head)) break;
        const uint32_t id = get32(head + 4), ok = get32(head + 8), spv = get32(head + 12), row = get32(head + 16);
        if (std::memcmp(head, "XSCA", 4) != 0 || spv > kMaxAnswer || row > kMaxAnswer) {
            NXLOG_W("nvn", "shader converter: an answer that is not one; stopped");
            break;
        }
        ConvertedShader r;
        r.spv.resize(spv);
        r.row.resize(row);
        if (!recv_all(fd, r.spv.data(), spv) || !recv_all(fd, r.row.data(), row)) break;
        r.ok = ok == 1 && spv >= 20 && spv % 4 == 0 && get32(r.spv.data()) == 0x07230203;
        // Column n of the row, counted from 0.
        const auto column = [&](int n) -> std::optional<std::string> {
            size_t at = 0;
            for (int col = 0; col < n && at != std::string::npos; ++col) at = r.row.find('\t', at + (col ? 1 : 0));
            if (at == std::string::npos) return std::nullopt;
            return r.row.substr(at + 1, r.row.find('\t', at + 1) - at - 1).substr(0, 300);
        };
        if (r.ok) r.notes = column(8).value_or("");
        else r.error = column(9).value_or("the converter gave no SPIR-V");
        std::shared_ptr<Request> req;
        {
            std::lock_guard<std::mutex> lk(lock_);
            if (auto it = pending_.find(id); it != pending_.end()) req = it->second;
        }
        if (!req) continue;
        if (!r.notes.empty()) {
            static std::atomic<int> said{0};
            if (const int n = said++; n < 60)
                NXLOG_W("nvn", "shader %s may draw wrong: %s%s", req->hash.c_str(), r.notes.c_str(), n == 59 ? " (later ones are not listed)" : "");
        }
        if (r.ok && on_result_) on_result_(req->hash, r);
        {
            std::lock_guard<std::mutex> lk(lock_);
            req->result = std::move(r);
            req->done = true;
            pending_.erase(id);
        }
        answered_.notify_all();
    }
    // The connection is over: nobody else answers these. Requests of a later start (stop_locked lets the lock go) are not its own.
    std::lock_guard<std::mutex> lk(lock_);
    for (auto it = pending_.begin(); it != pending_.end();) {
        Request& req = *it->second;
        if (req.start != start) { ++it; continue; }
        req.result.error = "the converter ended before it answered";
        req.done = true;
        it = pending_.erase(it);
    }
    ::shutdown(fd, SHUT_RDWR);
    answered_.notify_all();
}

ConvertedShader ShaderConverter::convert(const std::string& hash, const uint8_t* code, uint32_t code_size, const uint8_t* control,
                                         uint32_t control_size, int timeout_ms) {
    ConvertedShader fail;
    if (hash.size() != 16 || hash.find_first_not_of(kHex) != std::string::npos || !code_size || !control_size) {
        fail.error = "not a shader";
        return fail;
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    // Copied here: the code is the game's memory, which a system call must not be given (a watched page would fail it, not fault).
    std::string message = "XSCQ";
    message.reserve(32 + code_size + control_size);
    put32(message, 0);
    message += hash;
    put32(message, code_size);
    put32(message, control_size);
    message.append(reinterpret_cast<const char*>(code), code_size);
    message.append(reinterpret_cast<const char*>(control), control_size);

    std::unique_lock<std::mutex> lk(lock_);
    for (;;) {
        std::shared_ptr<Request> req;
        for (auto& [id, r] : pending_)
            if (r->hash == hash) req = r;
        if (!req) {
            if (stopping_ || (fd_ < 0 && !start_locked())) {
                fail.error = "the shader converter does not run";
                return fail;
            }
            const uint32_t id = next_id_++;
            std::memcpy(message.data() + 4, &id, 4);
            req = std::make_shared<Request>();
            req->hash = hash;
            req->start = starts_;
            pending_.emplace(id, req);
            const int fd = fd_;
            lk.unlock();
            bool sent;
            {
                std::lock_guard<std::mutex> s(send_lock_);
                sent = send_all(fd, message);
            }
            lk.lock();
            if (!sent && !req->done) {   // the reader sees the same end and fails the others
                pending_.erase(id);
                req->result.error = "the converter ended before it answered";
                req->done = true;
                answered_.notify_all();
            }
        }
        if (!answered_.wait_until(lk, until, [&] { return req->done; })) {
            fail.error = "no answer in " + std::to_string(timeout_ms) + " ms";   // still pending: on_result keeps it when it comes
            fail.late = true;
            return fail;
        }
        if (req->result.error != "the converter ended before it answered") return req->result;
        // It died, perhaps of this shader, perhaps of another: once more with a new one, as long as there are starts left.
        // Another thread may have started the new one already.
        if (fd_ >= 0 && starts_ == req->start) {
            NXLOG_W("nvn", "shader converter: ended while it had work (start %d of %d)", starts_, kMaxStarts);
            stop_locked(lk);
        }
        if (std::chrono::steady_clock::now() >= until) return req->result;
    }
}

ShaderConverter::~ShaderConverter() {
    std::unique_lock<std::mutex> lk(lock_);
    stopping_ = true;
    stop_locked(lk);
    for (int fd : ended_) ::close(fd);
}
#endif

}  // namespace nxrt::nvn::be
