// SPDX-License-Identifier: GPL-3.0-or-later
// Internal interfaces of the Vulkan side of the NVN back end (render thread only). Modules:
//   nvn_gpu.cpp          the Gpu singleton: device access, render thread, submission slots, timeline, deferred destruction, uploads
//   nvn_gpu_pool.cpp     memory pools imported as Vulkan memory, GPU address -> VkBuffer
//   nvn_gpu_texture.cpp  texture images, uploads, views, samplers, layout tracking
//   nvn_replay.cpp       command list interpreter (state, passes, draws, clears, copies)
//   nvn_pipeline.cpp     pipeline layouts, graphics/compute pipelines, descriptor sets
//   nvn_present.cpp      window texture -> swapchain
// Everything declared here must be called on the render thread (gpu::on_render_thread()) unless it says otherwise.
#pragma once
#include <memory>
#include <atomic>
#include <cstdint>
#include <functional>
#include <source_location>
#include <string>
#include <vector>

#include <volk.h>

#include "nxrt/gfx.h"
#include "nvn_present_pass.h"

namespace nxrt::extras { class OutputPass; }
#include "nvn_core.h"
#include "nvn_gpu.h"

namespace nxrt {
class FrameLimiter;
}

namespace nxrt::nvn::be::gpu {

bool on_render_thread();
void flush_caches();              // writes the pipeline cache and the last new keys of the key file to disk now
gfx::Device& device();
VkDevice vkdev();

struct Counters {
    std::atomic<uint64_t> submits{0}, lists_replayed{0}, draws{0}, draws_skipped{0}, dispatches{0}, clears{0}, copies{0}, presents{0};
    std::atomic<uint64_t> aligned_vertex_copies{0};   // vertex buffers not aligned to their components
    std::atomic<uint64_t> passes{0}, pass_breaks{0}, pipelines_created{0}, pipeline_cache_hits{0}, descriptor_sets{0};
    std::atomic<uint64_t> textures_same{0}, textures_unchanged{0}, textures_created{0}, texture_uploads{0}, texture_loads_saved{0}, texture_upload_bytes{0}, bc7_transcodes{0}, textures_failed{0};
    std::atomic<uint64_t> pools_imported{0}, unresolved_addresses{0}, unsupported_ops{0}, submit_replay_ns{0}, gpu_busy_ns{0};
};
Counters& counters();
Counters* counters_if();   // null before the GPU is up
// An operation the back end does not implement was skipped: logged the first time per name, counted for the report.
void note_unsupported(const char* what);
std::string unsupported_report();

// Whether Vulkan accepts the viewport on a GPU with these limits.
inline bool viewport_in_limits(const VkViewport& v, const VkPhysicalDeviceLimits& l) {
    const float lo = l.viewportBoundsRange[0], hi = l.viewportBoundsRange[1];
    const float h = v.height < 0 ? -v.height : v.height;     // a negative height turns the picture upside down
    const float y0 = v.height < 0 ? v.y + v.height : v.y;
    return v.width > 0 && v.width <= static_cast<float>(l.maxViewportDimensions[0]) && h <= static_cast<float>(l.maxViewportDimensions[1]) &&
           v.x >= lo && v.x + v.width <= hi && y0 >= lo && y0 + h <= hi;
}
// Hands the submissions recorded so far to the GPU ([nvn] submit_batch keeps them back). Call before a queue operation that must come after
// them: the present, sparse binds.
void submit_recorded();
// Always pass the prefix to end_frame and report the submit result. A separate
// present still uses the timeline even when no draw commands were merged.
bool take_batch_for_present(std::vector<VkCommandBuffer>* cmds, gfx::Renderer::SubmitPrefix* p);
void present_batch_done(const gfx::Renderer::SubmitPrefix& p, bool merged, VkImage present_img);
// Runs fn on the render thread and waits for it. From the render thread itself it just calls fn.
void run_on_render_thread(const std::function<void()>& fn);
// Test and one-shot hook: runs fn(Frame&) on the render thread with a fresh command buffer, submits it and waits for the GPU.
// Returns the serial of the submission.
uint64_t run_frame_sync(const std::function<void(struct Frame&)>& fn);
// Render thread: runs fn(Frame&) as a submission of its own, not waited for.
void submit_here(const std::function<void(struct Frame&)>& fn);
uint64_t submit_frame_for_test(const std::function<void(struct Frame&)>& fn);   // recorded and submitted, not waited for
// Brings the Vulkan layer up on a device without touching the NVN entry points (tests of nvn_gpu_*.cpp).
bool init_for_test(gfx::Device& dev, gfx::Renderer* renderer = nullptr);
void shutdown_for_test();

// ---- the recording context of one submission ---------------------------------------------------------------------------
struct UploadAlloc {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    uint8_t* ptr = nullptr;       // host pointer to the allocation (host visible, coherent)
    VkDeviceSize size = 0;
    explicit operator bool() const { return buffer != VK_NULL_HANDLE; }
};

struct Frame {
    VkCommandBuffer cb = VK_NULL_HANDLE;
    uint64_t serial = 0;          // the timeline value this submission signals when the GPU has run it
    void* slot = nullptr;         // nvn_gpu.cpp: the submission slot (command pool, descriptor pools, upload memory)
    // Host-visible memory valid until the submission has completed: small per-draw data (support buffer, driver constants,
    // inline uniform data). align is a power of two.
    UploadAlloc upload(VkDeviceSize size, VkDeviceSize align);
    // A staging buffer for texture data (own buffer when large). Freed when the submission has completed.
    UploadAlloc staging(VkDeviceSize size);
    // A staging buffer somebody else made and filled (background texture preparation): freed like the ones above when the submission has completed.
    UploadAlloc adopt_staging(gfx::Buffer b);
    // Runs fn on the render thread after the submission has completed on the GPU (and, for objects the replay used, no
    // later submission can still be using them if they were last used in this one).
    void defer(std::function<void()> fn);
    // [nvn] tex_prologue: a command buffer that goes to the queue right before this submission's current one (opened on first use). First
    // uploads of textures no command of the submission has touched yet are recorded here, so the replay need not end a render pass for them.
    VkCommandBuffer prologue();
    // A descriptor set of this submission's pool (freed when the slot is reused). Null on failure.
    VkDescriptorSet alloc_set(VkDescriptorSetLayout layout);
};

// [nvn] split_draws = N: at a pass boundary the replay hands the commands recorded so far to the GPU and goes on in a new command buffer
// (nvn_replay.cpp end_pass), so the GPU starts on the frame's early passes while the replay still records the rest. The last part signals the
// submission's serial. False: nothing was handed over (splitting off, or the queue refused).
bool split_flush(Frame& f);
// Destruction: fn runs once every submission made so far (and the one being recorded) has completed.
void defer_destroy(std::function<void()> fn);
// Drain completed work after idling the GPU. The recording in progress is still live (render thread only).
void flush_deferred_destroys();
uint64_t completed_serial();      // cached timeline value; call poll_completed() for a fresh read
uint64_t poll_completed();
uint64_t current_serial();        // the serial of the submission being recorded (or the last one)

// ---- GPU pass profiler ([prof] gpu_passes = true, needs the frame trace) --------------------------------------------------------------
// Writes a GPU timestamp after everything recorded so far; the time since the previous stamp of the submission becomes a trace event
// `gp:<label>` (arg = draws or 0). No-ops when the profiler is off.
bool gpass_on();
void gpass_stamp(Frame& f, const char* label, uint32_t arg = 0);

// ---- barriers ---------------------------------------------------------------------------------------------------------------
void image_barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkImageAspectFlags aspect,
                   uint32_t base_level, uint32_t level_count, uint32_t base_layer, uint32_t layer_count);
