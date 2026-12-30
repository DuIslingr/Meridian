// SPDX-License-Identifier: GPL-3.0-or-later
// Sockets of bsd:u inside the program: UDP and TCP over 127.0.0.1, for engines that talk to themselves (a pair of sockets to wake a thread
// that sits in poll, a local server). All of it is in memory: no socket of the PC is opened, and any other address answers "network down" as
// before. Numbers of errors are Linux's and those of options and flags FreeBSD's, which is how the console's service has them (Switchbrew).
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "nxrt/log.h"
#include "nxrt/services.h"
#include "services_internal.h"

namespace nxrt::services {
namespace {

using ipc::Request;
using ipc::Response;
using Clock = std::chrono::steady_clock;
using Lock = std::unique_lock<std::mutex>;

enum Err : int {
    kNone = 0, kBadFd = 9, kAgain = 11, kInvalid = 22, kTooManyFiles = 24, kPipe = 32, kDomain = 33, kNeedDest = 89, kTooLong = 90, kNoOption = 92,
    kNoProtocol = 93, kNotSupported = 95, kNoFamily = 97, kInUse = 98, kNoAddress = 99, kNetDown = 100, kReset = 104, kConnected = 106,
    kNotConnected = 107, kRefused = 111,
};
constexpr int kStream = 1, kDatagram = 2, kRaw = 3;
constexpr uint32_t kTypeNonblock = 0x20000000, kTypeCloexec = 0x10000000;
constexpr int kPeek = 2, kWaitAll = 0x40, kDontWait = 0x80;
constexpr int kNonblock = 0x800;                      // of Fcntl
constexpr int kSolSocket = 0xFFFF, kSndTimeo = 0x1005, kRcvTimeo = 0x1006, kSoError = 0x1007, kSoType = 0x1008, kSoAccepting = 2, kSoReuse = 4,
              kSoReusePort = 0x200, kSoSndBuf = 0x1001, kSoRcvBuf = 0x1002;
constexpr int16_t kPollIn = 1, kPollOut = 4, kPollHup = 0x10, kPollBad = 0x20, kPollInNormal = 0x40;
constexpr size_t kStreamRoom = 256 * 1024, kDatagramRoom = 512 * 1024, kDatagramMax = 65507;
constexpr int kFirstFd = 3, kMaxFds = 1024;           // an fd_set has 1024
constexpr uint32_t kLocalhost = 0x7F000001;

struct Address {
    uint32_t ip = 0;
    uint16_t port = 0;
};
bool local_ip(uint32_t ip) { return ip == 0 || ip >> 24 == 127; }

struct Socket {
    int type = kStream;
    int fds = 0;                                       // descriptors that name it
    bool nonblock = false, listening = false, bound = false, connected = false, no_read = false, no_write = false, closed = false;
    int error = 0;                                     // SO_ERROR
    Address local, remote;
    int64_t rcv_timeout_us = 0, snd_timeout_us = 0;    // 0: none
    std::map<std::pair<int, int>, std::vector<uint8_t>> options;
    // stream
    std::weak_ptr<Socket> peer;
    std::vector<uint8_t> in;
    size_t in_at = 0;
    size_t backlog = 0;
    std::deque<std::shared_ptr<Socket>> waiting;       // connections nobody accepted yet
    // datagrams
    struct Datagram {
        Address from;
        std::vector<uint8_t> data;
    };
    std::deque<Datagram> datagrams;
    size_t datagram_bytes = 0;

    size_t held() const { return in.size() - in_at; }
    // the other end sends nothing any more
    bool ended() const {
        const auto p = peer.lock();
        return !p || p->closed || p->no_write;
    }
    bool readable() const {
        if (type == kDatagram) return !datagrams.empty() || no_read;
        if (listening) return !waiting.empty();
        return held() || no_read || (connected && ended());
    }
    bool writable() const {
        if (type == kDatagram) return true;
        if (!connected) return false;
        const auto p = peer.lock();
        return !p || p->closed || no_write || p->held() < kStreamRoom;
    }
};
using SocketRef = std::shared_ptr<Socket>;

struct Net {
    std::mutex mu;
    std::condition_variable changed;
    std::map<int, SocketRef> fds;
    uint16_t next_port = 49152;
    int clients = 0;

