// exact_vkc_test — T12 gate. Plays the HOST program: it creates its own Vulkan
// instance and device (the engine never does), imports the device into
// vk_compute with vkc::import_device, and checks vfe::exact::Rasterizer:
//   1. CPU backend works without any device (and with a failed GPU init);
//   2. GPU backend (through vk_compute) is within 1/255 of the CPU backend, for
//      scale, phase and rotation, on every Vulkan device of the machine;
//   3. several batches (more cells than one batch holds) are consistent;
//   4. a too-small edge bound is detected and redone on the CPU (never silent);
//   5. coverage left in device memory can be READ BY ADDRESS by a consumer that
//      is not vk_compute (the Buffer-handle risk of docs/06): a plain-Vulkan
//      compute shader reads it through the 64-bit address.
// Exit 77 (SKIPPED) when there is no font, no shaders or no Vulkan 1.2 device.
#include "exact_gpu.hh"
#include "glyph_cells.hh"
#include "glyph_raster.hh"

#include "vkc/context.hh"
#include "vkc/device.hh"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace vfe;
using namespace vfe::proto;

static int g_fail = 0;
#define CHECK(cond, ...) do { if (!(cond)) { ++g_fail; std::fprintf(stderr, "FAILED %s:%d: %s -- ", __FILE__, __LINE__, #cond); std::fprintf(stderr, __VA_ARGS__); std::fprintf(stderr, "\n"); } } while (0)

struct DirReader : AssetReader {  // "shaders/x.spv" -> <dir>/x.spv
  std::string dir;
  bool fail = false;
  bool read(const char* path, std::vector<uint8_t>& out) override {
    if (fail) return false;
    const char* base = std::strrchr(path, '/');
    std::ifstream f(dir + "/" + (base ? base + 1 : path), std::ios::binary);
    if (!f) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return !out.empty();
  }
};

struct Diff { size_t px = 0, differing = 0; int maxAbs = 0; };
static void compare(const std::vector<std::vector<uint8_t>>& a, const std::vector<std::vector<uint8_t>>& b, Diff& d) {
  for (size_t i = 0; i < a.size(); ++i) {
    if (a[i].size() != b[i].size()) { d.differing += std::max(a[i].size(), b[i].size()); d.maxAbs = 255; continue; }
    for (size_t k = 0; k < a[i].size(); ++k) {
      ++d.px; const int e = std::abs((int)a[i][k] - (int)b[i][k]);
      if (e) ++d.differing;
      d.maxAbs = std::max(d.maxAbs, e);
    }
  }
}
// GPU vs CPU: never more than 1/255 apart, and only a sliver of pixels. The sliver grew with T22: at 1/2048 px
// a curve is cut into ~4x the pieces, so ~4x the float roundings can land on a different side of a level.
// With the parity kernels (the host enabled shaderInt64) the GPU result equals the CPU model byte for byte; the legacy
// kernels keep the older gate (within 1/255 in a handful of pixels).
static bool g_parity = false;
static bool withinGate(const Diff& d) { return g_parity ? d.differing == 0 : (d.maxAbs <= 1 && d.differing <= 12 + d.px / 2500); }

// ── the host's own Vulkan, plain API ────────────────────────────────────────
struct Host {
  VkInstance inst = VK_NULL_HANDLE; VkPhysicalDevice pd = VK_NULL_HANDLE; VkDevice dev = VK_NULL_HANDLE;
  uint32_t family = 0, queues = 1; VkQueue q0 = VK_NULL_HANDLE; bool bda = false, int64 = false; std::string name;
  VkPhysicalDeviceMemoryProperties mem{};
};

static bool g_legacy = false;   // --legacy: do not enable shaderInt64, so the engine uses its legacy kernels

