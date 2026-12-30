// SPDX-License-Identifier: GPL-3.0-or-later
// Offline network services (S3c): what a console without a connection, friends or BCAT data answers. The request bytes and the
// expected values are written out from Switchbrew's command ids and result codes (result = module | (description << 9)), not read from
// the service under test.
#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "svc_test_util.h"

NXTEST_GROUP(svc_network)

using namespace nxrt;

namespace {
constexpr uint32_t kNifm300 = 0x2586E;          // nifm 300 NoInternetConnection: 110 | (300 << 9)
constexpr uint32_t kLdn65 = 0x82CB;             // ldn 65 ConnectNotFound: 203 | (65 << 9)
constexpr uint32_t kNtc1000 = 0x7D074;          // time 1000 NetworkTimeNotAvailable: 116 | (1000 << 9)
constexpr uint32_t kSslInvalidSocket = 0xD47B;  // ssl 106 InvalidSocket: 123 | (106 << 9)

// Waits (no timeout) on a copied event handle: true when it is signalled.
bool signalled(uint32_t h) {
    int32_t idx = -1;
    return kernel::wait_synchronization(&h, 1, 0, &idx) == 0;
}
}  // namespace

NXTEST(nifm_no_connection) {
    nxsvc::Env env;
    nxsvc::Session nifm = nxsvc::connect("nifm:u");
    REQUIRE(nifm.valid());
    // CreateGeneralService(pid, u64 reserved) -> IGeneralService (command 5)
    nxsvc::Reply g = nifm.call(5, nxsvc::Args().with_pid().u64(0));
    REQUIRE(g.ok());
    nxsvc::Session gen = nifm.sub(g);
    REQUIRE(gen.valid());
    // GetCurrentIpAddress (12): no address without a connection
    CHECK_EQ(gen.call(12).result, kNifm300);
    // IsAnyForegroundRequestAccepted (22): false, plain u8 output
    nxsvc::Reply fg = gen.call(22);
    CHECK_EQ(fg.result, 0u);
    CHECK_EQ(fg.get<uint8_t>(0), 0);
    // CreateRequest(s32 preset = 2) (4) -> IRequest; GetRequestState (0) is 1 (Free); GetResult (1) is the no-connection result
    nxsvc::Session req = gen.sub(gen.call(4, nxsvc::Args().i32(2)));
    REQUIRE(req.valid());
    CHECK_EQ(req.call(0).get<uint32_t>(0), 1u);
    CHECK_EQ(req.call(1).result, kNifm300);
    // GetSystemEventReadableHandles (2): two copies of events that never signal
    nxsvc::Reply ev = req.call(2);
    REQUIRE(ev.copy.size() == 2);
    CHECK(!signalled(ev.copy[0]));
    CHECK(!signalled(ev.copy[1]));
    for (uint32_t h : ev.copy) kernel::handle_close(h);
}

