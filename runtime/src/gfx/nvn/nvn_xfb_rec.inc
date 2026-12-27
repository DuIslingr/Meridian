// SPDX-License-Identifier: GPL-3.0-or-later
// [nvn] xfb_rec = <file> (default empty: off): records what the transform feedback sections of the game read and write, for "this GPU particle
// effect does not show". Included by nvn_replay.cpp inside its anonymous namespace; render thread only. The file is a list of records: "XFBR",
// the lengths of a JSON line and of the bytes after it (two uint32), the line and the bytes. The line's "parts" say what the bytes are.
//   k = "step":  a draw in a section: its uniform and storage buffers and its vertex buffer, as the GPU sees them right before it
//   k = "out":   the end of a section: the feedback buffer and its byte counter
//   k = "draw":  a draw outside a section that reads a recorded feedback buffer: its uniform buffers and the state that decides what shows
//   k = "skip":  such a draw that was not made
constexpr uint64_t kXfbRecMax = 384ull << 20, kXfbRecPart = 64ull << 10;
// Of the uses of one control or feedback buffer: the first 90, then 2 in every 16 (two steps in a row can be compared).
bool xfb_rec_pick(uint32_t n) { return n < 90 || (n < 6000 && n % 16 < 2); }
struct XfbRec {
    std::FILE* f = nullptr;
    std::mutex mu;                            // the file: defer() may run late
    uint64_t bytes = 0;
    std::unordered_map<uint64_t, uint32_t> sections, draws;
    std::unordered_map<uint64_t, uint64_t> buffers;   // feedback buffers: address, size
    bool on_now = false;                      // the open section is recorded
    uint64_t control = 0;
};
XfbRec* xfb_rec() {
    static XfbRec* r = []() -> XfbRec* {
        const std::string p = nxrt::config_get_str("nvn", "xfb_rec", "");
        if (p.empty()) return nullptr;
        auto* x = new XfbRec;
        x->f = std::fopen(p.c_str(), "wb");
        if (!x->f) { NXLOG_W("nvn.xfb", "xfb_rec: cannot write %s", p.c_str()); delete x; return nullptr; }
        NXLOG_I("nvn.xfb", "xfb_rec: recording transform feedback into %s", p.c_str());
        return x;
    }();
    return r;
}
struct XfbPart { std::string name; uint64_t addr, size; BufRef src; };

std::string xfb_rec_head(const char* kind) {
    char b[320];
    std::snprintf(b, sizeof b, "{\"k\":\"%s\",\"present\":%llu,\"serial\":%llu,\"vs\":\"%s\",\"gs\":\"%s\",\"fs\":\"%s\"", kind,
                  static_cast<unsigned long long>(counters().presents.load(std::memory_order_relaxed)), static_cast<unsigned long long>(current_serial()),
                  S.stage[kVertex] ? S.stage[kVertex]->hash.c_str() : "", S.stage[kGeometry] ? S.stage[kGeometry]->hash.c_str() : "",
                  S.stage[kFragment] ? S.stage[kFragment]->hash.c_str() : "");
    return b;
}
void xfb_rec_write(XfbRec& r, const std::string& line, const void* data, uint32_t n) {
    std::lock_guard<std::mutex> lk(r.mu);
    const uint32_t len[2] = {static_cast<uint32_t>(line.size()), n};
    std::fwrite("XFBR", 1, 4, r.f);
    std::fwrite(len, 4, 2, r.f);
    std::fwrite(line.data(), 1, line.size(), r.f);
    if (n) std::fwrite(data, 1, n, r.f);
    std::fflush(r.f);
}
std::string xfb_rec_parts(const std::vector<XfbPart>& parts) {
    std::string s = ",\"parts\":[";
    for (size_t i = 0; i < parts.size(); ++i) {
        char b[160];
        std::snprintf(b, sizeof b, "%s[\"%s\",%llu,%llu]", i ? "," : "", parts[i].name.c_str(), static_cast<unsigned long long>(parts[i].addr),
                      static_cast<unsigned long long>(parts[i].size));
        s += b;
    }
    return s + "]}";
}
// No pass is open. Copies the parts on the GPU; written to the file when the submission has completed.
void xfb_rec_gpu(XfbRec& r, std::string line, std::vector<XfbPart> parts) {
    uint64_t total = 0;
    for (const XfbPart& p : parts) total += (p.size + 15) & ~uint64_t{15};
    auto rb = std::make_shared<gfx::Buffer>();
    if (!total || device().create_buffer(total, VK_BUFFER_USAGE_TRANSFER_DST_BIT, gfx::MemoryUse::Readback, rb.get(), "nvn xfb rec") != VK_SUCCESS) return;
    r.bytes += total;
    memory_barrier(F->cb);
    uint64_t at = 0;
    for (const XfbPart& p : parts) {
        const VkBufferCopy c{p.src.offset, at, p.size};
        vkCmdCopyBuffer(F->cb, p.src.buffer, rb->buffer, 1, &c);
        at += (p.size + 15) & ~uint64_t{15};
    }
    memory_barrier(F->cb);
    F->defer([&r, rb, total, line = std::move(line) + xfb_rec_parts(parts)]() mutable {
        if (rb->mapped) xfb_rec_write(r, line, rb->mapped, static_cast<uint32_t>(total));
        device().destroy_buffer(*rb);
    });
}
void xfb_rec_part(std::vector<XfbPart>& parts, const std::string& name, uint64_t addr, uint64_t size) {
    if (!addr || !size) return;
    size = std::min(size, kXfbRecPart) & ~uint64_t{3};
    const BufRef b = mirror_capture_on() ? mirror_capture_bind(addr, size, false) : resolve_buffer(addr, size);
    if (b.ok && b.buffer) parts.push_back({name, addr, std::min<uint64_t>(size, b.avail), b});
}