    SocketRef find(int fd) const {
        const auto it = fds.find(fd);
        return it == fds.end() ? nullptr : it->second;
    }
    int add(const SocketRef& s) {                      // -1: all in use
        for (int fd = kFirstFd; fd < kMaxFds; ++fd)
            if (!fds.count(fd)) {
                fds[fd] = s;
                s->fds++;
                return fd;
            }
        return -1;
    }
    static bool reuses(const Socket& s) {
        for (int name : {kSoReuse, kSoReusePort}) {
            const auto it = s.options.find({kSolSocket, name});
            if (it != s.options.end() && std::any_of(it->second.begin(), it->second.end(), [](uint8_t b) { return b != 0; })) return true;
        }
        return false;
    }
    bool port_taken(const Socket& s, uint32_t ip, uint16_t port) const {      // 127.0.0.1 and 127.0.0.2 have their own ports; 0 is all of them
        for (const auto& [fd, o] : fds)
            if (o.get() != &s && o->bound && o->type == s.type && o->local.port == port && (!ip || !o->local.ip || o->local.ip == ip) && !(reuses(*o) && reuses(s) && !o->listening)) return true;
        return false;
    }
    int bind(Socket& s, Address a) {
        if (s.bound) return kInvalid;
        if (!local_ip(a.ip)) return kNoAddress;
        if (!a.port) {
            for (int i = 0; i < 16384 && !a.port; ++i) {
                const uint16_t p = next_port;
                next_port = next_port == 65535 ? 49152 : static_cast<uint16_t>(next_port + 1);
                if (!port_taken(s, a.ip, p)) a.port = p;
            }
            if (!a.port) return kInUse;
        } else if (port_taken(s, a.ip, a.port)) {
            return kInUse;
        }
        s.local = a;
        s.bound = true;
        return kNone;
    }
    void shut(Socket& s) {
        s.closed = true;
        for (const SocketRef& w : s.waiting) w->closed = true;
        s.waiting.clear();
    }
    int close(int fd) {
        const auto it = fds.find(fd);
        if (it == fds.end()) return kBadFd;
        const SocketRef s = it->second;
        fds.erase(it);
        if (--s->fds == 0) shut(*s);
        changed.notify_all();
        return kNone;
    }
    void close_all() {
        for (const auto& [fd, s] : fds) shut(*s);
        fds.clear();
        changed.notify_all();
    }
    // Waits until `ready`; false after `us` microseconds (0: never gives up).
    template <class F>
    bool wait(Lock& lk, int64_t us, F ready) {
        if (us <= 0) {
            changed.wait(lk, ready);
            return true;
        }
        return changed.wait_for(lk, std::chrono::microseconds(us), ready);
    }
};
Net& net() {
    static Net& n = *new Net;                          // guest threads may still wait in it when the program ends
    return n;
}

bool read_address(const ipc::Buffer& b, Address& a) {
    uint8_t raw[8] = {};
    if (!b.addr || b.size < sizeof raw) return false;
    buf_read(b, raw, sizeof raw);
    a.port = static_cast<uint16_t>(raw[2] << 8 | raw[3]);
    a.ip = uint32_t{raw[4]} << 24 | uint32_t{raw[5]} << 16 | uint32_t{raw[6]} << 8 | raw[7];
    return raw[1] == 2;
}
uint32_t write_address(const ipc::Buffer& b, const Address& a) {
    const uint8_t raw[16] = {16, 2, uint8_t(a.port >> 8), uint8_t(a.port), uint8_t(a.ip >> 24), uint8_t(a.ip >> 16), uint8_t(a.ip >> 8), uint8_t(a.ip)};
    return b.addr ? static_cast<uint32_t>(buf_write(b, raw, std::min<uint64_t>(sizeof raw, b.size))) : 0;
}

// What a command says: the value, or -1 with the error.
struct Answer {
    int32_t value = 0;
    int error = 0;
    Answer(int32_t v) : value(v) {}
    static Answer fail(int e) {
        Answer a(-1);
        a.error = e;
        return a;
    }
    static Answer of(int e) { return e ? fail(e) : Answer(0); }
};
uint32_t say(Response& rsp, const Answer& a) {
    rsp.push<int32_t>(a.value);
    rsp.push<uint32_t>(static_cast<uint32_t>(a.error));
    return 0;
}

Answer open_socket(int domain, uint32_t type, int protocol) {
    const int kind = static_cast<int>(type & ~(kTypeNonblock | kTypeCloexec));
    if (domain != 2) return Answer::fail(kNoFamily);
    if (kind == kRaw) return Answer::fail(kInvalid);   // for bsd:s alone
    if (kind != kStream && kind != kDatagram) return Answer::fail(kNoProtocol);
    if (protocol && protocol != (kind == kStream ? 6 : 17)) return Answer::fail(kNoProtocol);
    Net& n = net();
    Lock lk(n.mu);
    auto s = std::make_shared<Socket>();
    s->type = kind;
    s->nonblock = (type & kTypeNonblock) != 0;
    const int fd = n.add(s);
    return fd < 0 ? Answer::fail(kTooManyFiles) : Answer(fd);
}

Answer connect(int fd, const ipc::Buffer& to) {
    Address a;
    const bool good = read_address(to, a);
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    if (s->type == kDatagram && to.addr && to.size >= 2 && buf_ptr(to)[1] == 0) {      // family 0 undoes it
        s->connected = false;
        return 0;
    }
    if (!good) return Answer::fail(kInvalid);
    if (s->listening) return Answer::fail(kNotSupported);
    if (s->type == kStream && s->connected) return Answer::fail(kConnected);
    if (!local_ip(a.ip)) return Answer::fail(kNetDown);
    if (!a.port) return Answer::fail(kNoAddress);
    if (!a.ip) a.ip = kLocalhost;
    SocketRef server;
    if (s->type == kStream) {
        for (const auto& [id, o] : n.fds)
            if (o->listening && o->local.port == a.port && (!o->local.ip || o->local.ip == a.ip)) server = o;
        if (!server || server->waiting.size() >= server->backlog) return Answer::fail(kRefused);
    }
    if (!s->bound)
        if (const int e = n.bind(*s, {kLocalhost, 0})) return Answer::fail(e);
    if (!s->local.ip) s->local.ip = kLocalhost;
    s->remote = a;
    s->connected = true;
    if (server) {
        auto other = std::make_shared<Socket>();
        other->connected = true;
        other->local = a;
        other->remote = s->local;
        other->peer = s;
        other->options = server->options;
        other->rcv_timeout_us = server->rcv_timeout_us;
        other->snd_timeout_us = server->snd_timeout_us;
        s->peer = other;
        server->waiting.push_back(std::move(other));
        n.changed.notify_all();
    }
    return 0;
}

Answer accept(int fd, const ipc::Buffer& from, uint32_t& from_size) {
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    if (s->type != kStream) return Answer::fail(kNotSupported);
    if (!s->listening) return Answer::fail(kInvalid);
    if (s->waiting.empty() && s->nonblock) return Answer::fail(kAgain);
    if (!n.wait(lk, s->rcv_timeout_us, [&] { return !s->waiting.empty() || s->closed || s->no_read; })) return Answer::fail(kAgain);
    if (s->waiting.empty()) return Answer::fail(s->closed ? kBadFd : kInvalid);
    const SocketRef c = s->waiting.front();
    const int id = n.add(c);
    if (id < 0) return Answer::fail(kTooManyFiles);
    s->waiting.pop_front();
    from_size = write_address(from, c->remote);
    return id;
}

Answer receive(int fd, const ipc::Buffer& out, int flags, const ipc::Buffer& from, uint32_t& from_size) {
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    const bool wait = !s->nonblock && !(flags & kDontWait);
    const auto until_readable = [&]() -> int {
        if (s->readable()) return kNone;
        if (!wait || !n.wait(lk, s->rcv_timeout_us, [&] { return s->readable() || s->closed; })) return kAgain;
        return s->closed ? kBadFd : kNone;
    };
    if (s->type == kDatagram) {
        if (const int e = until_readable()) return Answer::fail(e);
        if (s->datagrams.empty()) return 0;            // shut down
        const Socket::Datagram& d = s->datagrams.front();
        const uint64_t size = std::min<uint64_t>(d.data.size(), out.addr ? out.size : 0);
        buf_write(out, d.data.data(), size);           // the rest of a longer one is lost
        from_size = write_address(from, d.from);
        if (!(flags & kPeek)) {
            s->datagram_bytes -= d.data.size();
            s->datagrams.pop_front();
        }
        return static_cast<int32_t>(size);
    }
    if (!s->connected) return Answer::fail(kNotConnected);
    const uint64_t room = out.addr ? out.size : 0;
    uint64_t done = 0;
    while (done < room) {
        if (const int e = until_readable()) return done ? Answer(static_cast<int32_t>(done)) : Answer::fail(e);
        const size_t size = static_cast<size_t>(std::min<uint64_t>(s->held(), room - done));
        if (!size) break;                              // the other end is done
        buf_write({out.addr + done, room - done}, s->in.data() + s->in_at, size);
        done += size;
        if (flags & kPeek) break;
        s->in_at += size;
        if (s->in_at == s->in.size()) s->in.clear(), s->in_at = 0;
        n.changed.notify_all();
        if (!(flags & kWaitAll)) break;
    }
    return static_cast<int32_t>(done);
}

Answer send(int fd, const ipc::Buffer& data, int flags, const ipc::Buffer* to) {
    Address a;
    const bool addressed = to && to->addr && to->size;
    if (addressed && !read_address(*to, a)) return Answer::fail(kInvalid);
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    const uint8_t* const src = buf_ptr(data);
    const uint64_t size = data.addr ? data.size : 0;
    if (s->type == kDatagram) {
        if (!addressed) {
            if (!s->connected) return Answer::fail(kNeedDest);
            a = s->remote;
        } else if (s->connected) {
            return Answer::fail(kConnected);
        }
        if (s->no_write) return Answer::fail(kPipe);
        if (size > kDatagramMax) return Answer::fail(kTooLong);
        if (!local_ip(a.ip)) return Answer::fail(kNetDown);
        if (!a.ip) a.ip = kLocalhost;
        if (!s->bound)
            if (const int e = n.bind(*s, {0, 0})) return Answer::fail(e);
        const Address from{s->local.ip ? s->local.ip : kLocalhost, s->local.port};
        for (const auto& [id, o] : n.fds) {
            if (o->type != kDatagram || !o->bound || o->local.port != a.port || (o->local.ip && o->local.ip != a.ip) || o->no_read) continue;
            if (o->connected && (o->remote.port != from.port || o->remote.ip != from.ip)) continue;
            if (o->datagram_bytes + size <= kDatagramRoom && o->datagrams.size() < 4096) {      // one that does not fit is lost, as on a network
                o->datagrams.push_back({from, std::vector<uint8_t>(src, src + size)});
                o->datagram_bytes += static_cast<size_t>(size);
                n.changed.notify_all();
            }
            break;
        }
        return static_cast<int32_t>(size);
    }
    if (!s->connected) return Answer::fail(kNotConnected);
    const bool wait = !s->nonblock && !(flags & kDontWait);
    uint64_t done = 0;
    do {
        const SocketRef p = s->peer.lock();
        if (!p || p->closed || s->no_write || s->closed) return done ? Answer(static_cast<int32_t>(done)) : Answer::fail(s->closed ? kBadFd : kPipe);
        const size_t room = p->held() < kStreamRoom ? kStreamRoom - p->held() : 0;
        if (!room && size) {
            if (!wait || !n.wait(lk, s->snd_timeout_us, [&] { return s->writable() || s->closed; }))
                return done ? Answer(static_cast<int32_t>(done)) : Answer::fail(kAgain);
            continue;
        }
        const size_t now = static_cast<size_t>(std::min<uint64_t>(room, size - done));
        if (!p->no_read) {                             // else it is thrown away
            if (p->in_at) p->in.erase(p->in.begin(), p->in.begin() + static_cast<ptrdiff_t>(p->in_at)), p->in_at = 0;
            p->in.insert(p->in.end(), src + done, src + done + now);
        }
        done += now;
        n.changed.notify_all();
    } while (done < size);
    return static_cast<int32_t>(done);
}

Answer set_option(int fd, int level, int name, const ipc::Buffer& in) {
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    if (level == kSolSocket && (name == kSoError || name == kSoType || name == kSoAccepting)) return Answer::fail(kNoOption);
    if (level == kSolSocket && (name == kRcvTimeo || name == kSndTimeo)) {
        int64_t tv[2];                                 // seconds, microseconds
        if (!in.addr || in.size < sizeof tv) return Answer::fail(kInvalid);
        buf_read(in, tv, sizeof tv);
        if (tv[0] < 0 || tv[1] < 0 || tv[1] >= 1000000) return Answer::fail(kDomain);
        (name == kRcvTimeo ? s->rcv_timeout_us : s->snd_timeout_us) = std::min<int64_t>(tv[0], 1000000000) * 1000000 + tv[1];
    }
    if (!in.addr || !in.size || in.size > 0x100) return Answer::fail(kInvalid);
    s->options[{level, name}].assign(buf_ptr(in), buf_ptr(in) + in.size);
    return 0;
}

Answer get_option(int fd, int level, int name, const ipc::Buffer& out, uint32_t& size) {
    Net& n = net();
    Lock lk(n.mu);
    const SocketRef s = n.find(fd);
    if (!s) return Answer::fail(kBadFd);
    std::vector<uint8_t> v(level == kSolSocket && (name == kRcvTimeo || name == kSndTimeo) ? 16 : 4, 0);
    const auto number = [&](int32_t i) { std::memcpy(v.data(), &i, sizeof i); };
    const auto kept = s->options.find({level, name});
    if (level == kSolSocket && name == kSoError) number(std::exchange(s->error, 0));
    else if (level == kSolSocket && name == kSoType) number(s->type);
    else if (level == kSolSocket && name == kSoAccepting) number(s->listening);
    else if (kept != s->options.end()) v = kept->second;
    else if (level == kSolSocket && (name == kSoSndBuf || name == kSoRcvBuf)) number(0x10000);
    size = static_cast<uint32_t>(buf_write(out, v.data(), v.size()));
    return 0;
}

int16_t poll_state(const SocketRef& s, int16_t wanted) {
    if (!s) return kPollBad;
    int16_t r = 0;
    if (s->readable()) r |= wanted & (kPollIn | kPollInNormal);
    if (s->type == kStream && s->connected && (s->ended() || s->closed) && (!s->peer.lock() || s->peer.lock()->closed)) r |= kPollHup;
    else if (s->writable()) r |= wanted & kPollOut;
    return r;
}

Answer poll(const ipc::Buffer& in, const ipc::Buffer& out, uint32_t count, int timeout_ms) {
    struct Entry { int32_t fd; int16_t events, revents; };
    if (count > static_cast<uint32_t>(kMaxFds)) return Answer::fail(kInvalid);
    std::vector<Entry> e(count);
    if (count && (!in.addr || in.size < count * sizeof(Entry))) return Answer::fail(kInvalid);
    buf_read(in, e.data(), count * sizeof(Entry));
    Net& n = net();
    Lock lk(n.mu);
    int ready = 0;
    const auto look = [&] {
        ready = 0;
        for (Entry& p : e) {
            p.revents = p.fd < 0 ? int16_t{0} : poll_state(n.find(p.fd), p.events);
            if (p.revents) ++ready;
        }
        return ready > 0;
    };
    if (!look() && timeout_ms) n.wait(lk, timeout_ms < 0 ? 0 : int64_t{timeout_ms} * 1000, look);
    lk.unlock();
    buf_write(out, e.data(), count * sizeof(Entry));
    return ready;
}

Answer select(const Request& req) {
    const int count = std::clamp(req.arg<int32_t>(0), 0, kMaxFds);
    const int64_t sec = req.arg<int64_t>(8), usec = req.arg<int64_t>(16);
    const bool forever = req.arg<uint8_t>(24) != 0;
    if (!forever && (sec < 0 || usec < 0 || usec >= 1000000)) return Answer::fail(kInvalid);
    uint8_t want[3][128] = {}, got[3][128] = {};
    for (size_t i = 0; i < 3; ++i) buf_read(req.in_buf(i), want[i], sizeof want[i]);
    const auto has = [&](int set, int fd) { return want[set][fd / 8] >> (fd % 8) & 1; };
    Net& n = net();
    Lock lk(n.mu);
    for (int fd = 0; fd < count; ++fd)
        if ((has(0, fd) || has(1, fd) || has(2, fd)) && !n.find(fd)) return Answer::fail(kBadFd);
    int ready = 0;
    const auto look = [&] {
        ready = 0;
        std::memset(got, 0, sizeof got);
        for (int fd = 0; fd < count; ++fd) {
            const SocketRef s = n.find(fd);
            const auto mark = [&](int set, bool on) {
                if (on && has(set, fd)) got[set][fd / 8] |= static_cast<uint8_t>(1 << (fd % 8)), ++ready;
            };
            mark(0, !s || s->readable());
            mark(1, !s || s->writable());
        }
        return ready > 0;
    };
    if (!look() && (forever || sec || usec)) n.wait(lk, forever ? 0 : std::min<int64_t>(sec, 1000000000) * 1000000 + usec, look);
    lk.unlock();
    for (size_t i = 0; i < 3; ++i) buf_write(req.out_buf(i), got[i], sizeof got[i]);
    return ready;
}

Answer shut_down(Net& n, const SocketRef& s, int how) {
    if (how < 0 || how > 2) return Answer::fail(kInvalid);
    if (!s->connected && !s->listening) return Answer::fail(kNotConnected);
    if (how != 1) s->no_read = true, s->in.clear(), s->in_at = 0;
    if (how != 0) s->no_write = true;
    n.changed.notify_all();
    return 0;
}

}  // namespace

void loopback_client_opened() {
    Net& n = net();
    Lock lk(n.mu);
    ++n.clients;
}
void loopback_client_closed() {
    Net& n = net();
    Lock lk(n.mu);
    if (n.clients > 0 && --n.clients == 0) n.close_all();
}

void add_loopback_sockets(ipc::Service& svc) {
    const auto add_cmd = [&svc](uint32_t id, const char* name, auto fn) {
        svc.add_cmd(id, name, [fn](Request& req, Response& rsp) -> uint32_t { return say(rsp, fn(req)); });
    };
    // with the length of what was written after the usual two
    const auto add_sized = [&svc](uint32_t id, const char* name, auto fn) {
        svc.add_cmd(id, name, [fn](Request& req, Response& rsp) -> uint32_t {
            uint32_t size = 0;
            say(rsp, fn(req, size));
            rsp.push<uint32_t>(size);
            return 0;
        });
    };
    const auto socket = [](Request& r) { return open_socket(r.arg<int32_t>(0), r.arg<uint32_t>(4), r.arg<int32_t>(8)); };
    add_cmd(2, "Socket", socket);
    add_cmd(3, "SocketExempt", socket);
    add_cmd(5, "Select", [](Request& r) { return select(r); });
    add_cmd(6, "Poll", [](Request& r) { return poll(r.in_buf(0), r.out_buf(0), r.arg<uint32_t>(0), r.arg<int32_t>(4)); });
    add_cmd(8, "Recv", [](Request& r) {
        uint32_t none = 0;
        return receive(r.arg<int32_t>(0), r.out_buf(0), r.arg<int32_t>(4), {}, none);
    });
    add_sized(9, "RecvFrom", [](Request& r, uint32_t& n) { return receive(r.arg<int32_t>(0), r.out_buf(0), r.arg<int32_t>(4), r.out_buf(1), n); });
    add_cmd(10, "Send", [](Request& r) { return send(r.arg<int32_t>(0), r.in_buf(0), r.arg<int32_t>(4), nullptr); });
    add_cmd(11, "SendTo", [](Request& r) {
        const ipc::Buffer to = r.in_buf(1);
        return send(r.arg<int32_t>(0), r.in_buf(0), r.arg<int32_t>(4), &to);
    });
    add_sized(12, "Accept", [](Request& r, uint32_t& n) { return accept(r.arg<int32_t>(0), r.out_buf(0), n); });
    add_cmd(13, "Bind", [](Request& r) {
        Address a;
        const bool good = read_address(r.in_buf(0), a);
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        return Answer::of(!s ? kBadFd : !good ? kInvalid : n.bind(*s, a));
    });
    add_cmd(14, "Connect", [](Request& r) { return connect(r.arg<int32_t>(0), r.in_buf(0)); });
    const auto name = [](Request& r, uint32_t& size, bool other) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        if (!s) return Answer::fail(kBadFd);
        if (other && !s->connected) return Answer::fail(kNotConnected);
        size = write_address(r.out_buf(0), other ? s->remote : s->local);
        return Answer(0);
    };
    add_sized(15, "GetPeerName", [name](Request& r, uint32_t& n) { return name(r, n, true); });
    add_sized(16, "GetSockName", [name](Request& r, uint32_t& n) { return name(r, n, false); });
    add_sized(17, "GetSockOpt", [](Request& r, uint32_t& n) { return get_option(r.arg<int32_t>(0), r.arg<int32_t>(4), r.arg<int32_t>(8), r.out_buf(0), n); });
    add_cmd(18, "Listen", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        if (!s) return Answer::fail(kBadFd);
        if (s->type != kStream) return Answer::fail(kNotSupported);
        if (s->connected) return Answer::fail(kInvalid);
        if (!s->bound)
            if (const int e = n.bind(*s, {0, 0})) return Answer::fail(e);
        s->listening = true;
        s->backlog = static_cast<size_t>(std::clamp(r.arg<int32_t>(4), 1, 128));
        return Answer(0);
    });
    add_cmd(19, "Ioctl", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        const uint32_t what = r.arg<uint32_t>(4);
        int32_t v = 0;
        if (s && what == 0x8004667E) {                 // FIONBIO
            if (buf_read(r.in_buf(0), &v, sizeof v) != sizeof v) return Answer::fail(kInvalid);
            s->nonblock = v != 0;
            return Answer(0);
        }
        if (s && what == 0x4004667F) {                 // FIONREAD
            v = static_cast<int32_t>(s->type == kStream ? s->held() : s->datagrams.empty() ? 0 : s->datagrams.front().data.size());
            buf_write(r.out_buf(0), &v, sizeof v);
            return Answer(0);
        }
        return Answer::fail(s ? kNetDown : kBadFd);
    });
    add_cmd(20, "Fcntl", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        if (!s) return Answer::fail(kBadFd);
        const int what = r.arg<int32_t>(4);
        if (what == 3) return Answer(s->nonblock ? kNonblock : 0);       // F_GETFL
        if (what != 4) return Answer::fail(kInvalid);                     // F_SETFL
        s->nonblock = (r.arg<int32_t>(8) & kNonblock) != 0;
        return Answer(0);
    });
    add_cmd(21, "SetSockOpt", [](Request& r) { return set_option(r.arg<int32_t>(0), r.arg<int32_t>(4), r.arg<int32_t>(8), r.in_buf(0)); });
    add_cmd(22, "Shutdown", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        return s ? shut_down(n, s, r.arg<int32_t>(4)) : Answer::fail(kBadFd);
    });
    add_cmd(23, "ShutdownAllSockets", [](Request& r) {
        const int how = r.arg<int32_t>(0);
        if (how < 0 || how > 2) return Answer::fail(kInvalid);
        Net& n = net();
        Lock lk(n.mu);
        for (const auto& [fd, s] : n.fds) shut_down(n, s, how);
        return Answer(0);
    });
    add_cmd(24, "Write", [](Request& r) { return send(r.arg<int32_t>(0), r.in_buf(0), 0, nullptr); });
    add_cmd(25, "Read", [](Request& r) {
        uint32_t none = 0;
        return receive(r.arg<int32_t>(0), r.out_buf(0), 0, {}, none);
    });
    add_cmd(26, "Close", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        return Answer::of(n.close(r.arg<int32_t>(0)));
    });
    add_cmd(27, "DuplicateSocket", [](Request& r) {
        Net& n = net();
        Lock lk(n.mu);
        const SocketRef s = n.find(r.arg<int32_t>(0));
        if (!s) return Answer::fail(kBadFd);
        const int fd = n.add(s);
        return fd < 0 ? Answer::fail(kTooManyFiles) : Answer(fd);
    });
}

bool loopback_name(const std::string& name, uint32_t& ip) {
    if (name == "localhost") {
        ip = kLocalhost;
        return true;
    }
    uint32_t v = 0;
    size_t at = 0;
    for (int part = 0; part < 4; ++part) {
        if (part && (at >= name.size() || name[at++] != '.')) return false;
        uint32_t n = 0;
        const size_t start = at;
        while (at < name.size() && name[at] >= '0' && name[at] <= '9' && at - start < 3) n = n * 10 + static_cast<uint32_t>(name[at++] - '0');
        if (at == start || n > 255) return false;
        v = v << 8 | n;
    }
    ip = v;
    return at == name.size();
}

}  // namespace nxrt::services