namespace {
// sockaddr_in as the service has it: u8 length, u8 family, port and address in network order
struct Sin {
    uint8_t b[16] = {16, 2};
    Sin() = default;
    explicit Sin(uint16_t port, uint32_t ip = 0x7F000001) {
        b[2] = uint8_t(port >> 8), b[3] = uint8_t(port);
        for (int i = 0; i < 4; ++i) b[4 + i] = uint8_t(ip >> (24 - 8 * i));
    }
    uint16_t port() const { return uint16_t(b[2] << 8 | b[3]); }
    uint32_t ip() const { return uint32_t(b[4]) << 24 | b[5] << 16 | b[6] << 8 | b[7]; }
};
// A copy a message can name: constants (Windows) and other threads' stacks (Linux) lie above its 39 bits.
template <class T>
T* low(const T* from, size_t n) {
    T* const p = reinterpret_cast<T*>(static_cast<uintptr_t>(mem::alloc_kernel(n * sizeof(T), 16)));
    std::memcpy(p, from, n * sizeof(T));
    return p;
}
struct Bsd {
    nxsvc::Session s = nxsvc::connect("bsd:u");
    uint32_t err = 0, size = 0;
    int take(const nxsvc::Reply& r) {
        CHECK_EQ(r.result, 0u);
        err = r.get<uint32_t>(4);
        size = r.out.size() >= 12 ? r.get<uint32_t>(8) : 0;
        return r.get<int32_t>(0);
    }
    int socket(int type) { return take(s.call(2, nxsvc::Args().i32(2).i32(type).i32(0))); }
    int bind(int fd, const Sin& a) { return take(s.call(13, nxsvc::Args().i32(fd).buf_a(a.b, 16))); }
    int connect(int fd, const Sin& a) { return take(s.call(14, nxsvc::Args().i32(fd).buf_a(a.b, 16))); }
    Sin name(int fd, uint32_t cmd = 16) {
        Sin a(0, 0);
        CHECK_EQ(take(s.call(cmd, nxsvc::Args().i32(fd).buf_b(a.b, 16))), 0);
        return a;
    }
    int send(int fd, const void* p, size_t n, int flags = 0) { return take(s.call(10, nxsvc::Args().i32(fd).i32(flags).buf_a(low(static_cast<const char*>(p), n), n))); }
    int recv(int fd, void* p, size_t n, int flags = 0) { return take(s.call(8, nxsvc::Args().i32(fd).i32(flags).buf_b(p, n))); }
    int close(int fd) { return take(s.call(26, nxsvc::Args().i32(fd))); }
    int poll(int fd, int16_t events, int ms, int16_t& got) {
        struct Entry { int32_t fd; int16_t events, revents; };
        const Entry asked{fd, events, 0};
        Entry& p = *low(&asked, 1);
        const int r = take(s.call(6, nxsvc::Args().u32(1).i32(ms).buf_a(&p, sizeof p).buf_b(&p, sizeof p)));
        got = p.revents;
        return r;
    }
};
}  // namespace

NXTEST(bsd_nothing_leaves_the_program) {
    nxsvc::Env env;
    Bsd b;
    const int s = b.socket(1), d = b.socket(2);
    CHECK(s > 0 && d > 0 && s != d);
    CHECK_EQ(b.connect(s, Sin(80, 0x08080808)), -1);
    CHECK_EQ(b.err, 100u);                            // ENETDOWN
    const Sin out(53, 0x08080808);
    CHECK_EQ(b.take(b.s.call(11, nxsvc::Args().i32(d).i32(0).buf_a(low("x", 1), 1).buf_a(out.b, 16))), -1);
    CHECK_EQ(b.err, 100u);
    CHECK_EQ(b.bind(d, Sin(4000, 0x0A000001)), -1);
    CHECK_EQ(b.err, 99u);                             // EADDRNOTAVAIL
    CHECK_EQ(b.socket(3), -1);                        // a raw one is for bsd:s
    CHECK_EQ(b.err, 22u);
    CHECK_EQ(b.close(s), 0);
    CHECK_EQ(b.close(s), -1);
    CHECK_EQ(b.err, 9u);                              // EBADF
}