static bool makeHostDevice(VkInstance inst, VkPhysicalDevice pd, Host& h) {
  VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(pd, &pr);
  if (pr.apiVersion < VK_API_VERSION_1_2) return false;
  uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
  std::vector<VkQueueFamilyProperties> qf(nq); vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf.data());
  uint32_t fam = UINT32_MAX;
  for (uint32_t i = 0; i < nq; ++i) if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { fam = i; break; }
  if (fam == UINT32_MAX) return false;
  VkPhysicalDeviceVulkan12Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have};
  vkGetPhysicalDeviceFeatures2(pd, &f2);
  if (!have.timelineSemaphore) return false;
  VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  f12.timelineSemaphore = VK_TRUE;
  f12.bufferDeviceAddress = have.bufferDeviceAddress ? VK_TRUE : VK_FALSE;
  const uint32_t count = qf[fam].queueCount >= 2 ? 2 : 1;
  const float prio[2] = {1.0f, 1.0f};
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = fam; qi.queueCount = count; qi.pQueuePriorities = prio;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  // shaderInt64 selects the flatten/area kernels that equal the CPU model bit for bit (the legacy kernels need none)
  VkPhysicalDeviceFeatures2 en{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
  en.features.shaderInt64 = (g_legacy || !f2.features.shaderInt64) ? VK_FALSE : VK_TRUE;
  h.int64 = en.features.shaderInt64 == VK_TRUE;
  di.pNext = &en; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
  if (vkCreateDevice(pd, &di, nullptr, &h.dev) != VK_SUCCESS) return false;
  h.inst = inst; h.pd = pd; h.family = fam; h.queues = count; h.bda = have.bufferDeviceAddress;
  h.name = pr.deviceName;
  vkGetDeviceQueue(h.dev, fam, 0, &h.q0);
  vkGetPhysicalDeviceMemoryProperties(pd, &h.mem);
  return true;
}