// True when [nvn] early_fragment_tests patched this fragment shader with hardware EarlyFragmentTests / EarlyAndLateFragmentTestsAMD.
bool early_fragment_tests_patched(const std::string& fs_hash);

// vkCmdBlitImage into an image of `format`. RADV cannot blit into a combined depth-stencil format and does not say so: a region with both aspects
// writes nothing (found by B2recomp, 9acfba44). There the copy goes through a compute shader (record_depth_scale); elsewhere one blit per aspect.
void blit_image(Frame& f, VkImage src, VkImageLayout src_layout, VkImage dst, VkImageLayout dst_layout, VkFormat format, uint32_t count,
                const VkImageBlit* regions, VkFilter filter);
// Whether blit_image can write an image of this format.
bool can_blit_to(VkFormat format);
// All commands before, all commands after, all memory (used after passes, dispatches, copies and fills).
void memory_barrier(VkCommandBuffer cb);
// Vulkan-spec-legal in-pass memory barrier (graphics stages only + BY_REGION_BIT): keeps dynamic rendering pass open.
void memory_barrier_in_pass(VkCommandBuffer cb);
// Narrow transfer barriers for vkCmdUpdateBuffer (do_write_memory) to avoid full ALL_COMMANDS->ALL_COMMANDS stalls.
void transfer_pre_barrier(VkCommandBuffer cb);
void transfer_post_barrier(VkCommandBuffer cb);
uint64_t staging_overflow_count();
// [nvn] pass_barriers = tracked (S38): image_barrier derives its stage and access masks from the two layouts instead of all commands and
// all memory. Set by the replay for each submission; any thread may record image barriers, so it is an atomic.
void set_narrow_barriers(bool on);