NXTEST(bsd_loopback_datagrams) {
    nxsvc::Env env;
    Bsd b;
    const int x = b.socket(2), y = b.socket(2);
    CHECK_EQ(b.bind(x, Sin(0)), 0);
    CHECK_EQ(b.bind(y, Sin(0)), 0);
    const Sin xa = b.name(x), ya = b.name(y);
    CHECK(xa.port() >= 49152 && ya.port() >= 49152 && xa.port() != ya.port());
    CHECK_EQ(xa.ip(), 0x7F000001u);
    CHECK_EQ(b.bind(b.socket(2), xa), -1);
    CHECK_EQ(b.err, 98u);                             // EADDRINUSE
    const int p = b.socket(2), q = b.socket(2);
    CHECK_EQ(b.bind(p, Sin(4000, 0x7F000001)), 0);
    CHECK_EQ(b.bind(q, Sin(4000, 0x7F000002)), 0);    // another address of this machine
    CHECK_EQ(b.bind(b.socket(2), Sin(4000, 0x7F000002)), -1);
    CHECK_EQ(b.bind(b.socket(2), Sin(4000, 0)), -1);  // all of them
    uint8_t shorter[16];
    std::memset(shorter, 0xEE, sizeof shorter);
    CHECK_EQ(b.take(b.s.call(16, nxsvc::Args().i32(x).buf_b(shorter, 8))), 0);
    CHECK_EQ(b.size, 8u);
    CHECK_EQ(shorter[8], 0xEEu);

    CHECK_EQ(b.take(b.s.call(11, nxsvc::Args().i32(x).i32(0).buf_a(low("probe", 5), 5).buf_a(ya.b, 16))), 5);
    char got[16] = {};
    Sin from;
    CHECK_EQ(b.take(b.s.call(9, nxsvc::Args().i32(y).i32(0).buf_b(got, sizeof got).buf_b(from.b, 16))), 5);
    CHECK_EQ(b.size, 16u);
    CHECK(std::string(got) == "probe");
    CHECK_EQ(from.port(), xa.port());
    CHECK_EQ(b.recv(y, got, sizeof got, 0x80), -1);   // MSG_DONTWAIT
    CHECK_EQ(b.err, 11u);                             // EAGAIN

    int64_t tv[2] = {0, 60000};
    CHECK_EQ(b.take(b.s.call(21, nxsvc::Args().i32(y).i32(0xFFFF).i32(0x1006).buf_a(tv, sizeof tv))), 0);     // SO_RCVTIMEO
    const auto start = std::chrono::steady_clock::now();
    CHECK_EQ(b.recv(y, got, sizeof got), -1);
    CHECK_EQ(b.err, 11u);
    CHECK(std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(50));
    CHECK_EQ(b.take(b.s.call(21, nxsvc::Args().i32(y).i32(0xFFFF).i32(0x1006).buf_a(tv, 4))), -1);
    CHECK_EQ(b.err, 22u);
    tv[1] = 1000000;
    CHECK_EQ(b.take(b.s.call(21, nxsvc::Args().i32(y).i32(0xFFFF).i32(0x1006).buf_a(tv, sizeof tv))), -1);
    CHECK_EQ(b.err, 33u);                             // EDOM
}