// Reads `words` 32-bit words at `address` with a compute shader of the host's own
// (not vk_compute): the consumer side of the device-address handoff.
static bool probeRead(Host& h, const std::string& spvDir, uint64_t address, uint32_t words, std::vector<uint32_t>& out) {
  std::ifstream f(spvDir + "/exact_probe_bda.spv", std::ios::binary);
  if (!f) return false;
  std::vector<char> code((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  si.codeSize = code.size(); si.pCode = (const uint32_t*)code.data();
  VkShaderModule mod; if (vkCreateShaderModule(h.dev, &si, nullptr, &mod) != VK_SUCCESS) return false;
  VkDescriptorSetLayoutBinding bd{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount = 1; li.pBindings = &bd;
  VkDescriptorSetLayout dsl; vkCreateDescriptorSetLayout(h.dev, &li, nullptr, &dsl);
  VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1; pli.pSetLayouts = &dsl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
  VkPipelineLayout pl; vkCreatePipelineLayout(h.dev, &pli, nullptr, &pl);
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
  ci.layout = pl;
  VkPipeline pipe; if (vkCreateComputePipelines(h.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &pipe) != VK_SUCCESS) return false;
  // output buffer, host visible
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = (VkDeviceSize)words * 4; bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  VkBuffer buf; vkCreateBuffer(h.dev, &bi, nullptr, &buf);
  VkMemoryRequirements mr; vkGetBufferMemoryRequirements(h.dev, buf, &mr);
  uint32_t mt = UINT32_MAX;
  for (uint32_t i = 0; i < h.mem.memoryTypeCount; ++i)
    if ((mr.memoryTypeBits & (1u << i)) && (h.mem.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) == (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { mt = i; break; }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; ai.allocationSize = mr.size; ai.memoryTypeIndex = mt;
  VkDeviceMemory mem; vkAllocateMemory(h.dev, &ai, nullptr, &mem); vkBindBufferMemory(h.dev, buf, mem, 0);
  void* map; vkMapMemory(h.dev, mem, 0, VK_WHOLE_SIZE, 0, &map);
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; dpi.maxSets = 1; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
  VkDescriptorPool dp; vkCreateDescriptorPool(h.dev, &dpi, nullptr, &dp);
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool = dp; dai.descriptorSetCount = 1; dai.pSetLayouts = &dsl;
  VkDescriptorSet ds; vkAllocateDescriptorSets(h.dev, &dai, &ds);
  VkDescriptorBufferInfo dbi{buf, 0, VK_WHOLE_SIZE};
  VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &dbi, nullptr};
  vkUpdateDescriptorSets(h.dev, 1, &wr, 0, nullptr);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.queueFamilyIndex = h.family;
  VkCommandPool cp; vkCreateCommandPool(h.dev, &cpi, nullptr, &cp);
  VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cai.commandPool = cp; cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; cai.commandBufferCount = 1;
  VkCommandBuffer cmd; vkAllocateCommandBuffers(h.dev, &cai, &cmd);
  VkCommandBufferBeginInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &cbi);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, nullptr);
  struct { uint64_t address; uint32_t wordCount, pad; } push{address, words, 0};
  vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &push);
  vkCmdDispatch(cmd, (words + 63) / 64, 1, 1);
  vkEndCommandBuffer(cmd);
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence fence; vkCreateFence(h.dev, &fi, nullptr, &fence);
  VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO}; sub.commandBufferCount = 1; sub.pCommandBuffers = &cmd;
  vkQueueSubmit(h.q0, 1, &sub, fence);
  const bool ok = vkWaitForFences(h.dev, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS;
  out.assign((const uint32_t*)map, (const uint32_t*)map + words);
  vkDestroyFence(h.dev, fence, nullptr); vkDestroyCommandPool(h.dev, cp, nullptr); vkDestroyDescriptorPool(h.dev, dp, nullptr);
  vkDestroyBuffer(h.dev, buf, nullptr); vkFreeMemory(h.dev, mem, nullptr); vkDestroyPipeline(h.dev, pipe, nullptr);
  vkDestroyPipelineLayout(h.dev, pl, nullptr); vkDestroyDescriptorSetLayout(h.dev, dsl, nullptr); vkDestroyShaderModule(h.dev, mod, nullptr);
  return ok;
}

struct Case { const char* name; double deg; int size; double fx, fy; };

static void cellsFor(const std::vector<Glyph>& gl, const Case& cs, double upem, std::vector<Cell>& cells) {
  cells.clear();
  for (const Glyph& g : gl) cells.push_back(cellFor(g, (double)cs.size / upem, cs.deg * M_PI / 180.0, cs.fx, cs.fy));
}

int main(int argc, char** argv) {
  std::string fontPath, spvDir;
  bool bench = false;
#ifdef VFE_SPV_DIR
  spvDir = VFE_SPV_DIR;
#endif
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--font" && i + 1 < argc) fontPath = argv[++i]; else if (a == "--spv" && i + 1 < argc) spvDir = argv[++i]; else if (a == "--bench") bench = true; else if (a == "--legacy") g_legacy = true;
  }
  std::ifstream ff(fontPath, std::ios::binary);
  if (fontPath.empty() || !ff) { std::printf("SKIPPED: font not found\n"); return 77; }
  if (!std::ifstream(spvDir + "/exact_flatten_vkc.spv")) { std::printf("SKIPPED: shaders not built in %s\n", spvDir.c_str()); return 77; }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
  sfnt::Font font; std::string err;
  if (!sfnt::Font::parse(bytes.data(), bytes.size(), 0, font, &err)) { std::fprintf(stderr, "font: %s\n", err.c_str()); return 1; }
  const double upem = font.unitsPerEm();
  const auto cps = utf8cps("Hamburgefonstiv ÁÉÍÖñ&@gQ%$ƒ");

  const Case cases[] = {{"scale", 0, 12, 0, 0}, {"scale", 0, 24, 0, 0}, {"scale", 0, 120, 0, 0}, {"phase 1/3", 0, 24, 1.0 / 3, 0},
                        {"rot 15", 15, 24, 0.25, 0.5}, {"rot 45", 45, 24, 0.25, 0.5}, {"rot 90", 90, 24, 0, 0}, {"rot 45", 45, 120, 0.1, 0.9}};

  // ── 1. CPU backend, no device at all ─────────────────────────────────────
  {
    exact::Rasterizer r;
    CHECK(r.backend() == exact::Rasterizer::Backend::Cpu, "a fresh rasterizer is on the CPU");
    std::string why;
    DirReader bad; bad.dir = spvDir; bad.fail = true;
    CHECK(!r.initGpu(nullptr, bad, &why) && !why.empty(), "initGpu without a device must refuse with a reason");
    CHECK(r.backend() == exact::Rasterizer::Backend::Cpu, "still CPU after a refused init");
    std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, 24, g)) gl.push_back(std::move(g)); }
    std::vector<Cell> cells; cellsFor(gl, cases[1], upem, cells);
    std::vector<std::vector<uint8_t>> out;
    CHECK(r.rasterize(cells, out, &why), "CPU rasterize: %s", why.c_str());
    size_t differ = 0;
    for (size_t i = 0; i < cells.size(); ++i) {
      std::vector<uint8_t> ref; std::vector<AreaEdge> sc; std::vector<int32_t> acc;
      exact::rasterize(*cells[i].segs, cells[i].xf, cells[i].w, cells[i].h, ref, acc, sc);
      differ += ref != out[i];
    }
    CHECK(differ == 0, "CPU backend equals the CPU model (%zu cells differ)", differ);
    CHECK(!r.deviceOutputAvailable(), "no device output on the CPU backend");
    std::printf("[CPU backend] %zu cells, %zu differ from the model; stats cpuBatches=%llu\n", cells.size(), differ, (unsigned long long)r.stats().cpuBatches);
  }

  // ── host Vulkan ──────────────────────────────────────────────────────────
  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_2; ai.pApplicationName = "exact_vkc_test";
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst;
  if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) { std::printf("SKIPPED: no Vulkan instance\n"); return g_fail ? 1 : 77; }
  uint32_t np = 0; vkEnumeratePhysicalDevices(inst, &np, nullptr);
  std::vector<VkPhysicalDevice> pds(np); vkEnumeratePhysicalDevices(inst, &np, pds.data());
  int ran = 0;
  for (VkPhysicalDevice pd : pds) {
    Host h;
    if (!makeHostDevice(inst, pd, h)) continue;
    g_parity = h.int64;
    std::printf("\n#### device: %s (host queues %u, bufferDeviceAddress %s, shaderInt64 %s)\n", h.name.c_str(), h.queues, h.bda ? "yes" : "no", h.int64 ? "yes" : "no");
    vkc::ExternalDevice ext;
    ext.get_instance_proc_addr = reinterpret_cast<void*>(vkGetInstanceProcAddr);
    ext.instance = inst; ext.physical_device = pd; ext.device = h.dev;
    ext.queue_family = h.family; ext.queue_index = h.queues - 1;
    ext.buffer_device_address = h.bda;
    ext.int64 = h.int64;
    ext.cache_dir = "-";
    std::vector<vkc::Advisory> adv;
    auto imp = vkc::import_device(ext, &adv);
    if (!imp.ok()) { std::printf("  import_device refused: %s (skipping this device)\n", imp.status().message.c_str()); vkDestroyDevice(h.dev, nullptr); continue; }
    ++ran;
    {
      vkc::Device& vd = *imp.value();
      DirReader rd; rd.dir = spvDir;
      exact::Rasterizer gpu, cpu;
      std::string why;
      const bool gpuOk = gpu.initGpu(&vd, rd, &why);
      CHECK(gpuOk, "initGpu: %s", why.c_str());
      if (!gpuOk) { std::printf("  initGpu failed: %s\n", why.c_str()); continue; }
      CHECK(gpu.backend() == exact::Rasterizer::Backend::Gpu, "GPU backend after init");
      CHECK(gpu.deviceOutputAvailable() == h.bda, "device output matches bufferDeviceAddress");

      // 2. GPU within the gate of the CPU backend
      for (const Case& cs : cases) {
        std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, cs.size, g)) gl.push_back(std::move(g)); }
        std::vector<Cell> cells; cellsFor(gl, cs, upem, cells);
        std::vector<std::vector<uint8_t>> a, b;
        CHECK(gpu.rasterize(cells, a, &why), "GPU rasterize: %s", why.c_str());
        CHECK(cpu.rasterize(cells, b, &why), "CPU rasterize: %s", why.c_str());
        Diff d; compare(a, b, d);
        std::printf("  [%-9s %5.1f deg %3d px] %zu cells, %zu px: GPU vs CPU differing %zu, max %d/255\n", cs.name, cs.deg, cs.size, cells.size(), d.px, d.differing, d.maxAbs);
        CHECK(withinGate(d), "GPU vs CPU gate (%s %d px)", cs.name, cs.size);
      }
      CHECK(gpu.stats().overflowFallbacks == 0, "no overflow with the normal bound (%llu)", (unsigned long long)gpu.stats().overflowFallbacks);

      // 3. more cells than one batch holds: 4000 cells of 120 px (needs several batches)
      {
        std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, 120, g)) gl.push_back(std::move(g)); }
        std::vector<Cell> cells;
        for (int i = 0; i < 4000; ++i) cells.push_back(cellFor(gl[(size_t)i % gl.size()], 120.0 / upem, (i % 9) * 0.3, (i % 7) / 7.0, (i % 5) / 5.0));
        std::vector<std::vector<uint8_t>> a, b;
        const uint64_t before = gpu.stats().gpuBatches;
        CHECK(gpu.rasterize(cells, a, &why), "GPU many: %s", why.c_str());
        const uint64_t batches = gpu.stats().gpuBatches - before;
        CHECK(cpu.rasterize(cells, b, &why), "CPU many: %s", why.c_str());
        Diff d; compare(a, b, d);
        std::printf("  [4000 cells 120 px] %llu GPU batches, %zu px: differing %zu, max %d/255\n", (unsigned long long)batches, d.px, d.differing, d.maxAbs);
        CHECK(batches > 1, "expected several batches, got %llu", (unsigned long long)batches);
        CHECK(withinGate(d), "multi-batch gate");
      }

      // 4. overflow is detected and redone on the CPU: bytes equal the CPU's exactly
      {
        std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, 24, g)) gl.push_back(std::move(g)); }
        std::vector<Cell> cells; cellsFor(gl, cases[1], upem, cells);
        exact::Rasterizer small;
        CHECK(small.initGpu(&vd, rd, &why), "second init: %s", why.c_str());
        small.setEdgeBoundScaleForTest(0.25f);
        std::vector<std::vector<uint8_t>> a, b;
        CHECK(small.rasterize(cells, a, &why), "overflow run: %s", why.c_str());
        CHECK(cpu.rasterize(cells, b, &why), "CPU: %s", why.c_str());
        CHECK(small.stats().overflowFallbacks >= 1, "the overflow must be detected (%llu)", (unsigned long long)small.stats().overflowFallbacks);
        CHECK(a == b, "an overflowed batch must give exactly the CPU's bytes");
        std::printf("  [forced overflow] fallbacks=%llu, bytes equal to the CPU backend: %s\n", (unsigned long long)small.stats().overflowFallbacks, a == b ? "yes" : "NO");
        small.setEdgeBoundScaleForTest(1.0f);
        std::vector<std::vector<uint8_t>> c;
        CHECK(small.rasterize(cells, c, &why), "run after overflow: %s", why.c_str());
        Diff d; compare(c, b, d);
        CHECK(withinGate(d), "after an overflow the accumulator must be clean (next batch correct)");
      }


      // 5. T22 curve cache: registered glyphs are uploaded once; the bytes are exactly those of an uncached call,
      //    a second call uploads no curves, and a full table degrades to per-call upload (counted, never wrong).
      {
        std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, 24, g)) gl.push_back(std::move(g)); }
        std::vector<Cell> cells; cellsFor(gl, cases[5], upem, cells);   // a rotation: matrix-dependent flattening
        exact::Rasterizer cr;
        CHECK(cr.initGpu(&vd, rd, &why), "cache init: %s", why.c_str());
        std::vector<const std::vector<exact::Seg>*> ptrs; for (auto& g : gl) ptrs.push_back(&g.unitSegs);
        const auto ids = cr.registerGlyphs(ptrs, &why);
        bool allIds = true; for (auto id : ids) allIds &= id != exact::kNoGlyph;
        CHECK(allIds, "every glyph must get an id: %s", why.c_str());
        std::vector<Cell> cached = cells;
        for (size_t i = 0; i < cached.size(); ++i) cached[i].glyph = ids[i % ids.size()];
        std::vector<std::vector<uint8_t>> plain, viaCache, cpuOut;
        CHECK(cr.rasterize(cells, plain, &why), "uncached: %s", why.c_str());
        const auto s0 = cr.stats();
        CHECK(cr.rasterize(cached, viaCache, &why), "cached: %s", why.c_str());
        const auto s1 = cr.stats();
        CHECK(plain == viaCache, "cached curves must give exactly the bytes of an uncached call");
        CHECK(s1.cachedCells - s0.cachedCells == cells.size() && s1.uploadedCells == s0.uploadedCells, "a cached call must upload no curves (cached %llu, uploaded %llu)",
              (unsigned long long)(s1.cachedCells - s0.cachedCells), (unsigned long long)(s1.uploadedCells - s0.uploadedCells));
        CHECK(cpu.rasterize(cached, cpuOut, &why), "CPU with ids: %s", why.c_str());
        Diff d; compare(viaCache, cpuOut, d);
        CHECK(withinGate(d), "cached GPU vs CPU gate");
        // the per-scale edge count is reused across rotations/translations: results stay within the gate, and the
        // reused count must not push a batch into the overflow path
        for (int ci : {4, 5, 6}) {
          std::vector<Cell> rc; cellsFor(gl, cases[ci], upem, rc);
          for (size_t i = 0; i < rc.size(); ++i) rc[i].glyph = ids[i];
          std::vector<std::vector<uint8_t>> ga, gb;
          CHECK(cr.rasterize(rc, ga, &why) && cpu.rasterize(rc, gb, &why), "rotated cached run: %s", why.c_str());
          Diff dr; compare(ga, gb, dr);
          CHECK(withinGate(dr), "cached GPU vs CPU gate (%s)", cases[ci].name);
        }
        CHECK(cr.stats().overflowFallbacks == 0, "reusing an edge count across rotations must not overflow (%llu)", (unsigned long long)cr.stats().overflowFallbacks);
        // a stale id (curve count changed) is not trusted: the cell uploads its curves
        std::vector<Cell> stale = cached; std::vector<exact::Seg> shorter(gl[0].unitSegs.begin(), gl[0].unitSegs.end() - 1);
        stale[0].segs = &shorter;
        std::vector<std::vector<uint8_t>> so, sc;
        CHECK(cr.rasterize(stale, so, &why) && cpu.rasterize(stale, sc, &why), "stale-id run: %s", why.c_str());
        Diff d2; compare(so, sc, d2);
        CHECK(withinGate(d2), "a cell whose curve count no longer matches its id must still be correct");
        // fill the table: ids stop, the cells still work
        std::vector<const std::vector<exact::Seg>*> many(2000, &gl[0].unitSegs);
        uint64_t refused = 0; for (int k = 0; k < 400 && !refused; ++k) { cr.registerGlyphs(many, nullptr); refused = cr.stats().cacheFull; }
        CHECK(refused > 0, "the curve table must report being full");
        std::vector<std::vector<uint8_t>> afterFull;
        CHECK(cr.rasterize(cached, afterFull, &why), "after the table filled: %s", why.c_str());
        CHECK(afterFull == plain, "a full table must not change a single byte of cells that are already cached");
        std::printf("  [curve cache] %zu glyphs registered once; cached call uploaded 0 curves, bytes equal to the uncached call: %s; table-full reported: %s\n", gl.size(), plain == viaCache ? "yes" : "NO", refused ? "yes" : "NO");
      }

      // 6. T26 overlapping contours: the GPU accumulates signed area and counts a shared part twice; cells flagged
      //    `overlaps` are redone by the CPU model, which unites the contours first. Two integer rectangles make the
      //    right answer unambiguous (every pixel is 0 or 255), and the flag is the only difference between the runs.
      {
        auto rectSegs = [](float x0, float y0, float x1, float y1) {
          std::vector<exact::Seg> v(4);
          const float P[5][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}, {x0, y0}};
          for (int i = 0; i < 4; ++i) { v[i].kind = exact::kLine; v[i].p[0][0] = P[i][0]; v[i].p[0][1] = P[i][1]; v[i].p[1][0] = P[i + 1][0]; v[i].p[1][1] = P[i + 1][1]; }
          return v;
        };
        std::vector<exact::Seg> two = rectSegs(10, 10, 60.5f, 50), b = rectSegs(40, 30.5f, 90, 80);
        two.insert(two.end(), b.begin(), b.end());
        // exact union coverage of pixel (x,y) by inclusion-exclusion of two rectangles
        auto ov1 = [](double a0, double a1, double b0, double b1) { return std::max(0.0, std::min(a1, b1) - std::max(a0, b0)); };
        auto want255 = [&](int x, int y) {
          const double A = ov1(10, 60.5, x, x + 1) * ov1(10, 50, y, y + 1), B = ov1(40, 90, x, x + 1) * ov1(30.5, 80, y, y + 1);
          const double I = ov1(40, 60.5, x, x + 1) * ov1(30.5, 50, y, y + 1);
          return 255.0 * (A + B - I);
        };
        exact::Rasterizer r;
        CHECK(r.initGpu(&vd, rd, &why), "overlap init: %s", why.c_str());
        Cell flagged; flagged.segs = &two; flagged.w = 100; flagged.h = 100; flagged.overlaps = true;
        Cell plain = flagged; plain.overlaps = false;
        std::vector<std::vector<uint8_t>> cf, cp2;
        CHECK(r.rasterize({flagged}, cf, &why) && r.rasterize({plain}, cp2, &why), "overlap rasterize: %s", why.c_str());
        int wrongFlag = 0, wrongPlain = 0;
        for (int y = 0; y < 100; ++y) for (int x = 0; x < 100; ++x) {
          const double want = want255(x, y);
          wrongFlag += std::fabs((double)cf[0][(size_t)y * 100 + x] - want) > 1.0;
          wrongPlain += std::fabs((double)cp2[0][(size_t)y * 100 + x] - want) > 1.0;
        }
        std::printf("  [overlap] two overlapping rectangles: flagged cell wrong pixels %d, unflagged (GPU as is) %d; cells redone by the CPU model: %llu\n",
                    wrongFlag, wrongPlain, (unsigned long long)r.stats().overlapCells);
        CHECK(wrongFlag == 0, "a flagged overlapping cell must be exact (%d wrong pixels)", wrongFlag);
        CHECK(r.stats().overlapCells >= 1, "the overlap redo must be counted");
        CHECK(wrongPlain > 0, "the test must be able to tell: without the flag the GPU result must be wrong somewhere");
        // device output path
        exact::DeviceCoverage dc;
        std::string why2;
        if (r.rasterizeDevice({flagged}, dc, &why2)) CHECK(dc.cells.size() == 1, "device overlap result missing");
      }

      if (bench) {
        std::printf("  -- wall ms per call of Rasterizer::rasterize (bytes back in host memory; median of 7 after 2 warm-ups), matrix: rot 20 deg\n");
        std::printf("  %6s %5s | %9s %11s %9s %11s | %s\n", "glyphs", "px", "GPU(vkc)", "GPU no-read", "CPU", "GPU cached", "batches");
        for (int size : {12, 24, 120}) {
          std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, size, g)) gl.push_back(std::move(g)); }
          for (int n : {100, 1000, 5000}) {
            std::vector<Cell> cells;
            for (int i = 0; i < n; ++i) cells.push_back(cellFor(gl[(size_t)i % gl.size()], (double)size / upem, 20.0 * M_PI / 180.0, (i % 7) / 7.0, (i % 5) / 5.0));
            auto timeWith = [&](exact::Rasterizer& r, const std::vector<Cell>& cs) {
              std::vector<double> t; std::vector<std::vector<uint8_t>> out;
              for (int rep = 0; rep < 9; ++rep) {
                const auto t0 = std::chrono::steady_clock::now();
                r.rasterize(cs, out, &why);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (rep >= 2) t.push_back(ms);
              }
              std::sort(t.begin(), t.end()); return t[t.size() / 2];
            };
            auto time = [&](exact::Rasterizer& r) { return timeWith(r, cells); };
            const uint64_t b0 = gpu.stats().gpuBatches;
            const auto s0 = gpu.stats();
            const double g = time(gpu);
            const auto s1 = gpu.stats();
            const uint64_t nb = (s1.gpuBatches - b0) / 9;
            std::printf("    phases per call (ms): plan %.2f, upload %.2f, gpu submit+wait %.2f, read %.2f\n",
                        (s1.msPlan - s0.msPlan) / 9, (s1.msUpload - s0.msUpload) / 9, (s1.msGpu - s0.msGpu) / 9, (s1.msRead - s0.msRead) / 9);
            const double c = time(cpu);
            // T22: same call with the glyphs' curves already on the GPU.
            std::vector<const std::vector<exact::Seg>*> ptrs; for (auto& g : gl) ptrs.push_back(&g.unitSegs);
            exact::Rasterizer cr; std::vector<Cell> cc = cells;
            double gc = -1;
            if (cr.initGpu(&vd, rd, &why)) {
              const auto ids = cr.registerGlyphs(ptrs, &why);
              for (size_t i = 0; i < cc.size(); ++i) cc[i].glyph = ids[i % ids.size()];
              const auto u0 = cr.stats();
              gc = timeWith(cr, cc);
              const auto u1 = cr.stats();
              std::printf("    cached curves: plan %.2f, upload %.2f, gpu %.2f, read %.2f ms per call\n", (u1.msPlan - u0.msPlan) / 9, (u1.msUpload - u0.msUpload) / 9, (u1.msGpu - u0.msGpu) / 9, (u1.msRead - u0.msRead) / 9);
            }
            // Same work but the bytes stay in device memory (what a GPU consumer uses): no readback.
            double dv = -1;
            if (h.bda && nb == 1) {
              std::vector<double> t; exact::DeviceCoverage dc;
              for (int rep = 0; rep < 9; ++rep) {
                const auto t0 = std::chrono::steady_clock::now();
                gpu.rasterizeDevice(cells, dc, &why);
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (rep >= 2) t.push_back(ms);
              }
              std::sort(t.begin(), t.end()); dv = t[t.size() / 2];
            }
            if (dv >= 0) std::printf("  %6d %5d | %9.2f %11.2f %9.2f %11.2f | %llu\n", n, size, g, dv, c, gc, (unsigned long long)nb);
            else std::printf("  %6d %5d | %9.2f %11s %9.2f %11.2f | %llu\n", n, size, g, "(batches)", c, gc, (unsigned long long)nb);
          }
        }
      }

      // 5. device-address handoff to a consumer that is not vk_compute
      if (h.bda) {
        std::vector<Glyph> gl; for (uint32_t cp : cps) { Glyph g; if (buildGlyph(font, cp, 24, g)) gl.push_back(std::move(g)); }
        std::vector<Cell> cells; cellsFor(gl, cases[4], upem, cells);
        exact::DeviceCoverage dc;
        CHECK(gpu.rasterizeDevice(cells, dc, &why), "rasterizeDevice: %s", why.c_str());
        std::vector<uint32_t> words;
        const uint32_t nw = (uint32_t)((dc.bytes + 3) / 4);
        CHECK(probeRead(h, spvDir, dc.address, nw, words), "the consumer's shader could not run");
        std::vector<std::vector<uint8_t>> host;
        CHECK(gpu.rasterize(cells, host, &why), "host output: %s", why.c_str());
        size_t differ = 0, total = 0;
        const uint8_t* raw = (const uint8_t*)words.data();
        for (size_t i = 0; i < cells.size() && i < dc.cells.size(); ++i) {
          const auto& cr = dc.cells[i];
          for (uint32_t y = 0; y < cr.h; ++y) for (uint32_t x = 0; x < cr.w; ++x) {
            ++total; differ += raw[cr.offset + (size_t)y * cr.stride + x] != host[i][(size_t)y * cr.w + x];
          }
        }
        std::printf("  [device address] address 0x%llx, %zu bytes read by a plain-Vulkan shader, %zu of %zu differ from the host output\n",
                    (unsigned long long)dc.address, dc.bytes, differ, total);
        CHECK(total > 0 && differ == 0, "the consumer must read exactly what vk_compute wrote");
      } else {
        std::printf("  [device address] skipped: this device has no bufferDeviceAddress\n");
      }
    }
    vkDeviceWaitIdle(h.dev);
    imp = vkc::Result<std::unique_ptr<vkc::Device>>(vkc::Status{});
    vkDestroyDevice(h.dev, nullptr);
  }
  if (ran == 0) { std::printf("SKIPPED: no Vulkan 1.2 device that vk_compute accepts\n"); return g_fail ? 1 : 77; }
  if (g_fail) { std::printf("%d check(s) FAILED\n", g_fail); return 1; }
  std::printf("\nall checks passed on %d device(s)\n", ran);
  return 0;
}
