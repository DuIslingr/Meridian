// SPDX-License-Identifier: GPL-3.0-or-later
// The client session of hwopus (command 100, Switch 2): the SDK's newer way to decode Opus. The game opens a manager over two pieces of its
// memory: transfer memory for the decoders' states, and process memory with a slot for each packet and its samples and a ring in which the
// service reports what is done. It then sends lists of tasks instead of one call for each packet.
//
// Adapted from Lichii (GPL-3.0-or-later; Copyright 2026 Eden Emulator Project), src/core/hle/service/audio/hardware_audio_codec.cpp and
// hardware_audio_codec_protocol.h: the commands, the layouts, the checks and the result codes. The decoders are kept outside the guest's
// memory, as there.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include "nxrt/kernel.h"
#include "nxrt/log.h"
#include "nxrt/memory.h"
#include "nxrt/services.h"
#include "services_internal.h"

#if __has_include(<opus/opus.h>)
#include <opus/opus.h>
#include <opus/opus_multistream.h>
#define NXRT_HAVE_LIBOPUS 1
#else
#define NXRT_HAVE_LIBOPUS 0
#endif

namespace nxrt::services {
namespace {

using ipc::Request;
using ipc::Response;
using ipc::Service;

constexpr const char* kTag = "hwopus";
constexpr uint32_t kOperationFailed = res(153, 2), kOutOfSessions = res(153, 5), kCountReached = res(153, 8), kBadAddress = res(153, 42),
                   kNotSupported = res(153, 513), kBadArgument = res(153, 900), kBadHandle = res(153, 1536), kBadRevision = res(153, 1537);
constexpr uint32_t kOpusBadArg = res(111, 2), kTooSmall = res(111, 3), kOpusInternal = res(111, 4), kOpusUnimplemented = res(111, 5),
                   kOpusBadState = res(111, 6), kOpusAlloc = res(111, 7), kInputTooSmall = res(111, 8), kOpusBadPacket = res(111, 17),
                   kBadRate = res(111, 1001), kBadChannels = res(111, 1002);

struct Layout {
    uint32_t version;
    uint32_t manager_size, manager_offset;
    uint32_t instances_size, instances_offset;
    uint32_t transfer_queue_size, transfer_queue_offset, transfer_size;
    uint32_t io_size, io_offset, completion_size, completion_offset, process_size;
    uint32_t instance_stride, instance_count, input_stride, output_stride, io_count;
    uint32_t reserved[6];
};
static_assert(sizeof(Layout) == 0x60);
struct Task {
    uint16_t tag, instance, io, sequence;
    uint32_t input_bytes;
    uint8_t reset, notify;
    uint16_t reserved;
};
static_assert(sizeof(Task) == 0x10);
struct Completion {
    uint16_t tag, instance, io, sequence;
    int64_t duration_ns;
    uint32_t output_bytes, result;
    uint8_t reserved[40];
};
static_assert(sizeof(Completion) == 0x40);
constexpr uint64_t kRingEntries = 0x80, kRingConsumer = 0x44, kRingProducer = 4;
constexpr uint32_t kMaxTasks = 65536;

uint64_t align(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
bool inside(uint64_t total, uint64_t off, uint64_t size) { return off <= total && size <= total - off; }
bool overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn) { return a <= b ? b - a < an : a - b < bn; }

struct Config {
    uint32_t kind = 0, rate = 0, channels = 0, streams = 0, coupled = 0, frame_samples = 0;
    uint8_t mapping[255] = {};
};

// The 0x120 bytes of parameters: u64 kind (1 Opus, 2 several streams), s32 rate, s32 channels, s64 frame length in ns, s32 streams, s32 stereo
// streams, the channel map.
uint32_t parse(const ipc::Buffer& b, Config& c) {
    if (!b.addr || b.size != 0x120) return kBadArgument;
    const uint8_t* p = buf_ptr(b);
    uint64_t kind;
    int32_t rate, channels, streams, coupled;
    int64_t ns;
    std::memcpy(&kind, p, 8);
    std::memcpy(&rate, p + 8, 4);
    std::memcpy(&channels, p + 12, 4);
    std::memcpy(&ns, p + 16, 8);
    std::memcpy(&streams, p + 24, 4);
    std::memcpy(&coupled, p + 28, 4);
    if (!kind) return kNotSupported;
    if (kind > 2) return kBadArgument;
    if (rate != 8000 && rate != 12000 && rate != 16000 && rate != 24000 && rate != 48000) return kBadRate;
    if (channels <= 0 || channels > (kind == 1 ? 2 : 255)) return kBadChannels;
    const int64_t us = ns / 1000;
    if (us != 2500 && us != 5000 && us != 10000 && us != 20000) return kBadArgument;
    c = {};
    c.kind = static_cast<uint32_t>(kind);
    c.rate = static_cast<uint32_t>(rate);
    c.channels = static_cast<uint32_t>(channels);
    c.frame_samples = static_cast<uint32_t>((uint64_t{c.rate} * static_cast<uint64_t>(ns) + 999999999) / 1000000000);
    if (kind == 2) {
        if (streams <= 0 || streams > 255 || coupled < 0 || coupled > streams || streams + coupled > channels) return kBadArgument;
        c.streams = static_cast<uint32_t>(streams);
        c.coupled = static_cast<uint32_t>(coupled);
        std::memcpy(c.mapping, p + 0x20, sizeof c.mapping);
        for (int32_t i = 0; i < channels; i++)
            if (c.mapping[i] != 255 && c.mapping[i] >= streams + coupled) return kBadArgument;
    }
    return 0;
}

// What a decoder takes of the game's transfer memory. Nothing is put there; the state sizes are those of the older commands (opus_work_size).
uint32_t instance_bytes(const Config& c) {
    const uint32_t state = c.kind == 2 ? 0x4564u * (c.streams - c.coupled) + 0x6774u * c.coupled + 0xB920u : c.channels == 2 ? 0xBF74u : 0x9564u;
    return static_cast<uint32_t>(0x140 + align(state, 64));
}

// 0 for a count that is refused.
uint32_t manager_bytes(uint32_t io_count) { return !io_count || io_count > kMaxTasks ? 0 : static_cast<uint32_t>(align(64 + uint64_t{io_count} * 16, 64)); }

uint32_t check_layout(const Layout& l, uint64_t transfer_size, uint64_t process, uint64_t process_size, uint64_t properties) {
    if (l.version != 1) return kBadRevision;
    if (std::any_of(std::begin(l.reserved), std::end(l.reserved), [](uint32_t v) { return v != 0; }) || !(properties & 7)) return kBadArgument;
    if (!l.instance_count || l.instance_count > 65536 || !l.instance_stride || l.instance_stride % 64 || l.input_stride < 0x600 || l.input_stride % 64 ||
        !l.output_stride || l.output_stride % 64 || !manager_bytes(l.io_count))
        return kBadArgument;
    if (!transfer_size || transfer_size % 4096 || !process_size || process_size % 4096 || process % 4096 || process_size > ~0ull - process ||
        l.transfer_size > transfer_size || l.process_size > process_size || l.transfer_size % 4096 || l.process_size % 4096)
        return kBadAddress;
    const uint64_t queue = align(0xc0 + uint64_t{l.io_count} * 0x40, 4096);
    if (l.manager_size < manager_bytes(l.io_count) || l.instances_size < uint64_t{l.instance_count} * l.instance_stride ||
        l.io_size < uint64_t{l.io_count} * (uint64_t{l.input_stride} + l.output_stride) || l.transfer_queue_size < queue || l.completion_size < queue)
        return kTooSmall;
    const struct { uint32_t off, size, to; } part[3] = {{l.manager_offset, l.manager_size, 64}, {l.instances_offset, l.instances_size, 64},
                                                        {l.transfer_queue_offset, l.transfer_queue_size, 4096}};
    for (int i = 0; i < 3; i++) {
        if (part[i].off % part[i].to || !inside(l.transfer_size, part[i].off, part[i].size)) return kBadAddress;
        for (int j = 0; j < i; j++)
            if (overlap(part[i].off, part[i].size, part[j].off, part[j].size)) return kBadAddress;
    }
    if (l.io_offset % 64 || l.completion_offset % 4096 || !inside(l.process_size, l.io_offset, l.io_size) ||
        !inside(l.process_size, l.completion_offset, l.completion_size) || overlap(l.io_offset, l.io_size, l.completion_offset, l.completion_size))
        return kBadAddress;
    return 0;
}

class Decoder {
public:
    explicit Decoder(const Config& c) : cfg(c) {}
    ~Decoder() {
#if NXRT_HAVE_LIBOPUS
        if (one_) opus_decoder_destroy(one_);
        if (many_) opus_multistream_decoder_destroy(many_);
#endif
    }
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    uint32_t open() {
#if NXRT_HAVE_LIBOPUS
        int err = OPUS_OK;
        if (cfg.kind == 1) one_ = opus_decoder_create(static_cast<opus_int32>(cfg.rate), static_cast<int>(cfg.channels), &err);
        else many_ = opus_multistream_decoder_create(static_cast<opus_int32>(cfg.rate), static_cast<int>(cfg.channels), static_cast<int>(cfg.streams),
                                                     static_cast<int>(cfg.coupled), cfg.mapping, &err);
        return code(err);
#else
        return 0;
#endif
    }