// ---- pools ---------------------------------------------------------------------------------------------------------------
struct BufRef {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceSize avail = 0;       // bytes from offset to the end of the pool buffer
    bool ok = false;
    bool snapped = false;
};
// The buffer and offset of `size` bytes at a GPU address. When the address is in no pool (or size runs past the pool), ok is
// false and the buffer is the dummy buffer (a zeroed 64 KiB buffer) so the draw can go on; this is logged once per address.
BufRef resolve_buffer(uint64_t gpu_address, uint64_t size, std::source_location from = std::source_location::current());
// The same for a command that is no draw or dispatch binding (copies, fills, updates, indirect arguments, texel buffers). With [nvn]
// pool_unshared it gets the pool's copy (snapped): a write goes back to the pool after the submission, and note_gpu_write must not be called
// for it. Otherwise resolve_buffer.
BufRef resolve_command(uint64_t gpu_address, uint64_t size, bool write, std::source_location from = std::source_location::current());
// Bytes a command of f reads once (a texture's storage). With pool_unshared: uploaded, or the copy while a result there is on its way.
BufRef resolve_storage_read(Frame& f, uint64_t gpu_address, uint64_t size, std::source_location from = std::source_location::current());
bool pools_unshared();
// Bytes the CPU can read from a GPU address on, to the end of its pool (0: in no pool). Never imports the pool: with pool_unshared an import
// makes every later capture wait for the GPU.
uint64_t pool_bytes_from(uint64_t gpu_address);
// Game memory that may be gone (the game may give a pool back once it saw its fence): zeros, or nothing, then; no fault.
bool pool_bytes_read(void* dst, const void* pool, size_t n);
bool pool_bytes_write(void* pool, const void* src, size_t n);
void wb_apply(uint64_t done);             // [nvn] pool_unshared: results of finished submissions into the pools (read_completed calls it)
void writeback_expect(uint64_t serial);   // ... and one to look after: applied as soon as it has run, also when nobody asks (nvn_gpu.cpp)
// Plan the entire transfer before recording commands that reference a temporary buffer.
struct PoolCopyRegion {
    VkBuffer buffer;
    VkBufferCopy region;
    bool snapped = false;             // the pool's copy, not the pool
};
std::vector<PoolCopyRegion> plan_pool_copy(uint64_t addr, uint64_t bytes, BufRef first, bool to_pool,
                                     const std::function<BufRef(uint64_t, uint64_t)>& resolve);
VkBuffer dummy_buffer();
// The last 32 bytes of the dummy buffer hold the default of an unset vertex attribute: float (0,0,0,1) and integer (0,0,0,1).
constexpr VkDeviceSize kDummyAttrFloatOffset = 65504, kDummyAttrIntOffset = 65520;
uint64_t pool_imports();          // statistics
// Called from destroy_pool_gpu on the render thread.
void pool_gpu_destroy(PoolGpu* p);
void pool_shutdown();             // destroys every imported pool still alive and the dummy buffer (device idle)
// Device-local copies of pool pages (S38, [nvn] pool_mirror). resolve_read is resolve_buffer for data draws only read (vertex and index
// buffers, uniform blocks): it gives the device-local copy when every page of the range is current there, else the pool. The replay calls
// note_gpu_write for every range a command may write in pool memory (true: a copied page there went stale, so bindings must be made again),
// and mirror_begin_submit before anything else of a submission (it records the copies of the pages draws wanted; on = this submission may
// read copies).
bool mirror_enabled();
bool pool_copies_possible();                // the device has memory of its own for copies of the pools (an integrated GPU has not)
enum ReadUse { kReadVertex = 0, kReadIndex = 1, kReadUniform = 2, kReadVertexInst = 3 };
enum WriteUse { kWriteStorage = 0, kWriteXfb = 1, kWriteImageCopy = 2, kWriteUpdate = 3, kWriteFill = 4, kWriteCopy = 5 };
BufRef resolve_read(uint64_t gpu_address, uint64_t size, int use);
// The device-local copy of [gpu_address, +size) for the compute shadows (nvn_replay.cpp): its chunk and offset (buf null: no copy for it, or the
// range spans two chunks), and whether the copy holds the pool's bytes right now. Call it before note_gpu_write invalidates the range.
struct MirrorSpan { VkBuffer buf = VK_NULL_HANDLE; VkDeviceSize offset = 0; bool valid = false; VkDeviceSize avail = 0; };   // avail: bytes to the chunk's end
MirrorSpan mirror_span(uint64_t gpu_address, uint64_t size);
// The GPU wrote the same bytes of the range into the pool and into its copy (a shadow's result): the pages wholly inside the range hold the
// pool's bytes again and are tracked again (unless hot or banned), so the next dispatch reads them from video memory.
void mirror_span_written(uint64_t gpu_address, uint64_t size);
// The compute bindings that use the copy directly (nvn_replay.cpp): records into cb the copies, from the pool, of the pages of the range the
// copy does not hold, and tracks them like the copies of mirror_begin_submit. The caller orders earlier writes to the pool before cb's copies
// and the copies before their readers. True when every page of the range is valid in the copy afterwards; false (nothing or only part of it
// copied) when a page is hot, banned or cannot be tracked, or the range has no copy. *bytes (optional) receives the bytes copied.
bool mirror_fill(VkCommandBuffer cb, uint64_t gpu_address, uint64_t size, uint64_t* bytes);
bool note_gpu_write(uint64_t gpu_address, uint64_t size, int use);
void mirror_begin_submit(Frame& f, bool on);
void pool_recording_dropped();   // the submission being recorded is thrown away: the pages it was to copy are copied again
void mirror_end_submit();   // [nvn] mirror_cpu_snapshot: no submission is recorded any more (snapshots need one)
void mirror_destroy(PoolGpu* p);
// [nvn] mirror_capture (nvn_gpu_pool.cpp): every GPU access to a mirrored pool goes through its copy, filled from submit-time captures
bool mirror_capture_on();
BufRef mirror_capture_bind(uint64_t gpu_address, uint64_t size, bool write, bool gfx_no_wb = false, bool is_vertex = false);
// Log only: a mesh shape blended on the GPU ([nvn] shape_vs) lies there; a CPU write to its pages from now on is counted.
void mirror_note_shape(uint64_t gpu_address, uint64_t size);
void mirror_capture_update(VkCommandBuffer cb, uint64_t gpu_address, const void* data, uint32_t size);
void mirror_capture_begin(Frame& f);
std::shared_ptr<void> mirror_capture_take();          // game thread, in the submit call (null: no submit-time capture)
void mirror_capture_set(std::shared_ptr<void> cap);   // render thread: the capture of the submission about to start
void mirror_capture_end(VkCommandBuffer cb);
uint64_t mirror_capture_no_chunk_escapes();           // render thread: cumulative kEscNoChunk escape counter
bool vram_is_tight();                                 // the video memory is nearly used up, as of the last sample ([nvn] vram_step_down)
bool relieve_memory(int step);                         // Device::set_memory_relief; step 1 waits for the GPU first (nvn_gpu.cpp)
bool mirror_bring_back();                               // a part that had to go to system memory: made again in video memory by the next draw
void test_mirror_limit(int64_t bytes);                  // tests: the limit of the copies (-1: the real one)
size_t test_mirror_host_parts();
uint64_t mirror_trim(uint64_t need, uint32_t idle_s);   // gives back parts of the pool copies unused for idle_s seconds; the bytes freed
void vram_sample();                                   // thread-safe: reads the budget, at most twice a second
bool reserve_drop();                                  // frees the pool copies' chunks made ahead; true when there were some
uint64_t mirror_room();                               // bytes the pool copies may still take
void vram_log_periodic();                             // thread-safe: periodic VRAM + pool copy usage log line
uint64_t staging_overflow_count();                    // render thread: upload overflow allocations since start