NXTEST(bsd_loopback_streams) {
    nxsvc::Env env;
    Bsd b;
    const int server = b.socket(1), client = b.socket(1);
    CHECK_EQ(b.bind(server, Sin(0)), 0);
    const Sin at = b.name(server);
    CHECK_EQ(b.connect(client, at), -1);
    CHECK_EQ(b.err, 111u);                            // ECONNREFUSED: nobody listens
    CHECK_EQ(b.take(b.s.call(18, nxsvc::Args().i32(server).i32(1))), 0);
    int16_t ev = 0;
    CHECK_EQ(b.poll(server, 1, 0, ev), 0);
    CHECK_EQ(b.connect(client, at), 0);
    CHECK_EQ(b.poll(server, 1, 0, ev), 1);
    CHECK_EQ(ev, 1);
    Sin from;
    const int served = b.take(b.s.call(12, nxsvc::Args().i32(server).buf_b(from.b, 16)));
    CHECK(served > 0);
    CHECK_EQ(from.port(), b.name(client).port());
    CHECK_EQ(b.name(served, 15).port(), from.port());
    CHECK_EQ(b.send(client, "one", 3), 3);
    CHECK_EQ(b.send(client, "two", 3), 3);
    char got[16] = {};
    CHECK_EQ(b.recv(served, got, 4, 2), 4);           // MSG_PEEK
    CHECK_EQ(b.recv(served, got, sizeof got), 6);
    CHECK(std::string(got) == "onetwo");

    // more than the buffer holds, with a reader in another thread
    std::vector<uint8_t> big(1 << 20), back(big.size());
    for (size_t i = 0; i < big.size(); ++i) big[i] = uint8_t(i * 7 + (i >> 9));
    int read = 0;
    std::thread reader([&] {
        Bsd o;
        read = o.recv(served, back.data(), back.size(), 0x40);      // MSG_WAITALL
    });
    CHECK_EQ(b.send(client, big.data(), big.size()), int(big.size()));
    reader.join();
    CHECK_EQ(read, int(big.size()));
    CHECK(big == back);

    // a thread asleep in poll is woken by a byte
    int woke = 0;
    int16_t seen = 0;
    std::thread sleeper([&] {
        Bsd o;
        woke = o.poll(client, 1, 10000, seen);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(30));
    CHECK_EQ(b.send(served, "!", 1), 1);
    sleeper.join();
    CHECK_EQ(woke, 1);
    CHECK_EQ(seen, 1);
    uint8_t set[128] = {}, out[128] = {};
    set[client / 8] |= uint8_t(1 << client % 8);
    CHECK_EQ(b.take(b.s.call(5, nxsvc::Args().i32(client + 1).pad(4).i64(0).i64(0).u8(0).pad(7).buf_a(set, 128).buf_a(nullptr, 0).buf_a(nullptr, 0)
                                    .buf_b(out, 128).buf_b(nullptr, 0).buf_b(nullptr, 0))), 1);
    CHECK(std::memcmp(set, out, sizeof set) == 0);
    CHECK_EQ(b.recv(client, got, sizeof got), 1);

    CHECK_EQ(b.close(client), 0);
    CHECK_EQ(b.recv(served, got, sizeof got), 0);     // the end
    CHECK_EQ(b.send(served, "x", 1), -1);
    CHECK_EQ(b.err, 32u);                             // EPIPE
    CHECK_EQ(b.close(served), 0);
    CHECK_EQ(b.take(b.s.call(20, nxsvc::Args().i32(server).i32(4).i32(0x800))), 0);
    CHECK_EQ(b.take(b.s.call(20, nxsvc::Args().i32(server).i32(3).i32(0))), 0x800);
    CHECK_EQ(b.take(b.s.call(12, nxsvc::Args().i32(server))), -1);
    CHECK_EQ(b.err, 11u);
}

NXTEST(sfdnsres_names_that_need_no_network) {
    nxsvc::Env env;
    nxsvc::Session dns = nxsvc::connect("sfdnsres");
    uint8_t out[256] = {};
    nxsvc::Reply r = dns.call(2, nxsvc::Args().u32(0).u32(0).u64(0).buf_a(low("localhost", 10), 10).buf_b(out, sizeof out));
    CHECK_EQ(r.get<uint32_t>(0), 0u);
    const uint8_t host[26] = {'l', 'o', 'c', 'a', 'l', 'h', 'o', 's', 't', 0, 0, 0, 0, 0, 0, 2, 0, 4, 0, 0, 0, 1, 1, 0, 0, 127};
    CHECK_EQ(r.get<uint32_t>(8), uint32_t(sizeof host));
    CHECK(std::memcmp(out, host, sizeof host) == 0);
    r = dns.call(6, nxsvc::Args().u32(0).u32(0).u64(0).buf_a(low("10.1.2.3", 9), 9).buf_a(low("8080", 5), 5).buf_b(out, sizeof out));
    CHECK_EQ(r.get<int32_t>(4), 0);
    CHECK_EQ(r.get<uint32_t>(8), 2u * 41 + 4);        // a stream and a datagram entry, and the end
    const uint8_t entry[41] = {0xBE, 0xEF, 0xCA, 0xFE, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 1, 0, 0, 0, 6, 0, 0, 0, 16, 0, 2, 0x90, 0x1F, 3, 2, 1, 10};
    CHECK(std::memcmp(out, entry, sizeof entry) == 0);
    r = dns.call(6, nxsvc::Args().u32(0).u32(0).u64(0).buf_a(low("example.org", 12), 12).buf_a(low("80", 3), 3).buf_b(out, sizeof out));
    CHECK_EQ(r.get<int32_t>(4), 8);
    CHECK_EQ(dns.call(10, nxsvc::Args().u32(0).u32(0).u64(0).buf_a(low("1.2.3.400", 10), 10).buf_b(out, sizeof out)).get<uint32_t>(4), 1u);
}

NXTEST(ssl_context_connection_fails) {
    nxsvc::Env env;
    nxsvc::Session ssl = nxsvc::connect("ssl");
    REQUIRE(ssl.valid());
    // CreateContext(u32 SslVersion, pad, u64 pid placeholder) with the pid -> ISslContext (command 0)
    nxsvc::Session ctx = ssl.sub(ssl.call(0, nxsvc::Args().with_pid().u32(5).pad(4).u64(0)));
    REQUIRE(ctx.valid());
    CHECK_EQ(ctx.call(3).get<uint32_t>(0), 0u);     // GetConnectionCount: none yet
    nxsvc::Session conn = ctx.sub(ctx.call(2));     // CreateConnection (2) -> ISslConnection
    REQUIRE(conn.valid());
    CHECK_EQ(ctx.call(3).get<uint32_t>(0), 1u);
    CHECK_EQ(conn.call(8).result, kSslInvalidSocket);   // DoHandshake: no socket
    CHECK_EQ(conn.call(0, nxsvc::Args().i32(3)).result, kSslInvalidSocket);   // SetSocketDescriptor
    // Closing the connection drops the count again (on_close of the released object)
    conn.close();
    CHECK_EQ(ctx.call(3).get<uint32_t>(0), 0u);
}

NXTEST(nim_eca_creation_succeeds) {
    nxsvc::Env env;
    nxsvc::Session nim = nxsvc::connect("nim:eca");
    REQUIRE(nim.valid());
    services::ServiceEvent stand_in;   // the transfer memory argument: a copy handle the server closes
    const uint32_t h = stand_in.new_handle();
    REQUIRE(h != 0);
    // CreateServerInterface(pid, handle<copy>, u64) (0) -> IShopServiceAccessServer
    nxsvc::Reply r = nim.call(0, nxsvc::Args().with_pid().hcopy(h).u64(0));
    CHECK_EQ(r.result, 0u);
    nxsvc::Session server = nim.sub(r);
    REQUIRE(server.valid());
    nxsvc::Session accessor = server.sub(server.call(0));   // CreateAccessorInterface (0)
    REQUIRE(accessor.valid());
    CHECK_EQ(accessor.call(0).result, 0u);                   // CreateAsyncInterface (0)
    CHECK_EQ(nim.call(4).get<uint8_t>(0), 0);                 // IsLargeResourceAvailable: false
}

NXTEST(friend_empty_list) {
    nxsvc::Env env;
    nxsvc::Session fr = nxsvc::connect("friend:u");
    REQUIRE(fr.valid());
    nxsvc::Session fs = fr.sub(fr.call(0));                  // CreateFriendService (0)
    REQUIRE(fs.valid());
    CHECK_EQ(fs.call(20100).get<int32_t>(0), 0);             // GetFriendCount: 0
    nxsvc::Reply list = fs.call(10101, nxsvc::Args().i32(0));   // GetFriendList: count 0
    CHECK_EQ(list.result, 0u);
    CHECK_EQ(list.get<int32_t>(0), 0);
    nxsvc::Reply done = fs.call(0);                          // GetCompletionEvent: already signalled
    REQUIRE(done.copy.size() == 1);
    CHECK(signalled(done.copy[0]));
    kernel::handle_close(done.copy[0]);
}

NXTEST(friend_notifications_run_out) {
    nxsvc::Env env;
    nxsvc::Session fr = nxsvc::connect("friend:u");
    nxsvc::Session n = fr.sub(fr.call(1, nxsvc::Args().u64(1).u64(2)));     // CreateNotificationService
    REQUIRE(n.valid());
    CHECK_EQ(n.call(2).result, 0x1E7Cu);
}

NXTEST(pctl_no_restriction) {
    nxsvc::Env env;
    nxsvc::Session pc = nxsvc::connect("pctl");
    REQUIRE(pc.valid());
    nxsvc::Session s = pc.sub(pc.call(0, nxsvc::Args().with_pid()));   // CreateService(pid) (0)
    REQUIRE(s.valid());
    CHECK_EQ(s.call(1031).get<uint8_t>(0), 0);                // IsRestrictionEnabled: false
    CHECK_EQ(s.call(1018).get<uint8_t>(0), 1);                // IsFreeCommunicationAvailable: true
    CHECK_EQ(s.call(1065).get<uint8_t>(0), 1);                // IsStereoVisionPermitted: true
    CHECK_EQ(s.call(1039).get<int32_t>(0), 0);                // GetFreeCommunicationApplicationListCount: 0
    CHECK_EQ(s.call(1001).result, 0u);                        // CheckFreeCommunicationPermission: allowed
}

NXTEST(ldn_state_machine_never_finds_a_network) {
    nxsvc::Env env;
    nxsvc::Session ldn = nxsvc::connect("ldn:u");
    REQUIRE(ldn.valid());
    nxsvc::Session l = ldn.sub(ldn.call(0));                  // CreateUserLocalCommunicationService (0)
    REQUIRE(l.valid());
    CHECK_EQ(l.call(0).get<uint32_t>(0), 0u);                  // GetState: None before Initialize
    CHECK_EQ(l.call(400, nxsvc::Args().with_pid()).result, 0u);   // Initialize(pid) (400) is accepted
    CHECK_EQ(l.call(0).get<uint32_t>(0), 1u);                  // now Initialized
    CHECK_EQ(l.call(102, nxsvc::Args().u16(0)).get<uint16_t>(0), 0);   // Scan: count 0
    CHECK_EQ(l.call(302, nxsvc::Args()).result, kLdn65);       // Connect: ConnectNotFound
    CHECK_EQ(l.call(401).result, 0u);                          // Finalize
    CHECK_EQ(l.call(0).get<uint32_t>(0), 0u);                  // back to None
}

NXTEST(ntc_network_clock_task_fails) {
    nxsvc::Env env;
    nxsvc::Session ntc = nxsvc::connect("ntc");
    REQUIRE(ntc.valid());
    nxsvc::Session t = ntc.sub(ntc.call(0));                  // CreateEnsureNetworkClockAvailabilityService (0)
    REQUIRE(t.valid());
    CHECK_EQ(t.call(0).result, kNtc1000);                     // StartTask: network not available
    CHECK_EQ(t.call(2).result, kNtc1000);                     // GetResult: the same
    nxsvc::Reply fin = t.call(1);                             // GetFinishNotificationEvent: signalled when the task ends
    REQUIRE(fin.copy.size() == 1);
    CHECK(signalled(fin.copy[0]));
    kernel::handle_close(fin.copy[0]);
}

NXTEST(bcat_sync_done_with_empty_cache) {
    nxsvc::Env env;
    nxsvc::Session bcat = nxsvc::connect("bcat:u");
    REQUIRE(bcat.valid());
    nxsvc::Session b = bcat.sub(bcat.call(0, nxsvc::Args().with_pid()));   // CreateBcatService(pid) (0)
    REQUIRE(b.valid());
    nxsvc::Session prog = b.sub(b.call(10100));               // RequestSyncDeliveryCache (10100)
    REQUIRE(prog.valid());
    nxsvc::Reply ev = prog.call(0);                           // GetEvent (0): the sync is over at once
    REQUIRE(ev.copy.size() == 1);
    CHECK(signalled(ev.copy[0]));
    kernel::handle_close(ev.copy[0]);
    // Open a file in the empty cache
    nxsvc::Session storage = bcat.sub(bcat.call(1, nxsvc::Args().with_pid()));   // CreateDeliveryCacheStorageService (1)
    REQUIRE(storage.valid());
    nxsvc::Session file = storage.sub(storage.call(0));       // CreateFileService (0)
    REQUIRE(file.valid());
    CHECK_EQ(file.call(0).result, 122u | 2u << 9);             // Open: not found
    uint8_t progress[0x200];
    std::memset(progress, 0xEE, sizeof progress);
    CHECK_EQ(prog.call(1, nxsvc::Args().buf_b(progress, sizeof progress)).result, 0u);     // GetImpl: status 9, done; no error
    CHECK_EQ(progress[0], 9);
    CHECK(std::all_of(progress + 1, progress + sizeof progress, [](uint8_t b) { return b == 0; }));
}

NXTEST(nsd_environment_and_resolve) {
    nxsvc::Env env;
    nxsvc::Session nsd = nxsvc::connect("nsd:u");
    REQUIRE(nsd.valid());
    char env_id[8] = {};
    CHECK_EQ(nsd.call(11, nxsvc::Args().buf_c(env_id, 8)).result, 0u);   // GetEnvironmentIdentifier: "lp1"
    CHECK(std::memcmp(env_id, "lp1", 3) == 0);
    char name[0x100] = "example.invalid";
    char out[0x100] = {};
    CHECK_EQ(nsd.call(20, nxsvc::Args().buf_x(name, 0x100).buf_c(out, 0x100)).result, 0u);   // Resolve: the name as it was
    CHECK(std::memcmp(out, "example.invalid", 16) == 0);
}

NXTEST(ngct_returns_text_unchanged) {
    nxsvc::Env env;
    nxsvc::Session ngct = nxsvc::connect("ngct:u");
    REQUIRE(ngct.valid());
    char text[] = "hello";
    CHECK_EQ(ngct.call(0, nxsvc::Args().buf_a(text, 5)).get<uint8_t>(0), 0);   // Match: nothing found
    char out[8] = {};
    CHECK_EQ(ngct.call(1, nxsvc::Args().buf_a(text, 5).buf_c(out, 5)).result, 0u);   // Filter: the text back
    CHECK(std::memcmp(out, "hello", 5) == 0);
}

// Pokopia's name check calls ngc:u Mask (text in buffer A, masked text in buffer B) and refuses the name if it fails (fork issue #6).
NXTEST(ngc_masks_nothing) {
    nxsvc::Env env;
    nxsvc::Session ngc = nxsvc::connect("ngc:u");
    REQUIRE(ngc.valid());
    char text[] = "Josh";
    CHECK_EQ(ngc.call(1, nxsvc::Args().buf_a(text, 5)).get<uint32_t>(0), 0u);   // Check: nothing matched
    char out[8] = {};
    nxsvc::Reply r = ngc.call(2, nxsvc::Args().buf_a(text, 5).buf_b(out, sizeof out));
    CHECK_EQ(r.result, 0u);                                                     // Mask: success,
    CHECK_EQ(r.get<uint32_t>(0), 0u);                                           // no word masked,
    CHECK(std::memcmp(out, "Josh", 5) == 0);                                    // the text back
    CHECK_EQ(ngc.call(4, nxsvc::Args().buf_a(text, 5)).result, 0u);             // Check2 and Mask2 the same
    std::memset(out, 0, sizeof out);
    r = ngc.call(5, nxsvc::Args().buf_a(text, 5).buf_b(out, sizeof out));
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<uint32_t>(0), 0u);
    CHECK(std::memcmp(out, "Josh", 5) == 0);
}