    // `packet`: a header of 8 bytes (big-endian size, final range) and the packet.
    uint32_t decode(const std::vector<uint8_t>& packet, std::vector<int16_t>& pcm, bool reset, uint32_t& samples) {
        samples = 0;
#if NXRT_HAVE_LIBOPUS
        if (reset) {
            if (const uint32_t r = code(one_ ? opus_decoder_ctl(one_, OPUS_RESET_STATE) : opus_multistream_decoder_ctl(many_, OPUS_RESET_STATE))) return r;
        }
#endif
        if (packet.size() < 8) return kInputTooSmall;
        const uint32_t size = uint32_t{packet[0]} << 24 | uint32_t{packet[1]} << 16 | uint32_t{packet[2]} << 8 | packet[3];
        if (!size) return kOpusBadPacket;
        if (size > packet.size() - 8) return kTooSmall;
        const uint32_t room = std::min<uint32_t>(cfg.frame_samples, static_cast<uint32_t>(pcm.size() / cfg.channels));
        if (!room) return kTooSmall;
#if NXRT_HAVE_LIBOPUS
        const int n = one_ ? opus_decode(one_, packet.data() + 8, static_cast<opus_int32>(size), pcm.data(), static_cast<int>(room), 0)
                           : opus_multistream_decode(many_, packet.data() + 8, static_cast<opus_int32>(size), pcm.data(), static_cast<int>(room), 0);
        if (n < 0) return code(n);
        samples = static_cast<uint32_t>(n);
#else
        std::fill(pcm.begin(), pcm.end(), int16_t{0});      // silence, as from the older commands
        samples = room;
#endif
        return 0;
    }