// ---- compute results held in the pool copy (nvn_gpu_pool.cpp, "compute out") ----------------------------------------------------
// A dispatch that binds the pool copy directly (nvn_replay.cpp, compute shadows) writes its result there: the range is "out" until the
// copy-back to the pool. [nvn] compute_out_lazy (default on): at the end of a submission a result is not copied back but held in the
// copy, its pages guarded (nxrt/write_watch.h: the CPU's first access waits for an on-demand copy, out_fetch); draws read it from the copy
// (resolve_read), and the other GPU readers of the pool get it copied back first (out_flush). Results in pages the CPU has read before
// (a guard fault or nvnMemoryPool/BufferInvalidateMappedRange) are copied back at the end of the submission, as without the option.
// Off: every result goes back at the end of its submission, and before any command other than a dispatch, a state change or a barrier.
// Render thread unless noted.
bool out_lazy();
bool out_any();                                                    // any thread (a hint)
// The direct binding [addr, +size) at (mbuf, moff) of the copy was written (host: the pool's buffer). True: the same range was out already.
bool out_add(uint64_t addr, VkDeviceSize size, VkBuffer mbuf, VkDeviceSize moff, const BufRef& host);
// The same range is out: its place in the copy.
bool out_exact(uint64_t addr, VkDeviceSize size, VkBuffer* buf, VkDeviceSize* off);
// Some page of [addr, +size) holds a result that is newer in the copy than in the pool.
bool out_overlaps(uint64_t addr, uint64_t size);
// Moves whenever the held results change: out_overlaps' answer for a range is the same while it stays (rt agent, notes/rt.md).
uint64_t out_gen();
// No result held now in [addr, +size) was added since out_gen() was `gen`, given none was there then (false when the log of additions does
// not reach back to `gen`). Render thread.
bool out_clear_since(uint64_t addr, uint64_t size, uint64_t gen);
// resolve_read would bind the copy for [addr, +size) (every page current there).
bool out_servable(uint64_t addr, uint64_t size);
// Why results went back (the stats line): the end of a submission, or the GPU reader of the pool that needed them.
enum OutWhy {
    kOutGpuReader = 0,      // unspecified reader
    kOutSubmitEnd,          // end of the submission (CPU-read pages, not guardable, or compute_out_lazy off)
    kOutMirrorOff,          // a submission without pool copies (gpuperf A/B off window)
    kOutDispatch,           // a compute binding over a held result that cannot bind the copy (overlapping ranges, no copy, shadow)
    kOutDrawBuffer,         // a vertex, index or uniform buffer the copy cannot serve (two chunks, unaligned uniform ...)
    kOutStorageXfb,         // a storage or feedback buffer of a draw the copy cannot serve
    kOutIndirect,           // indirect or feedback-draw arguments the copy cannot serve
    kOutBufferWrite,        // a command writing pool memory over a held result (clear, copy destination, uniform update, report)
    kOutBufferRead,         // a buffer copy or buffer-texture copy reading a held result the copy cannot serve
    kOutTexture,            // a texture upload reading a held result
    kOutEvent,              // an event signal over a held result
    kOutOther,              // anything else (feedback begin/end, ops without an address)
    kOutWhyCount
};
// Records into cb (outside any pass) the copy-back of every result sharing a page with [addr, +size) (size UINT64_MAX: all), with the
// barriers around it. Returns the bytes.
uint64_t out_flush(VkCommandBuffer cb, uint64_t addr, uint64_t size, int why);
// The end of a submission's recording (serial): each result written in it is held (guarded) or copied back.
void out_end_submit(VkCommandBuffer cb, uint64_t serial);
// Any thread: the CPU will read [addr, +size) (nvnMemoryPool/BufferInvalidateMappedRange; a guard fault calls it too): results held
// there are copied back now (waiting for the GPU), and later results there go back at the end of their submission.
void out_fetch(uint64_t addr, uint64_t size, bool by_fault);
uint64_t out_bytes_total();                                        // bytes copied back so far (statistics)
void out_reset();                                                  // replay shutdown: drops every entry (guards off)