NXTEST(prepo_and_notif_accept) {
    nxsvc::Env env;
    nxsvc::Session prepo = nxsvc::connect("prepo:u");
    REQUIRE(prepo.valid());
    CHECK_EQ(prepo.call(10400).get<uint64_t>(0), 0ull);       // GetSystemSessionId: 0
    CHECK_EQ(prepo.call(10200).result, 0u);                   // RequestImmediateTransmission: accepted
    nxsvc::Session notif = nxsvc::connect("notif:a");
    REQUIRE(notif.valid());
    CHECK_EQ(notif.call(520).get<int32_t>(0), 0);             // ListAlarmSettings: count 0
}

NXTEST(sfdnsres_lookups_fail) {
    nxsvc::Env env;
    nxsvc::Session dns = nxsvc::connect("sfdnsres");
    REQUIRE(dns.valid());
    nxsvc::Reply r = dns.call(6, nxsvc::Args());               // GetAddrInfoRequest: (bsd_errno, gai_error, size)
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<int32_t>(4), 8);                           // EAI_NONAME
    r = dns.call(7);                                           // GetNameInfoRequest: (bsd_errno, gai_error)
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<int32_t>(4), 8);
    r = dns.call(13);                                          // with options: gai_error first
    CHECK_EQ(r.result, 0u);
    CHECK_EQ(r.get<int32_t>(0), 8);
    CHECK_EQ(dns.call(8, nxsvc::Args().with_pid()).get<uint32_t>(0), 1u);   // GetCancelHandleRequest: first handle
}