void xfb_rec_begin(uint64_t control) {
    XfbRec* r = xfb_rec();
    if (!r) return;
    r->control = control;
    r->on_now = r->bytes < kXfbRecMax && xfb_rec_pick(r->sections[control]++);
}
// Before a draw in a section. `from`: the control buffer a DrawTransformFeedback takes its count from (0: `count` vertices).
void xfb_rec_step(uint32_t count, uint64_t from) {
    XfbRec* r = xfb_rec();
    if (!r || !r->on_now || !g_xfb_active) return;
    end_pass();
    std::vector<XfbPart> parts;
    for (const int st : {static_cast<int>(kVertex), static_cast<int>(kGeometry)})
        for (int k = 0; k < 16; ++k) {
            const std::string n = std::string(st == kVertex ? "v" : "g");
            xfb_rec_part(parts, n + "ubo" + std::to_string(k), S.ubo[st][k].addr, std::min<uint64_t>(S.ubo[st][k].size, 2048));
            xfb_rec_part(parts, n + "ssbo" + std::to_string(k), S.ssbo[st][k].addr, r->sections[r->control] <= 2 ? S.ssbo[st][k].size : 0);
        }
    for (int k = 0; k < 16; ++k)
        if (S.stream[k].stride) xfb_rec_part(parts, "vb" + std::to_string(k), S.vtx[k].addr, S.vtx[k].size);
    if (from)
        if (const auto it = g_xfb_slot_of.find(from); it != g_xfb_slot_of.end() && g_xfb_counter)
            parts.push_back({"count", from, 4, BufRef{g_xfb_counter.buffer, static_cast<VkDeviceSize>(it->second) * kXfbSlotBytes, 4, false, true}});
    char b[200];
    std::snprintf(b, sizeof b, ",\"control\":%llu,\"count\":%u,\"from\":%llu,\"out\":%llu,\"outsize\":%llu,\"stride\":%u", static_cast<unsigned long long>(r->control), count,
                  static_cast<unsigned long long>(from), static_cast<unsigned long long>(S.xfb[0].addr), static_cast<unsigned long long>(S.xfb[0].size), S.stream[0].stride);
    r->buffers[S.xfb[0].addr] = S.xfb[0].size;
    xfb_rec_gpu(*r, xfb_rec_head("step") + b, std::move(parts));
}
// The section has ended (its counter is written).
void xfb_rec_end() {
    XfbRec* r = xfb_rec();
    if (!r || !r->on_now) return;
    r->on_now = false;
    end_pass();
    std::vector<XfbPart> parts;
    if (g_xfb_counter && g_xfb_slot_written[g_xfb_cur])
        parts.push_back({"count", r->control, 4, BufRef{g_xfb_counter.buffer, static_cast<VkDeviceSize>(g_xfb_cur) * kXfbSlotBytes, 4, false, true}});
    xfb_rec_part(parts, "out", S.xfb[0].addr, S.xfb[0].size);
    char b[64];
    std::snprintf(b, sizeof b, ",\"control\":%llu", static_cast<unsigned long long>(r->control));
    xfb_rec_gpu(*r, xfb_rec_head("out") + b, std::move(parts));
}
// begin_draw made everything ready for a draw outside a section.
void xfb_rec_draw(int mode) {
    XfbRec* r = xfb_rec();
    if (!r || g_xfb_active || r->buffers.empty() || r->bytes >= kXfbRecMax) return;
    int stream = -1;
    for (int k = 0; k < 16 && stream < 0; ++k)
        if (S.vtx[k].addr && S.stream[k].stride && r->buffers.count(S.vtx[k].addr)) stream = k;
    if (stream < 0 || !xfb_rec_pick(r->draws[S.vtx[stream].addr]++)) return;
    std::vector<XfbPart> parts;
    std::vector<uint8_t> data;
    for (int st = 0; st < 5; ++st)   // the game's own memory: the pass is open. Written by the CPU for this draw
        for (int k = 0; k < 16; ++k) {
            const uint64_t n = std::min<uint64_t>(S.ubo[st][k].size, 2048);
            const uint8_t* p = n && S.ubo[st][k].addr && S.stage[st] ? cpu_view(S.ubo[st][k].addr, n) : nullptr;
            if (!p) continue;
            parts.push_back({"ubo" + std::to_string(st) + "_" + std::to_string(k), S.ubo[st][k].addr, n, {}});
            const size_t at = data.size();
            data.resize(at + ((n + 15) & ~uint64_t{15}));
            std::memcpy(data.data() + at, p, n);
        }
    std::string tex;
    if (g_pl)
        for (const BindingDesc& d : g_pl->bindings) {
            if (d.type != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER) continue;
            char t[128];
            const Texture* tx = resolve_texture(d).tex;
            tex += std::string(tex.empty() ? "" : "; ") + (tx ? tex_desc(tx, t, sizeof t) : "none");
        }
    std::erase_if(tex, [](char c) { return c == '"' || c == '\\' || static_cast<unsigned char>(c) < 32; });
    char b[900];
    std::snprintf(b, sizeof b, ",\"vb\":%llu,\"stream\":%d,\"divisor\":%d,\"stride\":%u,\"mode\":%d,\"targets\":%u,\"extent\":[%u,%u],\"write_mask\":%u,\"blend\":[%u,%u,%u,%u],"
                  "\"viewport\":[%g,%g,%g,%g],\"scissor\":[%d,%d,%d,%d],\"discard\":%d,\"cull\":%u,\"tex\":\"",
                  static_cast<unsigned long long>(S.vtx[stream].addr), stream, S.stream[stream].divisor, S.stream[stream].stride, mode, P.ncolor, P.extent.width, P.extent.height,
                  g_pipe_key.write_mask[0], g_pipe_key.blend_enable[0], g_pipe_key.blend_src_rgb[0], g_pipe_key.blend_dst_rgb[0], g_pipe_key.blend_op_rgb[0],
                  S.vp[0][0], S.vp[0][1], S.vp[0][2], S.vp[0][3], S.sc[0][0], S.sc[0][1], S.sc[0][2], S.sc[0][3], S.rasterizer_discard ? 1 : 0, static_cast<uint32_t>(S.poly.cull_face));
    r->bytes += data.size();
    xfb_rec_write(*r, xfb_rec_head("draw") + b + tex + "\"" + xfb_rec_parts(parts), data.data(), static_cast<uint32_t>(data.size()));
}
void xfb_rec_skip(const char* why, uint64_t control) {
    XfbRec* r = xfb_rec();
    if (!r || r->bytes >= kXfbRecMax) return;
    static uint32_t n = 0;
    if (n++ > 20000) return;
    xfb_rec_write(*r, xfb_rec_head("skip") + ",\"in_section\":" + (g_xfb_active ? "1" : "0") + ",\"control\":" + std::to_string(control) + ",\"why\":\"" + why + "\"}", nullptr, 0);
}