// ---- textures --------------------------------------------------------------------------------------------------------------
// What a binding site needs to see of a texture.
struct ViewRequest {
    VkImageViewType type = VK_IMAGE_VIEW_TYPE_2D;     // the shader's image dimension (from the SPIR-V binding)
    bool depth_compare = false;
    uint32_t base_level = 0, level_count = 0;         // 0 = all levels from base
    uint32_t base_layer = 0, layer_count = 0;         // 0 = all layers from base
    VkFormat format = VK_FORMAT_UNDEFINED;            // UNDEFINED: the image's own format
    VkComponentMapping swizzle = {};                  // identity when all IDENTITY
    bool depth_aspect = true;                         // depth/stencil images: sample depth (true) or stencil (false)
    uint8_t component = 0;                            // the shader's sampled type: 0 unknown, 1 float, 2 sint, 3 uint (raw-bit aliases of 32-bit formats)
};
// Creates the VkImage if needed and returns it (null when the format cannot be created: logged once; callers then bind
// the dummy). Does not upload.
TexGpu* tex_gpu(Texture* t);
// Was this texture rendered into by the GPU (a render target)? A sampler that wraps (REPEAT) around one reads the opposite edge
// at the border, and the screen-space passes that do it flicker there (HANDOVER 90), so the back end clamps those. Not one that only copies
// filled, out of buffers or out of textures of that kind: that is how a game loads a picture, and a tiled one repeats.
bool tex_gpu_rendered(Texture* t);
bool tex_gpu_newer(Texture* t);         // the GPU wrote the image in any way, copies included, since the CPU last wrote the storage
// tex_gpu for a texture about to be a render target: an image made now gets the resolution scale when the texture qualifies ([gfx]
// render_scale). tex_gpu_scaled makes the image at a given scale (a copy of a scaled target). Both return the existing image if there is one.
TexGpu* tex_gpu_attachment(Texture* t);
TexGpu* tex_gpu_scaled(Texture* t, float scale);
float render_scale();                                   // [gfx] render_scale (1 until known)
float render_scale_live();                              // active scene-side scale (1 until known)
float output_scale_live();                              // active output-side scale (1 until known)
uint32_t quality_output_height_live();                  // [upscale] render_quality output height (0 if unset/console)
bool render_quality_bypass_live();                      // true while live render_quality is in 1.0x in-engine bypass
bool has_scaled_textures();                             // true while any live TexGpu has scale != 1.0f
bool render_quality_live_supported_impl();
bool set_render_quality_live_impl(int out_h, const char* quality_key);
bool set_render_quality_bypass_live_impl();
uint64_t render_quality_applied_epoch_impl();
void apply_pending_render_quality();                    // render thread, at frame boundary (after present)
// Pure helper shared by attachment_scale() and unit tests to decide the resolution scale of a target texture.
float compute_attachment_scale(int width, int height, int target, int flags, bool compressed, int block_w, int block_h,
                               float scene, float out, int out_min, int min_w, bool quality_set, int quality_out_h);