// What the hints ask for is all that comes back, or an error.
NXTEST(sfdnsres_keeps_to_the_hints) {
    nxsvc::Env env;
    nxsvc::Session dns = nxsvc::connect("sfdnsres");
    REQUIRE(dns.valid());
    struct Case { uint32_t family, type, protocol; int32_t error; uint32_t entries, first_protocol; };
    for (const Case& k : {Case{0, 0, 0, 0, 2, 6}, {2, 0, 17, 0, 1, 17}, {2, 1, 6, 0, 1, 6}, {28, 0, 0, 5, 0, 0}, {0, 3, 0, 10, 0, 0}, {0, 1, 17, 10, 0, 0}}) {
        const char name[] = "localhost", service[] = "80";
        uint8_t hints[28] = {0xBE, 0xEF, 0xCA, 0xFE}, out[0x200] = {};
        hints[11] = uint8_t(k.family), hints[15] = uint8_t(k.type), hints[19] = uint8_t(k.protocol);
        const nxsvc::Reply r = dns.call(6, nxsvc::Args().buf_a(name, sizeof name).buf_a(service, sizeof service).buf_a(hints, sizeof hints).buf_b(out, sizeof out));
        CHECK_EQ(r.get<int32_t>(4), k.error);
        CHECK_EQ(r.get<uint32_t>(8), k.entries ? k.entries * 41 + 4 : 0u);
        if (k.entries) CHECK_EQ(uint32_t(out[19]), k.first_protocol);
    }
}