    const Config cfg;

private:
#if NXRT_HAVE_LIBOPUS
    static uint32_t code(int err) {
        switch (err) {
            case OPUS_BAD_ARG: return kOpusBadArg;
            case OPUS_BUFFER_TOO_SMALL: return kTooSmall;
            case OPUS_INTERNAL_ERROR: return kOpusInternal;
            case OPUS_INVALID_PACKET: return kOpusBadPacket;
            case OPUS_UNIMPLEMENTED: return kOpusUnimplemented;
            case OPUS_INVALID_STATE: return kOpusBadState;
            case OPUS_ALLOC_FAIL: return kOpusAlloc;
            default: return err < 0 ? kOpusInternal : 0;
        }
    }
    OpusDecoder* one_ = nullptr;
    OpusMSDecoder* many_ = nullptr;
#endif
};

struct Tags {
    std::mutex mu;
    std::set<uint16_t> live;
    uint16_t next = 1;
    uint16_t take() {              // 0: all in use
        std::lock_guard<std::mutex> lk(mu);
        for (int i = 0; i < 65535; i++) {
            const uint16_t t = next;
            next = next == 65535 ? 1 : static_cast<uint16_t>(next + 1);
            if (live.insert(t).second) return t;
        }
        return 0;
    }
    void give_back(uint16_t t) {
        std::lock_guard<std::mutex> lk(mu);
        live.erase(t);
    }
};
Tags& tags() {
    static Tags& t = *new Tags;
    return t;
}

struct Manager {
    std::mutex mu;
    Layout l{};
    uint64_t base = 0, ring = 0;
    uint16_t tag = 0;
    ServiceEvent done{false};
    std::vector<std::unique_ptr<Decoder>> instances;
    // A slot is busy from its task until the game has read the report of it.
    struct Slot {
        bool busy = false;
        uint16_t instance = 0;
        uint32_t report = 0;
    };
    std::vector<Slot> slots;
    uint32_t written = 0, reclaimed = 0, outstanding = 0;