float tex_scale(Texture* t);                            // the image size over the NVN size (1 for most textures)
VkExtent3D tex_image_extent(Texture* t, uint32_t level = 0);   // the image's own size (tex_extent times tex_scale)
// The scale a render target should have: its own when it was brought back to 1 for good, else the render scale when it qualifies.
float tex_scale_wanted(Texture* t);
bool tex_scale_fixed(Texture* t);                       // tex_rescale cannot change it (kept at 1 for good, or a format that has no scale)
// Remakes the image at scale `to`, content blitted over (a render target made unscaled, storage use, a pass mixing scales, or live
// resolution changes). When `block_future` is true and `to == 1.0f`, going to 1 is for good (storage image / incompatible pass).
// No render pass open.
bool tex_rescale(Texture* t, Frame& f, float to, const char* why, bool block_future = false);
// Remakes an 8-bit RGBA UNORM render target as float16 (content blitted over), so it keeps HDR highlights above 1. No render pass open.
bool tex_promote_float(Texture* t, Frame& f, const char* why);
// An RGB9E5 texture gets an image the GPU can render to, when RGB9E5 itself is not one. True when the image was remade.
bool tex_make_renderable(Texture* t, Frame& f);
void test_no_rgb9e5_targets(bool on);
// Records an upload when the texture's memory was not yet uploaded or the CPU wrote it since (and the GPU did not render it).
// Must be called with no render pass open on `f.cb`. Leaves the image in SHADER_READ_ONLY_OPTIMAL after an upload.
void tex_ensure_current(Texture* t, Frame& f);
bool tex_wants_loading(Texture* t);       // tex_ensure_current would load it from the storage, or look at the storage
bool tex_view_ready(Texture* t, VkFormat fmt);          // false: views in that format need tex_make_viewable first (tex_ensure_current does it too)
bool tex_lists_view(Texture* t, VkFormat fmt);          // the image's own format, its sRGB / UNORM partner or a raw 32-bit one
void tex_make_viewable(Texture* t, Frame& f);           // outside a rendering pass
// Instead of tex_ensure_current, before a command that writes every texel of level 0: true when that is all there is, so nothing has to be loaded.
bool tex_overwritten(Texture* t);
// Before a pass draws into t for the first time: what the game put into its storage is loaded, because the pass may cover a part of it only.
void tex_load_target(Texture* t, Frame& f);
// Memory that recorded commands write as plain memory (not storage buffers of draws). `running`: the newest submission that writes there and is not
// known to have run (0: none). `lately`: one of the last few did, so something may have read the bytes too early.
void note_storage_write(uint64_t addr, uint64_t size, uint64_t serial);
struct StorageWrites { uint64_t running = 0; bool lately = false; };
StorageWrites storage_writes(uint64_t addr, uint64_t size);
StorageWrites storage_writes(const Texture* t, uint64_t at = 0, uint64_t len = ~0ull);     // of a part of its storage; through the mappings of a virtual pool
void tex_mark_copied(Texture* t);        // a copy wrote it and the memory behind it alike
void tex_recording_done(bool dropped);   // render thread: the commands recorded so far were submitted, or thrown away
uint64_t tex_recording_id();                          // of what is being recorded now
bool tex_recording_was_dropped(uint64_t id);
// tex_note_early: t was just uploaded although no draw uses it yet. tex_confirm_early, before a draw looks at cpu_dirty: hashes the storage of such
// a texture once; true (and cpu_dirty set) when the game has written it since.
void tex_note_early(Texture* t);
bool tex_confirm_early(Texture* t);
void tex_poll_cpu_writes();   // start of a submission: textures of coherent pools whose pages the CPU wrote become dirty (nvn_gpu_texture.cpp)
// Moves the whole image to `layout` (no-op if already there). Call with no render pass open.
void tex_transition(Texture* t, Frame& f, VkImageLayout layout);
// nvn_pipeline.cpp: tex_transition moves t to `layout`. A texture leaving its sampled layout is looked at again by the next draw that
// samples through a pool array (pool_textures_to_prepare).
void pool_note_layout(Texture* t, VkImageLayout layout);
// nvn_pipeline.cpp: t's image and views were remade (tex_rescale) or released: the pool arrays write the ids it sits at again.
void pool_texture_remade(Texture* t);
bool pool_shows(const Texture* t);        // registered in a texture pool that a bindless shader used lately
VkImageLayout tex_layout(Texture* t);
// The texture has been (or is about to be) written by the GPU: no more uploads from memory until the CPU writes it.
void tex_before_gpu_copy(Texture* t);      // before a copy into it: an image shared by content (tex_same) becomes its own
uint64_t tex_drop_kept();                  // frees the images kept for textures that move (tex_same); returns their bytes
void tex_mark_loaded(Texture* t, Texture* from);     // tex_mark_gpu_written for a copy, out of a buffer (from: null) or a texture
void tex_mark_gpu_written(Texture* t, bool whole = false);   // whole: the write may have covered all of it
// The GPU has been writing it in each of the last few presents. False: what is drawn into it now may never be drawn again.
bool tex_drawn_steadily(Texture* t);
// The picture in t was begun anew: a clear, a copy, a first draw that does not blend. tex_kept_adding: nothing of that kind for some frames, so
// what is blended into it now stays (paint, footprints, uncovered maps): a draw left out would be missing for good.
void tex_note_fresh(Texture* t);
// Everything it held before is gone: cleared whole, or drawn over by a pass whose draws may reach all of it (tex_drop_covered).
void tex_note_covered(Texture* t);
bool tex_kept_adding(Texture* t);
void tex_sparse_before_copy(Texture* t, uint32_t layer, uint32_t level);   // a sparse texture: bind the mapped tiles a copy writes
VkImage tex_image(Texture* t);
VkFormat tex_vk_format(Texture* t);
VkImageAspectFlags tex_aspect(Texture* t);
VkExtent3D tex_extent(Texture* t, uint32_t level = 0);
uint32_t tex_levels(Texture* t);
uint32_t tex_samples(Texture* t);        // 1 without multisampling
uint32_t tex_layers(Texture* t);
bool tex_is_depth(Texture* t);
bool tex_copy_source_ok(Texture* t);   // the image exists, holds content, is single-sampled and can be a copy source
bool tex_copy_dest_ok(Texture* t);     // the image exists, is single-sampled and can be a copy destination
// Sampled image view for a binding (cached). Null when impossible (the caller binds the dummy view).
VkImageView tex_sampled_view(Texture* t, const ViewRequest& req);
// Single-level, single-layer (or all layers when layer_count > 1) view for use as an attachment.
VkImageView tex_attachment_view(Texture* t, uint32_t level, uint32_t layer, uint32_t layer_count, VkFormat view_format, bool keep_format = false);
// The format colour attachments of this texture are rendered through (integer 32-bit formats as their float alias).
VkFormat tex_attachment_format(Texture* t, VkFormat view_format, bool keep_format = false);
// The Vulkan format a colour attachment in this NVN format is drawn through: with red and blue where the console has them.
VkFormat tex_drawn_format(const FormatInfo& f);
bool tex_is_attachment(Texture* t);          // the image can be rendered to (colour, depth or stencil attachment usage)
// The image can be bound as a storage image (created with NVN_TEXTURE_FLAGS_IMAGE).
bool tex_has_storage(Texture* t);
// The image was created with VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT (can be sampled in-place while bound as a colour attachment).
bool tex_has_feedback_loop(Texture* t);
VkFormat tex_storage_format(Texture* t, VkFormat requested);   // the view format a storage binding uses: the UNORM partner of an sRGB image
// The layout a texture is sampled in: SHADER_READ_ONLY_OPTIMAL, or DEPTH_STENCIL_READ_ONLY_OPTIMAL for depth and stencil formats (so
// the same layout serves a depth texture that is also the read-only depth attachment of the pass).
VkImageLayout tex_sampled_layout(Texture* t);
// A BUFFER-target texture as a texel buffer view over the pool buffer that holds its texels (the VkBuffer storage buffers and CPU writes
// use, so the view always sees current data). `view` = the texture pool entry's view (format) or null; component = the shader's sampled
// type (0 any, 1 float, 2 sint, 3 uint: a float read of a 32-bit integer format reads the raw bits); shader_format = the storage image
// format the SPIR-V declares (UNDEFINED: the texture's own). Null when impossible (the caller logs and leaves the dummy).
// *gpu_address / *bytes receive the range viewed (for gpu_wrote). Views are kept until their pool's buffer is destroyed.
VkBufferView tex_buffer_view(Texture* t, const TextureViewInfo* view, int component, VkFormat shader_format, bool storage,
                             uint64_t* gpu_address = nullptr, uint64_t* bytes = nullptr, VkFormat* format = nullptr,
                             bool* on_copy = nullptr);   // on_copy: the view is of the pool's copy (resolve_command)