NXTEST(ssl_connection_keeps_its_settings) {
    nxsvc::Env env;
    nxsvc::Session ssl = nxsvc::connect("ssl");
    nxsvc::Session ctx = ssl.sub(ssl.call(0, nxsvc::Args().with_pid().u32(5).pad(4).u64(0)));
    nxsvc::Session conn = ctx.sub(ctx.call(2));
    REQUIRE(conn.valid());
    CHECK_EQ(conn.call(6).get<uint32_t>(0), 3u);
    const char name[] = "example.org";
    char back[0x40] = {};
    CHECK(conn.call(1, nxsvc::Args().buf_a(name, sizeof name)).ok() && conn.call(2, nxsvc::Args().u32(0)).ok() && conn.call(3, nxsvc::Args().u32(2)).ok());
    CHECK_EQ(conn.call(5, nxsvc::Args().buf_b(back, sizeof back)).get<uint32_t>(0), uint32_t(sizeof name - 1));
    CHECK(std::string(back) == name);
    CHECK_EQ(conn.call(6).get<uint32_t>(0), 0u);
    CHECK_EQ(conn.call(7).get<uint32_t>(0), 2u);
    CHECK(conn.call(22, nxsvc::Args().u8(1).pad(3).u32(1)).ok());
    CHECK_EQ(conn.call(23, nxsvc::Args().u32(1)).get<uint8_t>(0), 1);
    CHECK_EQ(conn.call(23, nxsvc::Args().u32(0)).get<uint8_t>(0), 0);
}

NXTEST(nifm_scan_is_over_when_submitted) {
    nxsvc::Env env;
    nxsvc::Session nifm = nxsvc::connect("nifm:u");
    nxsvc::Session gen = nifm.sub(nifm.call(5, nxsvc::Args().with_pid().u64(0)));
    nxsvc::Session scan = gen.sub(gen.call(2));                 // CreateScanRequest
    REQUIRE(scan.valid());
    nxsvc::Reply ev = scan.call(3);
    REQUIRE(ev.copy.size() == 1);
    CHECK(!signalled(ev.copy[0]));
    CHECK(scan.call(0).ok());
    CHECK(signalled(ev.copy[0]));
    kernel::handle_close(ev.copy[0]);
}

NXTEST(prepo_takes_every_kind_of_report) {
    nxsvc::Env env;
    nxsvc::Session prepo = nxsvc::connect("prepo:u");
    for (uint32_t id : {10100u, 10101u, 10102u, 10103u, 10104u, 10105u, 10106u, 10107u, 20100u, 20101u, 20102u, 20103u}) CHECK(prepo.call(id).ok());
    CHECK_EQ(prepo.call(10300).get<uint32_t>(0), 0u);
}
