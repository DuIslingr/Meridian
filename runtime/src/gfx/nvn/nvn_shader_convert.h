// SPDX-License-Identifier: GPL-3.0-or-later
// Shaders the shader cache has no translation for, translated while the game runs. A game can put shaders together itself, so they are
// in no archive of the dump and cannot be translated ahead. The translator is a program of its own (tools/spirv_harness, `--serve`);
// it is started with the first shader that is missing, answers in about a millisecond, and ends when the game does.
#pragma once
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace nxrt::nvn::be {

struct ConvertedShader {
    bool ok = false;     // spv holds the translation
    std::string spv;     // SPIR-V, whole words
    std::string row;     // the shader's line for results.tsv, without the line end
    std::string error;   // why not (ok == false)
    std::string notes;   // what the translator left out or found odd (ok == true); such a shader may draw wrong
    bool late = false;   // no answer in time; it still goes to on_result when it comes
};

class ShaderConverter {
public:
    // `on_result` runs on the reader thread for every translation that worked, before convert() returns with it, and also when the
    // answer comes after convert() gave up waiting: the next run then has it.
    ShaderConverter(std::string program, std::function<void(const std::string& hash, const ConvertedShader&)> on_result);
    ~ShaderConverter();
    ShaderConverter(const ShaderConverter&) = delete;
    ShaderConverter& operator=(const ShaderConverter&) = delete;

    // Any thread; waits for the answer, `timeout_ms` at most. `hash`: 16 hex digits. Threads that ask for the same shader share one
    // request. A translator that dies is started again, three times in all.
    ConvertedShader convert(const std::string& hash, const uint8_t* code, uint32_t code_size, const uint8_t* control, uint32_t control_size,
                            int timeout_ms);

    // The program [nvn] shader_converter names, or the one beside the executable or in the install; "" = none, or switched off.
    static std::string find_program();

private:
    struct Request {
        std::string hash;
        int start = 0;                   // which start of the translator it went to
        bool done = false;
        ConvertedShader result;
    };
    bool start_locked();                 // lock_ held
    void stop_locked(std::unique_lock<std::mutex>& lk);   // lock_ held; let go while it waits
    void read_answers(int fd, int start);
    const std::string program_;
    const std::function<void(const std::string&, const ConvertedShader&)> on_result_;
    std::mutex lock_;                    // everything below; not held during socket I/O or on_result
    std::mutex send_lock_;               // one request on the socket at a time
    std::condition_variable answered_;
    std::unordered_map<uint32_t, std::shared_ptr<Request>> pending_;
    uint32_t next_id_ = 1;
    int fd_ = -1;                        // our end of the socket pair; -1 = not running
    int pid_ = -1;
    std::vector<int> ended_;             // our ends of earlier connections, shut down; closed with the converter (a sender may still hold one)
    int starts_ = 0;
    bool stopping_ = false;
    std::thread reader_;
};

}  // namespace nxrt::nvn::be