// make_buffer_view: a cached texel buffer view (null when Vulkan refuses it, remembered).
VkBufferView make_buffer_view(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range, VkFormat format);
// forget_buffer_views: drop (and destroy once the GPU is done) the cached views of a buffer about to be destroyed.
void forget_buffer_views(VkBuffer buffer);
// Destroys the texel buffer views over `buffer` (pool_gpu_destroy, before the buffer goes).
void buffer_views_forget(VkBuffer buffer);
// A texel buffer view of `format` over the zeroed dummy buffer, for texel buffer descriptors that cannot be resolved.
VkBufferView dummy_buffer_view(VkFormat format, bool storage);
// A 1x1 storage image view in GENERAL layout for descriptors that cannot be resolved (UNDEFINED format: RGBA8 UNORM).
VkImageView dummy_storage_view(VkImageViewType type, VkFormat format);
// A UNORM (non-sRGB) view of the whole texture for the present pass.
VkImageView tex_present_view(Texture* t);
// The same view with the texture's colour decoded to scene-linear: an 8-bit image is display-referred (the console blits its
// bytes unchanged), so the HDR output path, whose source is scene-linear, reads it through the sRGB view. A float image is
// already linear and gets the plain view. False when the image has neither an sRGB partner nor a float format.
VkImageView tex_present_view_linear(Texture* t, bool* decoded);
// Dummy 1x1 views used when a binding cannot be resolved: black texture of the requested type.
VkImageView dummy_view(VkImageViewType type, bool depth_compare);
VkImageView dummy_view(VkImageViewType type, bool depth_compare, int component);
VkSampler dummy_sampler();
// The display settings and the upscaler's mip bias that sampler_for works into a sampler (nxrt/gfx_tuning.h). Whoever keeps an answer of
// sampler_for keeps the tuning it was made with, and asks again when sampler_tuning() differs.
struct SamplerTuning {
    int aniso = 0;
    float bias = 0.0f, up_bias = 0.0f;
    bool operator==(const SamplerTuning&) const = default;
};
SamplerTuning sampler_tuning();
// Sampler for the NVN sampler state (cached forever). Never null.
VkSampler sampler_for(const SamplerInfo& s);
// Where a view's swizzle moves the border colour's channels too (DeviceFeatures::border_swizzled): the sampler's colour with its channels placed so that
// they come out as the game gave them. False: nothing to change. After DXVK's swizzleBorderColor (src/dxvk/dxvk_sampler.cpp, zlib).
bool border_for_view(SamplerInfo& s, const VkComponentMapping& swizzle);
// For tests: the sampler the replay binds for sampler `id` of a pool, from its copy of the pool. A null pool empties the replay's copies.
VkSampler replay_pool_sampler(SamplerPool* sp, uint32_t id);
// Buffer <-> image copies with the NVN conventions (used by the replay for CopyBufferToTexture etc.).
// Debug: the content of level 0 / layer 0 of a texture the GPU has written, as a PNG (HDR values squashed with x / (1 + x), integer
// formats show their low bytes as colour) and its per-channel statistics. Render thread; waits for the GPU. False: not dumpable.
bool dump_texture(Texture* t, const std::string& png_path, std::string* stats);
// Debug: records, into the frame being replayed, a copy of level 0 / layer 0 of the texture (no pass may be open) and keeps it until
// snapshot_flush(): returns an index (-1: not copyable). The staging buffer lives until its file is written.
int snapshot_record(Texture* t, Frame& f);
struct TraceSnap { int index; int draw; std::string name; std::string desc; };
// After GPU completion, enqueue the new readbacks and service a slice of pending writes. Drain before device teardown.
void snapshot_flush(std::vector<TraceSnap>& ready, bool drain);
// [nvn] trace_dump_tex = <dir>: writes the data prepare_texture builds for t (raw blocks of every level and layer) as t<id>.bin with a t<id>.txt describing it, once per texture.
void trace_dump_prepared(Texture* t, const std::string& dir);
int snapshot_record_raw(Texture* t, Frame& f);   // block-compressed level 0 as the GPU holds it; snapshot_flush writes the bytes
void tex_destroy(TexGpu* g);      // render thread
uint64_t tex_drop_covered(uint32_t idle);       // render thread: images of targets that newer targets cover (nvn_gpu_texture.cpp)
void tex_drop_covered_soon();       // at the end of this frame: an allocation can fail in the middle of a draw that holds images
void tex_drop_covered_when_tight(); // render thread, once per present
void tex_retry_failed();          // render thread, once per present
void tex_release(Texture* t);     // render thread: a finalized texture gives up its image, and with the last owner every finalized one drawn through it
void tex_shutdown();              // frees samplers and dummy resources (device idle)
// Image formats chosen: bool descriptor for tests and logs
struct TexStats { uint64_t images = 0, uploads = 0, upload_bytes = 0, transcodes = 0, failed = 0; };
TexStats tex_stats();