    ~Manager() {
        if (tag) tags().give_back(tag);
    }
    std::atomic_ref<uint32_t> word(uint64_t at) const { return std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(static_cast<uintptr_t>(ring + at))); }
    // The memory is the game's, which may have taken it away.
    bool there() const { return mem::is_mapped(base, l.process_size); }
    uint8_t* slot_data(uint32_t io) const {
        return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(base + l.io_offset + uint64_t{io} * (uint64_t{l.input_stride} + l.output_stride)));
    }

    uint32_t reclaim() {
        if (!there()) return kBadAddress;
        const uint32_t entries = l.io_count + 1;
        const uint32_t consumer = word(kRingConsumer).load(std::memory_order_acquire);
        if (consumer >= entries || word(kRingProducer).load(std::memory_order_acquire) != written) return kBadArgument;
        const uint32_t n = (consumer + entries - reclaimed) % entries;
        if (n > outstanding) return kBadArgument;
        for (Slot& s : slots)
            if (s.busy && (s.report + entries - reclaimed) % entries < n) s.busy = false;
        reclaimed = consumer;
        outstanding -= n;
        return 0;
    }

    uint32_t check(const std::vector<Task>& tasks) const {
        if (tasks.size() > l.io_count - outstanding) return kCountReached;
        std::vector<bool> seen(l.io_count);
        for (const Task& t : tasks) {
            if (t.tag != tag || t.instance >= instances.size() || !instances[t.instance] || t.io >= l.io_count || t.input_bytes > l.input_stride ||
                t.reset > 1 || t.notify > 1 || t.reserved)
                return kBadArgument;
            if (slots[t.io].busy || seen[t.io]) return kCountReached;
            seen[t.io] = true;
        }
        return 0;
    }

    uint32_t execute(const ipc::Buffer& b) {
        std::lock_guard<std::mutex> lk(mu);
        if (const uint32_t r = reclaim()) return r;
        if (b.size % sizeof(Task) || b.size / sizeof(Task) > l.io_count || (b.size && !b.addr)) return kBadArgument;
        std::vector<Task> tasks(static_cast<size_t>(b.size / sizeof(Task)));
        if (!tasks.empty()) std::memcpy(tasks.data(), buf_ptr(b), static_cast<size_t>(b.size));
        if (const uint32_t r = check(tasks)) return r;
        std::vector<uint8_t> packet;
        std::vector<int16_t> pcm(l.output_stride / 2);
        bool notify = false;
        for (const Task& t : tasks) {
            uint8_t* const slot = slot_data(t.io);
            packet.assign(slot, slot + t.input_bytes);
            Decoder& d = *instances[t.instance];
            uint32_t samples = 0;
            const auto start = std::chrono::steady_clock::now();
            const uint32_t r = d.decode(packet, pcm, t.reset != 0, samples);
            const uint32_t bytes = r ? 0 : samples * d.cfg.channels * 2;
            if (bytes) std::memcpy(slot + l.input_stride, pcm.data(), bytes);
            Completion c{t.tag, t.instance, t.io, t.sequence, 0, bytes, r, {}};
            c.duration_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(ring + kRingEntries + uint64_t{written} * sizeof c)), &c, sizeof c);
            slots[t.io] = {true, t.instance, written};
            written = (written + 1) % (l.io_count + 1);
            outstanding++;
            word(kRingProducer).store(written, std::memory_order_release);
            notify = notify || t.notify;
        }
        if (notify) done.signal();
        return 0;
    }
};

