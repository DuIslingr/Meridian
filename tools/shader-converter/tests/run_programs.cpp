// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the programs of `spirv_harness --op-tests <folder>` on the GPU and compares what they leave in R0 to R3, bit by bit:
//   run_programs <folder> <vertex.spv>
// A program is a fragment shader that writes R0 to R3 to a 2x2 RGBA32F image: the first pixel counts, or for a name that begins with
// "quad_" R0 of all four. tests/run.sh builds and starts everything.
#include <vulkan/vulkan.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#define VK(call) do { const VkResult r_ = (call); if (r_ != VK_SUCCESS) { std::printf("%s: %d\n", #call, r_); std::exit(2); } } while (0)

static VkDevice g_dev;
static VkPhysicalDeviceMemoryProperties g_mem;

static std::vector<char> file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { std::printf("cannot read %s\n", path.c_str()); std::exit(2); }
    return {std::istreambuf_iterator<char>(f), {}};
}
static VkShaderModule module(const std::string& path) {
    const std::vector<char> code = file(path);
    std::vector<uint32_t> words(code.size() / 4);
    std::memcpy(words.data(), code.data(), words.size() * 4);
    const VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, words.size() * 4, words.data()};
    VkShaderModule m;
    VK(vkCreateShaderModule(g_dev, &ci, nullptr, &m));
    return m;
}
static VkDeviceMemory memory(const VkMemoryRequirements& need, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mem.memoryTypeCount; i++)
        if ((need.memoryTypeBits >> i & 1) && (g_mem.memoryTypes[i].propertyFlags & want) == want) {
            const VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, need.size, i};
            VkDeviceMemory m;
            VK(vkAllocateMemory(g_dev, &ai, nullptr, &m));
            return m;
        }
    std::printf("no memory type\n");
    std::exit(2);
}
static VkBuffer buffer(VkDeviceSize size, VkBufferUsageFlags usage, void** map) {
    const VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer b;
    VK(vkCreateBuffer(g_dev, &ci, nullptr, &b));
    VkMemoryRequirements need;
    vkGetBufferMemoryRequirements(g_dev, b, &need);
    const VkDeviceMemory m = memory(need, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK(vkBindBufferMemory(g_dev, b, m, 0));
    VK(vkMapMemory(g_dev, m, 0, size, 0, map));
    std::memset(*map, 0, size);
    return b;
}

int main(int argc, char** argv) {
    if (argc != 3) return std::printf("run_programs <folder> <vertex.spv>\n"), 2;
    const std::string dir = argv[1];
    const VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "run_programs", 1, nullptr, 0, VK_API_VERSION_1_3};
    const VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app, 0, nullptr, 0, nullptr};
    VkInstance inst;
    VK(vkCreateInstance(&ici, nullptr, &inst));
    uint32_t n = 1;
    VkPhysicalDevice gpu;
    if (vkEnumeratePhysicalDevices(inst, &n, &gpu) < 0 || !n) return std::printf("no GPU\n"), 2;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(gpu, &props);
    vkGetPhysicalDeviceMemoryProperties(gpu, &g_mem);
    std::printf("%s\n", props.deviceName);
    const float one = 1;
    const VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, 0, 1, &one};
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures f{};
    f.shaderFloat64 = f.shaderImageGatherExtended = f.fragmentStoresAndAtomics = VK_TRUE;
    const VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f13, 0, 1, &qci, 0, nullptr, 0, nullptr, &f};
    VK(vkCreateDevice(gpu, &dci, nullptr, &g_dev));
    VkQueue queue;
    vkGetDeviceQueue(g_dev, 0, 0, &queue);

    // set 0: the converter's support buffer and the pixel shader's c[0] (18 a stage behind it), zero but for
    // the descriptors of two storage buffers (address, size) at 0x110 and 0x120; set 1: its first two storage buffers (16 a stage)
    const VkDescriptorSetLayoutBinding binds[] = {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                  {19, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                  {16, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
                                                  {17, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}};
    const VkDescriptorSetLayoutCreateInfo lci[] = {{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, binds},
                                                   {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, binds + 2}};
    VkDescriptorSetLayout set_layouts[2];
    for (int k = 0; k < 2; ++k) VK(vkCreateDescriptorSetLayout(g_dev, &lci[k], nullptr, &set_layouts[k]));
    const VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 2, set_layouts, 0, nullptr};
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(g_dev, &plci, nullptr, &layout));
    const VkDescriptorPoolSize ps[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    const VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 2, 2, ps};
    VkDescriptorPool dpool;
    VK(vkCreateDescriptorPool(g_dev, &dpci, nullptr, &dpool));
    const VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, dpool, 2, set_layouts};
    VkDescriptorSet sets[2];
    VK(vkAllocateDescriptorSets(g_dev, &dai, sets));
    void *support, *constants, *storage, *storage2, *out;
    const VkDescriptorBufferInfo bi{buffer(4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &support), 0, 4096};
    const VkDescriptorBufferInfo ci{buffer(4096, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &constants), 0, 4096};
    const uint32_t descriptors[] = {0xfffffff4, 1, 64, 0, 0x104, 2, 64, 0};
    std::memcpy(static_cast<char*>(constants) + 0x110, descriptors, sizeof descriptors);
    const VkDescriptorBufferInfo si2{buffer(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &storage2), 0, 4096};
    const VkDescriptorBufferInfo si{buffer(4096, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &storage), 0, 4096};
    const VkWriteDescriptorSet w[] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &bi, nullptr},
                                      {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[0], 19, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ci, nullptr},
                                      {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[1], 16, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &si, nullptr},
                                      {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[1], 17, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &si2, nullptr}};
    vkUpdateDescriptorSets(g_dev, 4, w, 0, nullptr);
    const VkBuffer read = buffer(64, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &out);

    const VkFormat format = VK_FORMAT_R32G32B32A32_SFLOAT;
    const VkImageCreateInfo imci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, format, {2, 2, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                                 VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                 VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
    VkImage image;
    VK(vkCreateImage(g_dev, &imci, nullptr, &image));
    VkMemoryRequirements need;
    vkGetImageMemoryRequirements(g_dev, image, &need);
    VK(vkBindImageMemory(g_dev, image, memory(need, 0), 0));
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    const VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, image, VK_IMAGE_VIEW_TYPE_2D, format, {}, range};
    VkImageView view;
    VK(vkCreateImageView(g_dev, &vci, nullptr, &view));
    const VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, 0};
    VkCommandPool pool;
    VK(vkCreateCommandPool(g_dev, &cpci, nullptr, &pool));
    const VkShaderModule vertex = module(argv[2]);

    std::istringstream list([&] { const std::vector<char> t = file(dir + "/expected.txt"); return std::string(t.begin(), t.end()); }());
    std::string name, line;
    uint32_t want[4];
    int count = 0, failed = 0, row = 0;
    while (std::getline(list, line)) {
        ++row;
        if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
        std::istringstream words(line);
        if (!(words >> name >> std::hex >> want[0] >> want[1] >> want[2] >> want[3])) {
            std::fprintf(stderr, "expected.txt line %d is not a name and four values\n", row);
            return 1;
        }
        std::memset(storage, 0, 4096);
        std::memset(storage2, 0, 4096);
        const VkPipelineShaderStageCreateInfo stages[] = {
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vertex, "main", nullptr},
            {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, module(dir + "/" + name + ".spv"), "main", nullptr}};
        const VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        const VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        const VkViewport vp{0, 0, 2, 2, 0, 1};
        const VkRect2D area{{0, 0}, {2, 2}};
        const VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &vp, 1, &area};
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.lineWidth = 1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState att{};
        att.colorWriteMask = 15;
        const VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, nullptr, 0, VK_FALSE, VK_LOGIC_OP_COPY, 1, &att, {}};
        const VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, nullptr, 0, 1, &format, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
        const VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri, 0, 2, stages, &vi, &ia, nullptr, &vs, &rs, &ms, nullptr, &cb, nullptr, layout, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
        VkPipeline pipe;
        VK(vkCreateGraphicsPipelines(g_dev, VK_NULL_HANDLE, 1, &pci, nullptr, &pipe));

        const VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd;
        VK(vkAllocateCommandBuffers(g_dev, &cai, &cmd));
        const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        VK(vkBeginCommandBuffer(cmd, &begin));
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                               VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image, range};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        const VkRenderingAttachmentInfo ai{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, nullptr, view, VK_IMAGE_LAYOUT_GENERAL, VK_RESOLVE_MODE_NONE,
                                           VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, {}};
        const VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO, nullptr, 0, area, 1, 0, 1, &ai, nullptr, nullptr};
        vkCmdBeginRendering(cmd, &info);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, sets, 0, nullptr);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRendering(cmd);
        b.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT, b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        const VkBufferImageCopy copy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {2, 2, 1}};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, read, 1, &copy);
        VK(vkEndCommandBuffer(cmd));
        const VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
        VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
        VK(vkQueueWaitIdle(queue));
        // quad_: one value of each of the four pixels. The others: every pixel has the four values.
        const bool quad = name.starts_with("quad_");
        ++count;
        for (int pixel = 0; pixel < (quad ? 1 : 4); ++pixel) {
            uint32_t got[4];
            for (int k = 0; k < 4; ++k) std::memcpy(&got[k], static_cast<const uint32_t*>(out) + (quad ? k * 4 : pixel * 4 + k), 4);
            if (std::memcmp(got, want, 16) == 0) continue;
            ++failed;
            std::printf("FAIL %s, pixel %d: %08x %08x %08x %08x, not %08x %08x %08x %08x\n", name.c_str(), pixel, got[0], got[1], got[2], got[3], want[0], want[1], want[2], want[3]);
            break;
        }
    }
    std::printf("%d programs run, %d wrong\n", count, failed);
    return failed || !count;
}