// ---- replay (nvn_replay.cpp) ----------------------------------------------------------------------------------------------
// Called by nvn_gpu.cpp inside a submission: begin_submit resets per-submit tracking, replay_lists interprets the lists in
// order (state persists across lists and submissions), end_submit ends the open render pass and emits the closing barrier.
void replay_begin_submit(Frame& f, uint64_t queue = 0);
void replay_queue_gone(uint64_t queue);
void replay_lists(Frame& f, const std::vector<Ref<CmdList>>& lists);
void replay_end_submit(Frame& f);
void replay_abort_submit();     // after a recording threw (its command buffer is discarded)
void replay_request_trace();      // trace the next whole presented frame (any thread)
void replay_request_trace_span(int count);   // trace the next `count` presented frames (any thread)
void replay_shutdown();           // destroys pipelines and layouts (render thread, device idle)

// ---- shared facts (nvn_gpu.cpp) ----------------------------------------------------------------------------------------
int window_origin_mode();
int depth_mode();
gfx::Renderer* renderer();
FrameLimiter* limiter();
PresentPass* present_pass();
Ref<Texture> take_scene_depth(int* out_depth_mode);
bool take_scene_camera(float out_vp[16], bool consume = true);
extras::OutputPass* output_pass();
bool keep_aspect();

// After a traced frame ([nvn] trace_frame): dumps the targets it drew to (PNG next to the log: trace_<texture id>_<format>.png) and logs their statistics.
void trace_dump_targets();

// ---- present -----------------------------------------------------------------------------------------------------------
void present_on_render_thread(Window* w, int index, bool again = false);   // again: present_again (not counted as a game present)
void present_again();

}  // namespace nxrt::nvn::be::gpu