std::shared_ptr<Service> make_manager(const std::shared_ptr<Manager>& m) {
    return make_iface("nn::codec::IHardwareAudioCodecManagerSession", [m](Service& s) {
        s.add_cmd(0, "InitializeInstance", [m](Request& req, Response&) -> uint32_t {
            const uint32_t id = req.arg<uint32_t>(0);
            std::lock_guard<std::mutex> lk(m->mu);
            if (id >= m->instances.size() || m->instances[id]) return kBadArgument;
            Config c;
            if (const uint32_t r = parse(req.in_buf(0), c)) return r;
            if (align(uint64_t{c.frame_samples} * c.channels * 2, 64) > m->l.output_stride || instance_bytes(c) > m->l.instance_stride) return kTooSmall;
            auto d = std::make_unique<Decoder>(c);
            if (const uint32_t r = d->open()) return r;
            m->instances[id] = std::move(d);
            return 0;
        });
        s.add_cmd(1, "FinalizeInstance", [m](Request& req, Response&) -> uint32_t {
            const uint32_t id = req.arg<uint32_t>(0);
            std::lock_guard<std::mutex> lk(m->mu);
            if (const uint32_t r = m->reclaim()) return r;
            if (id >= m->instances.size() || !m->instances[id]) return kBadArgument;
            for (const Manager::Slot& slot : m->slots)
                if (slot.busy && slot.instance == id) return kCountReached;
            m->instances[id].reset();
            return 0;
        });
        s.add_cmd(10, "Execute", [m](Request& req, Response&) -> uint32_t { return m->execute(req.in_buf(0)); });
    });
}

}  // namespace

std::shared_ptr<ipc::Service> make_hwopus_client_session() {
    return make_iface("nn::codec::IClientSession", [](Service& s) {
        // 2, 3 and 11 are 0, 1 and 10 with a version, which the SDK sets to 1
        const ipc::Handler instance = [](Request& req, Response& rsp) -> uint32_t {
            Config c;
            if (const uint32_t r = parse(req.in_buf(0), c)) return r;
            rsp.push<uint32_t>(instance_bytes(c));
            return 0;
        };
        s.add_cmd(0, "GetInstanceSize", instance);
        s.add_cmd(2, "GetInstanceSizeEx", instance);
        const ipc::Handler manager = [](Request& req, Response& rsp) -> uint32_t {
            const uint32_t n = manager_bytes(req.arg<uint32_t>(0));
            if (!n) return kBadArgument;
            rsp.push<uint32_t>(n);
            return 0;
        };
        s.add_cmd(1, "GetManagerSize", manager);
        s.add_cmd(3, "GetManagerSizeEx", manager);
        const ipc::Handler open = [](Request& req, Response& rsp) -> uint32_t {
            const size_t at = req.cmd == 11 ? 0x68 : 0x60;
            if (req.in_size < at + 0x20) return kBadArgument;
            const Layout l = req.arg<Layout>(0);
            const uint64_t transfer_size = req.arg<uint64_t>(at), process = req.arg<uint64_t>(at + 8), process_size = req.arg<uint64_t>(at + 16),
                           properties = req.arg<uint64_t>(at + 24);
            const auto transfer = req.in_copy.empty() ? nullptr : kernel::handle_as<kernel::KTransferMemory>(req.in_copy[0]);
            if (!transfer) return kBadHandle;
            if (const uint32_t r = check_layout(l, transfer_size, process, process_size, properties)) return r;
            if (transfer_size > transfer->size || !mem::is_mapped(process, process_size) || overlap(transfer->addr, transfer->size, process, process_size))
                return kBadAddress;
            auto m = std::make_shared<Manager>();
            m->l = l;
            m->base = process;
            m->ring = process + l.completion_offset;
            if (m->word(kRingConsumer).load(std::memory_order_acquire) != 0) return kBadArgument;
            m->tag = tags().take();
            if (!m->tag) return kOutOfSessions;
            m->instances.resize(l.instance_count);
            m->slots.resize(l.io_count);
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(m->ring)), 0, 64);              // the service's side of the ring
            std::memset(reinterpret_cast<void*>(static_cast<uintptr_t>(m->ring + kRingEntries)), 0, (uint64_t{l.io_count} + 1) * sizeof(Completion));
            const uint32_t event = m->done.new_handle();
            if (!event) return kOperationFailed;
            NXLOG_I(kTag, "decoder session %u: %u decoders, %u slots%s", m->tag, l.instance_count, l.io_count, NXRT_HAVE_LIBOPUS ? "" : " [silence]");
            rsp.push<uint32_t>(m->tag);
            rsp.out_copy.push_back(event);
            rsp.push_object(make_manager(m));
            return 0;
        };
        s.add_cmd(10, "OpenManager", open);
        s.add_cmd(11, "OpenManagerEx", open);
    });
}

}  // namespace nxrt::services
