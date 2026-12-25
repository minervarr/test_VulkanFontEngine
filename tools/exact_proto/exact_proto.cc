// exact_proto — T11 prototype of "algorithm A" (docs/06): glyph curves in their
// own units + any affine matrix -> exact coverage, flattened and accumulated on
// the GPU. Measures what the design asked for:
//   * bytes against the Sharp path (matrix = scale + translate),
//   * absolute error against a double-precision reference (rotations),
//   * GPU ms per frame on every Vulkan device, for 100/1000/5000 glyphs at
//     12/24/120 px, and the CPU model's time for the same load.
//
// Standalone on purpose: it creates its own Vulkan device (a compute queue),
// it does not use vk_compute (that is T12). Debug/inspection tool, not product.
//
//   exact_proto --font FILE --spv DIR [--gpu N|all] [--check] [--bench] [--text STR]
#include "exact_cov.hh"
#include "glyph_cells.hh"
#include "../fidelity/ref_cov.hh"
#include "glyph_outline.hh"
#include "glyph_raster.hh"
#include "raster_tuning.hh"
#include "outline_walk.hh"
#include "sfnt.hh"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace vfe;
using namespace vfe::proto;
using Clock = std::chrono::steady_clock;
static double msSince(Clock::time_point t) {
  return std::chrono::duration<double, std::milli>(Clock::now() - t).count();
}

#define VK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) { \
  std::fprintf(stderr, "Vulkan error %d at %s:%d: %s\n", (int)r_, __FILE__, __LINE__, #call); std::exit(2); } } while (0)

// ── Double precision reference ──────────────────────────────────────────────
//
// Same decomposition as areaAccumulateEdge but in double and with unquantized
// accumulators, over curves split so finely (1/4096 px) that flattening is not
// a factor. Self-checked on shapes with known exact areas before it is used.

static bool selfTestRef() {
  // A 2.5 x 1.5 px rectangle at (0.25, 0.5): exact coverages are products of overlaps.
  std::vector<exact::Seg> r(4);
  const float P[5][2] = {{0.25f, 0.5f}, {2.75f, 0.5f}, {2.75f, 2.0f}, {0.25f, 2.0f}, {0.25f, 0.5f}};
  for (int i = 0; i < 4; ++i) { r[i].kind = exact::kLine; r[i].p[0][0] = P[i][0]; r[i].p[0][1] = P[i][1]; r[i].p[1][0] = P[i + 1][0]; r[i].p[1][1] = P[i + 1][1]; }
  Cell c; c.segs = &r; c.w = 3; c.h = 2;
  std::vector<double> cov; refCoverage(c, cov);
  // x overlaps: .75, 1, .75 ; y overlaps: row0 .5, row1 1.
  const double ox[3] = {0.75, 1.0, 0.75}, oy[2] = {0.5, 1.0};
  double worst = 0;
  for (int y = 0; y < 2; ++y) for (int x = 0; x < 3; ++x)
    worst = std::max(worst, std::fabs(cov[y * 3 + x] - 255.0 * ox[x] * oy[y]));
  std::printf("reference self-test (rectangle with known areas): worst error %.3g /255\n", worst);
  return worst < 1e-9;
}

// ── Vulkan ──────────────────────────────────────────────────────────────────

struct Gpu {
  VkInstance inst = VK_NULL_HANDLE;
  VkPhysicalDevice phys = VK_NULL_HANDLE;
  VkDevice dev = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t family = 0;
  VkPhysicalDeviceMemoryProperties mem{};
  float tsPeriod = 1.0f;
  uint32_t tsBits = 0;
  std::string name;

  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkQueryPool qp = VK_NULL_HANDLE;

  struct Buf { VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void* map = nullptr; VkDeviceSize size = 0; };
  Buf edges, edgeCell, cells, acc, cov, segs, ctr, indirect, xf, readCov, readCtr;

  VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
  VkDescriptorPool dpool = VK_NULL_HANDLE;
  VkDescriptorSet dset = VK_NULL_HANDLE;
  VkPipelineLayout pl = VK_NULL_HANDLE;
  VkPipeline pFlatten = VK_NULL_HANDLE, pFinal = VK_NULL_HANDLE, pArea = VK_NULL_HANDLE, pResolve = VK_NULL_HANDLE;
  bool ok = false;
};

// Per-batch budgets (same order as GlyphBaker's).
static constexpr uint32_t kMaxEdges = 1u << 20;
static constexpr uint32_t kMaxCells = 8192;
static constexpr uint32_t kMaxSegs = 1u << 18;
static constexpr uint32_t kAccInts = 24u << 20;
static constexpr uint32_t kCovBytes = 48u << 20;

static uint32_t findMem(const Gpu& g, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid = 0) {
  for (uint32_t i = 0; i < g.mem.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (g.mem.memoryTypes[i].propertyFlags & want) == want &&
        !(g.mem.memoryTypes[i].propertyFlags & avoid)) return i;
  return UINT32_MAX;
}

static void makeBuf(Gpu& g, Gpu::Buf& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host, bool cached = false) {
  b.size = size;
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.size = size; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VK(vkCreateBuffer(g.dev, &bi, nullptr, &b.b));
  VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g.dev, b.b, &mr);
  uint32_t mt = UINT32_MAX;
  if (host) {
    if (cached) mt = findMem(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (mt == UINT32_MAX) mt = findMem(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mt == UINT32_MAX) mt = findMem(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  } else {
    mt = findMem(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    if (mt == UINT32_MAX) mt = findMem(g, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  }
  if (mt == UINT32_MAX) { std::fprintf(stderr, "no suitable memory type\n"); std::exit(2); }
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = mr.size; ai.memoryTypeIndex = mt;
  VK(vkAllocateMemory(g.dev, &ai, nullptr, &b.m));
  VK(vkBindBufferMemory(g.dev, b.b, b.m, 0));
  if (host) VK(vkMapMemory(g.dev, b.m, 0, VK_WHOLE_SIZE, 0, &b.map));
}

static std::vector<uint32_t> readSpv(const std::string& path) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f) { std::fprintf(stderr, "cannot read %s\n", path.c_str()); std::exit(2); }
  const size_t n = (size_t)f.tellg(); f.seekg(0);
  std::vector<uint32_t> v((n + 3) / 4);
  f.read((char*)v.data(), (std::streamsize)n);
  return v;
}

static VkPipeline makePipe(Gpu& g, const std::string& spv) {
  const auto code = readSpv(spv);
  VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  si.codeSize = code.size() * 4; si.pCode = code.data();
  VkShaderModule mod; VK(vkCreateShaderModule(g.dev, &si, nullptr, &mod));
  VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
  ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
  ci.layout = g.pl;
  VkPipeline p; VK(vkCreateComputePipelines(g.dev, VK_NULL_HANDLE, 1, &ci, nullptr, &p));
  vkDestroyShaderModule(g.dev, mod, nullptr);
  return p;
}

static bool gpuInit(Gpu& g, VkInstance inst, VkPhysicalDevice phys, const std::string& spvDir) {
  g.inst = inst; g.phys = phys;
  VkPhysicalDeviceProperties pr; vkGetPhysicalDeviceProperties(phys, &pr);
  g.name = pr.deviceName; g.tsPeriod = pr.limits.timestampPeriod;
  vkGetPhysicalDeviceMemoryProperties(phys, &g.mem);
  uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, nullptr);
  std::vector<VkQueueFamilyProperties> qf(nq); vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qf.data());
  g.family = UINT32_MAX;
  for (uint32_t i = 0; i < nq; ++i)
    if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { g.family = i; g.tsBits = qf[i].timestampValidBits; break; }
  if (g.family == UINT32_MAX) return false;
  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = g.family; qi.queueCount = 1; qi.pQueuePriorities = &prio;
  VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi;
  VK(vkCreateDevice(phys, &di, nullptr, &g.dev));
  vkGetDeviceQueue(g.dev, g.family, 0, &g.queue);

  VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pi.queueFamilyIndex = g.family;
  VK(vkCreateCommandPool(g.dev, &pi, nullptr, &g.pool));
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  ca.commandPool = g.pool; ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount = 1;
  VK(vkAllocateCommandBuffers(g.dev, &ca, &g.cmd));
  VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VK(vkCreateFence(g.dev, &fi, nullptr, &g.fence));
  if (g.tsBits) {
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qci.queryType = VK_QUERY_TYPE_TIMESTAMP; qci.queryCount = 8;
    VK(vkCreateQueryPool(g.dev, &qci, nullptr, &g.qp));
  }

  const VkBufferUsageFlags S = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  const VkBufferUsageFlags Tsrc = VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Tdst = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  makeBuf(g, g.edges, (VkDeviceSize)kMaxEdges * 16, S, false);
  makeBuf(g, g.edgeCell, (VkDeviceSize)kMaxEdges * 4, S, false);
  makeBuf(g, g.cells, (VkDeviceSize)kMaxCells * 16, S, true);
  makeBuf(g, g.acc, (VkDeviceSize)kAccInts * 4, S | Tdst, false);
  makeBuf(g, g.cov, kCovBytes, S | Tsrc, false);
  makeBuf(g, g.segs, (VkDeviceSize)kMaxSegs * 48, S, true);
  makeBuf(g, g.ctr, 16, S | Tdst | Tsrc, false);
  makeBuf(g, g.indirect, 16, S | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, false);
  makeBuf(g, g.xf, (VkDeviceSize)kMaxCells * 32, S, true);
  makeBuf(g, g.readCov, kCovBytes, Tdst, true, true);
  makeBuf(g, g.readCtr, 16, Tdst, true, true);

  VkDescriptorSetLayoutBinding bd[9];
  for (uint32_t i = 0; i < 9; ++i)
    bd[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.bindingCount = 9; li.pBindings = bd;
  VK(vkCreateDescriptorSetLayout(g.dev, &li, nullptr, &g.dsl));
  VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 9};
  VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dpi.maxSets = 1; dpi.poolSizeCount = 1; dpi.pPoolSizes = &ps;
  VK(vkCreateDescriptorPool(g.dev, &dpi, nullptr, &g.dpool));
  VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  dai.descriptorPool = g.dpool; dai.descriptorSetCount = 1; dai.pSetLayouts = &g.dsl;
  VK(vkAllocateDescriptorSets(g.dev, &dai, &g.dset));
  Gpu::Buf* order[9] = {&g.edges, &g.edgeCell, &g.cells, &g.acc, &g.cov, &g.segs, &g.ctr, &g.indirect, &g.xf};
  VkDescriptorBufferInfo bi[9]; VkWriteDescriptorSet wr[9];
  for (uint32_t i = 0; i < 9; ++i) {
    bi[i] = {order[i]->b, 0, VK_WHOLE_SIZE};
    wr[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, g.dset, i, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi[i], nullptr};
  }
  vkUpdateDescriptorSets(g.dev, 9, wr, 0, nullptr);
  VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
  VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pli.setLayoutCount = 1; pli.pSetLayouts = &g.dsl; pli.pushConstantRangeCount = 1; pli.pPushConstantRanges = &pc;
  VK(vkCreatePipelineLayout(g.dev, &pli, nullptr, &g.pl));
  g.pFlatten = makePipe(g, spvDir + "/exact_flatten.spv");
  g.pFinal = makePipe(g, spvDir + "/exact_finalize.spv");
  g.pArea = makePipe(g, spvDir + "/exact_area.spv");
  g.pResolve = makePipe(g, spvDir + "/glyph_resolve.spv");
  g.ok = true;
  return true;
}

struct BatchResult {
  bool overflow = false;
  double msFlatten = 0, msArea = 0, msResolve = 0, msTotalGpu = 0, msWall = 0;
  uint32_t edges = 0;
};

// Layout of one batch inside the scratch buffers.
struct Batch {
  std::vector<uint32_t> cellIdx;       // indices into the caller's cell list
  std::vector<uint32_t> accOff, covOff;
  uint32_t accInts = 0, covBytes = 0, segCount = 0;
};

static std::vector<Batch> planBatches(const std::vector<Cell>& cells, const std::vector<uint32_t>& edgesPerCell) {
  std::vector<Batch> out;
  Batch cur; uint32_t edges = 0;
  for (uint32_t i = 0; i < cells.size(); ++i) {
    const Cell& c = cells[i];
    const uint32_t a = (uint32_t)(c.w + 1) * (uint32_t)c.h;
    const uint32_t cb = ((uint32_t)c.w + 3u & ~3u) * (uint32_t)c.h;
    const uint32_t cbAl = (cb + 3u) & ~3u;
    const uint32_t ns = (uint32_t)c.segs->size();
    if (a > kAccInts || cbAl > kCovBytes || edgesPerCell[i] > kMaxEdges || ns > kMaxSegs) {
      std::fprintf(stderr, "a single cell exceeds the batch budget (w=%d h=%d)\n", c.w, c.h); std::exit(3);
    }
    if (cur.cellIdx.size() >= kMaxCells || cur.accInts + a > kAccInts || cur.covBytes + cbAl > kCovBytes ||
        edges + edgesPerCell[i] > kMaxEdges || cur.segCount + ns > kMaxSegs) {
      out.push_back(std::move(cur)); cur = Batch{}; edges = 0;
    }
    cur.cellIdx.push_back(i); cur.accOff.push_back(cur.accInts); cur.covOff.push_back(cur.covBytes);
    cur.accInts += a; cur.covBytes += cbAl; cur.segCount += ns; edges += edgesPerCell[i];
  }
  if (!cur.cellIdx.empty()) out.push_back(std::move(cur));
  return out;
}

static void barrier(VkCommandBuffer cmd, VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
  VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, src, dst};
  vkCmdPipelineBarrier(cmd, ss, ds, 0, 1, &mb, 0, nullptr, 0, nullptr);
}

// Runs one batch. If `outCov` is given, the coverage bytes are copied back
// (outside the timed region) and unpacked per cell into it.
static BatchResult runBatch(Gpu& g, const std::vector<Cell>& cells, const Batch& b,
                            std::vector<std::vector<uint8_t>>* outCov) {
  BatchResult res;
  const auto wall0 = Clock::now();
  auto* cd = (uint32_t*)g.cells.map; auto* xf = (float*)g.xf.map; auto* sg = (float*)g.segs.map;
  uint32_t si = 0;
  uint32_t maxH = 0;
  for (size_t k = 0; k < b.cellIdx.size(); ++k) {
    const Cell& c = cells[b.cellIdx[k]];
    cd[4 * k + 0] = (uint32_t)c.w; cd[4 * k + 1] = (uint32_t)c.h; cd[4 * k + 2] = b.accOff[k]; cd[4 * k + 3] = b.covOff[k];
    xf[8 * k + 0] = c.xf.a; xf[8 * k + 1] = c.xf.b; xf[8 * k + 2] = c.xf.c; xf[8 * k + 3] = c.xf.d;
    xf[8 * k + 4] = c.xf.tx; xf[8 * k + 5] = c.xf.ty; xf[8 * k + 6] = 0; xf[8 * k + 7] = 0;
    maxH = std::max(maxH, (uint32_t)c.h);
    for (const exact::Seg& s : *c.segs) {
      float* d = sg + 12 * (size_t)si++;
      d[0] = s.p[0][0]; d[1] = s.p[0][1]; d[2] = s.p[1][0]; d[3] = s.p[1][1];
      d[4] = s.p[2][0]; d[5] = s.p[2][1]; d[6] = s.p[3][0]; d[7] = s.p[3][1];
      const uint32_t kind = s.kind, cellI = (uint32_t)k;
      std::memcpy(d + 8, &kind, 4); std::memcpy(d + 9, &cellI, 4); d[10] = d[11] = 0;
    }
  }
  struct { uint32_t cellCount, segCount, maxEdges, pad; } push{(uint32_t)b.cellIdx.size(), si, kMaxEdges, 0};

  VK(vkResetCommandBuffer(g.cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK(vkBeginCommandBuffer(g.cmd, &bi));
  const bool ts = g.qp != VK_NULL_HANDLE;
  if (ts) vkCmdResetQueryPool(g.cmd, g.qp, 0, 8);
  vkCmdFillBuffer(g.cmd, g.acc.b, 0, (VkDeviceSize)b.accInts * 4, 0);
  vkCmdFillBuffer(g.cmd, g.ctr.b, 0, 16, 0);
  barrier(g.cmd, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
          VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  const VkAccessFlags rw = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  const VkPipelineStageFlags cs = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
  vkCmdBindDescriptorSets(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pl, 0, 1, &g.dset, 0, nullptr);
  vkCmdPushConstants(g.cmd, g.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, &push);
  if (ts) vkCmdWriteTimestamp(g.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g.qp, 0);
  vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pFlatten);
  vkCmdDispatch(g.cmd, (si + 63) / 64, 1, 1);
  barrier(g.cmd, rw, rw, cs, cs);
  if (ts) vkCmdWriteTimestamp(g.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g.qp, 1);
  vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pFinal);
  vkCmdDispatch(g.cmd, 1, 1, 1);
  barrier(g.cmd, rw, rw | VK_ACCESS_INDIRECT_COMMAND_READ_BIT, cs, cs | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
  vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pArea);
  vkCmdDispatchIndirect(g.cmd, g.indirect.b, 0);
  barrier(g.cmd, rw, rw, cs, cs);
  if (ts) vkCmdWriteTimestamp(g.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g.qp, 2);
  vkCmdBindPipeline(g.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, g.pResolve);
  vkCmdDispatch(g.cmd, (maxH + 63) / 64, (uint32_t)b.cellIdx.size(), 1);
  barrier(g.cmd, rw, VK_ACCESS_TRANSFER_READ_BIT, cs, VK_PIPELINE_STAGE_TRANSFER_BIT);
  if (ts) vkCmdWriteTimestamp(g.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g.qp, 3);
  VkBufferCopy cc{0, 0, 16};
  vkCmdCopyBuffer(g.cmd, g.ctr.b, g.readCtr.b, 1, &cc);
  if (outCov) { VkBufferCopy cp{0, 0, b.covBytes}; vkCmdCopyBuffer(g.cmd, g.cov.b, g.readCov.b, 1, &cp); }
  VK(vkEndCommandBuffer(g.cmd));
  VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  sub.commandBufferCount = 1; sub.pCommandBuffers = &g.cmd;
  VK(vkResetFences(g.dev, 1, &g.fence));
  VK(vkQueueSubmit(g.queue, 1, &sub, g.fence));
  VK(vkWaitForFences(g.dev, 1, &g.fence, VK_TRUE, UINT64_MAX));
  res.msWall = msSince(wall0);

  if (ts) {
    uint64_t t[4]; VK(vkGetQueryPoolResults(g.dev, g.qp, 0, 4, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT));
    const double k = g.tsPeriod * 1e-6;
    res.msFlatten = (t[1] - t[0]) * k; res.msArea = (t[2] - t[1]) * k; res.msResolve = (t[3] - t[2]) * k;
    res.msTotalGpu = (t[3] - t[0]) * k;
  }
  const uint32_t* ctr = (const uint32_t*)g.readCtr.map;
  res.edges = std::min(ctr[0], kMaxEdges);
  res.overflow = ctr[1] != 0 || ctr[0] > kMaxEdges;
  if (outCov && !res.overflow) {
    const uint8_t* bytes = (const uint8_t*)g.readCov.map;
    outCov->resize(b.cellIdx.size());
    for (size_t k = 0; k < b.cellIdx.size(); ++k) {
      const Cell& c = cells[b.cellIdx[k]];
      const uint32_t stride = ((uint32_t)c.w + 3u) & ~3u;
      auto& o = (*outCov)[k]; o.resize((size_t)c.w * c.h);
      for (int y = 0; y < c.h; ++y) std::memcpy(&o[(size_t)y * c.w], bytes + b.covOff[k] + (size_t)y * stride, (size_t)c.w);
    }
  }
  return res;
}

// ── Checks ──────────────────────────────────────────────────────────────────

struct Diff {
  size_t px = 0, differing = 0;
  int maxAbs = 0; double sumAbs = 0;
  void add(int a, int b) { ++px; const int d = std::abs(a - b); if (d) ++differing; maxAbs = std::max(maxAbs, d); sumAbs += d; }
  void addD(int a, double ref) { ++px; const double d = std::fabs(a - ref); if (d > 0.5 + 1e-9) ++differing; maxAbs = std::max(maxAbs, (int)std::ceil(d)); sumAbs += d; maxD = std::max(maxD, d); }
  double maxD = 0;
  double mean() const { return px ? sumAbs / px : 0.0; }
};

static int g_fail = 0;
static void expect(bool ok, const char* what, double got, double limit) {
  if (!ok) { ++g_fail; std::fprintf(stderr, "ASSERT FAILED: %s (got %g, limit %g)\n", what, got, limit); }
}

struct Opts { std::string font, spv, text = "Hamburgefonstiv ÁÉÍÖñ&@gQ%$ƒ"; int gpuSel = -1; bool check = false, bench = false, assertMode = false; };

static void runChecks(Gpu& g, const sfnt::Font& font, RasterFace& face, const Opts& o, FILE* f) {
  const auto cps = utf8cps(o.text);
  std::fprintf(f, "\n== CHECKS on %s ==\n", g.name.c_str());
  // 1) Sharp points, identity-equivalent matrix: flatten+accumulate on the GPU vs CPU model vs Sharp bytes.
  for (int size : {12, 24, 120}) {
    std::vector<Glyph> gl;
    for (uint32_t cp : cps) { Glyph x; if (buildGlyph(font, cp, size, x)) gl.push_back(std::move(x)); }
    std::vector<Cell> cells; std::vector<uint32_t> epc;
    for (auto& x : gl) { cells.push_back(sharpCell(x)); uint32_t n = 0; for (auto& s : x.sharpSegs) n += exact::edgeCount(s, cells.back().xf); epc.push_back(n); }
    std::vector<std::vector<uint8_t>> gpuCov(cells.size());
    uint32_t pos = 0;
    for (const Batch& b : planBatches(cells, epc)) {
      std::vector<std::vector<uint8_t>> part;
      BatchResult r = runBatch(g, cells, b, &part);
      if (r.overflow) { std::fprintf(f, "  OVERFLOW (edge list)\n"); return; }
      for (size_t k = 0; k < part.size(); ++k) gpuCov[b.cellIdx[k]] = std::move(part[k]);
      pos += (uint32_t)part.size();
    }
    Diff gpuVsCpu, cpuVsSharp, gpuVsSharp; size_t geomMismatch = 0;
    std::vector<AreaEdge> scratch; std::vector<int32_t> acc; std::vector<uint8_t> cpu, sharp;
    for (size_t i = 0; i < gl.size(); ++i) {
      exact::rasterize(gl[i].sharpSegs, cells[i].xf, cells[i].w, cells[i].h, cpu, acc, scratch);
      OutlineGlyph og;
      if (!face.outline(gl[i].cp, size, og, 0) || og.w != cells[i].w || og.h != cells[i].h) { ++geomMismatch; continue; }
      areaRasterize(og.edges, og.w, og.h, sharp);
      for (size_t k = 0; k < cpu.size(); ++k) {
        gpuVsCpu.add(gpuCov[i][k], cpu[k]); cpuVsSharp.add(cpu[k], sharp[k]); gpuVsSharp.add(gpuCov[i][k], sharp[k]);
      }
    }
    std::fprintf(f, "[Sharp points, %3d px] glyphs=%zu pixels=%zu cell-geometry-mismatch=%zu\n", size, gl.size(), gpuVsCpu.px, geomMismatch);
    std::fprintf(f, "    CPU model vs Sharp : differing bytes %zu, max %d/255\n", cpuVsSharp.differing, cpuVsSharp.maxAbs);
    std::fprintf(f, "    GPU       vs Sharp : differing bytes %zu, max %d/255, mean %.5f\n", gpuVsSharp.differing, gpuVsSharp.maxAbs, gpuVsSharp.mean());
    std::fprintf(f, "    GPU       vs CPU   : differing bytes %zu, max %d/255\n", gpuVsCpu.differing, gpuVsCpu.maxAbs);
    expect(geomMismatch == 0, "Sharp cell geometry equals the model's", (double)geomMismatch, 0);
    expect(exact::kTol != 1.0f / 128.0f || cpuVsSharp.differing == 0, "CPU model equals Sharp byte for byte", (double)cpuVsSharp.differing, 0);
    expect(gpuVsCpu.maxAbs <= 1, "GPU within 1/255 of the CPU model", gpuVsCpu.maxAbs, 1);
    expect(gpuVsCpu.differing <= 4 + gpuVsCpu.px / 5000, "GPU/CPU differing bytes <= 4 + 0.02%", (double)gpuVsCpu.differing, 4.0 + gpuVsCpu.px / 5000.0);
  }
  // 2) Font-unit curves + scale/translate matrix vs Sharp (26.6 quantization is the only difference), and
  //    rotations vs the double reference.
  struct Case { const char* name; double deg; int size; double fx, fy; };
  const Case cases[] = {
    {"scale only", 0, 12, 0, 0}, {"scale only", 0, 24, 0, 0}, {"scale only", 0, 120, 0, 0},
    {"scale+phase 1/3", 0, 24, 1.0 / 3, 0},
    {"rot 15", 15, 24, 0.25, 0.5}, {"rot 45", 45, 24, 0.25, 0.5}, {"rot 90", 90, 24, 0, 0}, {"rot 45", 45, 120, 0.1, 0.9}, {"rot 15", 15, 12, 0.7, 0.3},
  };
  for (const Case& cs : cases) {
    std::vector<Glyph> gl;
    for (uint32_t cp : cps) { Glyph x; if (buildGlyph(font, cp, cs.size, x)) gl.push_back(std::move(x)); }
    const double S = (double)cs.size / font.unitsPerEm();
    std::vector<Cell> cells; std::vector<uint32_t> epc;
    for (auto& x : gl) { cells.push_back(cellFor(x, S, cs.deg * M_PI / 180.0, cs.fx, cs.fy)); uint32_t n = 0; for (auto& s : x.unitSegs) n += exact::edgeCount(s, cells.back().xf); epc.push_back(n); }
    std::vector<std::vector<uint8_t>> gpuCov(cells.size());
    for (const Batch& b : planBatches(cells, epc)) {
      std::vector<std::vector<uint8_t>> part;
      BatchResult r = runBatch(g, cells, b, &part);
      if (r.overflow) { std::fprintf(f, "  OVERFLOW (edge list)\n"); return; }
      for (size_t k = 0; k < part.size(); ++k) gpuCov[b.cellIdx[k]] = std::move(part[k]);
    }
    Diff gpuRef, cpuRef, gpuCpu;
    std::vector<AreaEdge> scratch; std::vector<int32_t> acc; std::vector<uint8_t> cpu; std::vector<double> ref;
    for (size_t i = 0; i < gl.size(); ++i) {
      exact::rasterize(gl[i].unitSegs, cells[i].xf, cells[i].w, cells[i].h, cpu, acc, scratch);
      refCoverage(cells[i], ref);
      for (size_t k = 0; k < cpu.size(); ++k) { gpuRef.addD(gpuCov[i][k], ref[k]); cpuRef.addD(cpu[k], ref[k]); gpuCpu.add(gpuCov[i][k], cpu[k]); }
    }
    std::fprintf(f, "[%-16s %5.1f deg %3d px phase(%.2f,%.2f)] glyphs=%zu pixels=%zu\n", cs.name, cs.deg, cs.size, cs.fx, cs.fy, gl.size(), gpuRef.px);
    std::fprintf(f, "    vs double reference: CPU model max %.3f mean %.4f | GPU max %.3f mean %.4f  (/255; rounding to a byte alone is 0.5)\n",
                 cpuRef.maxD, cpuRef.mean(), gpuRef.maxD, gpuRef.mean());
    std::fprintf(f, "    GPU vs CPU model: differing bytes %zu, max %d/255\n", gpuCpu.differing, gpuCpu.maxAbs);
    expect(gpuCpu.maxAbs <= 1, "GPU within 1/255 of the CPU model (matrix path)", gpuCpu.maxAbs, 1);
    expect(gpuCpu.differing <= 4 + gpuCpu.px / 5000, "GPU/CPU differing bytes <= 4 + 0.02% (matrix path)", (double)gpuCpu.differing, 4.0 + gpuCpu.px / 5000.0);
    expect(gpuRef.maxD <= 4.5 * 128.0 / VFE_EXACT_TOL_DENOM + 0.5, "GPU error vs double reference <= 4.5/255 at tol 1/128 (scales with the tolerance)", gpuRef.maxD, 4.5 * 128.0 / VFE_EXACT_TOL_DENOM + 0.5);
    if (cs.deg == 0 && cs.fx == 0 && cs.fy == 0) {
      // Same cell as Sharp only when the boxes agree; compare where they do.
      Diff vs; size_t same = 0, other = 0;
      std::vector<uint8_t> sharp;
      for (size_t i = 0; i < gl.size(); ++i) {
        OutlineGlyph og;
        if (!face.outline(gl[i].cp, cs.size, og, 0) || og.w != cells[i].w || og.h != cells[i].h) { ++other; continue; }
        ++same; areaRasterize(og.edges, og.w, og.h, sharp);
        for (size_t k = 0; k < sharp.size(); ++k) vs.add(gpuCov[i][k], sharp[k]);
      }
      std::fprintf(f, "    vs Sharp bytes (26.6-quantized input vs unrounded font units): same-size cells %zu, other %zu; differing bytes %zu of %zu, max %d/255, mean %.4f\n",
                   same, other, vs.differing, vs.px, vs.maxAbs, vs.mean());
    }
  }
}

// ── Benchmark ───────────────────────────────────────────────────────────────

static void runBench(Gpu& g, const sfnt::Font& font, const Opts& o, FILE* f) {
  const auto cps = utf8cps(o.text);
  std::fprintf(f, "\n== BENCH on %s (GPU ms per frame, median of 7 after 2 warm-ups; matrix: rot 20 deg) ==\n", g.name.c_str());
  std::fprintf(f, "%6s %5s | %7s %7s | %8s %8s %8s %8s | %9s | %s\n", "glyphs", "px", "batches", "edges", "flatten", "area", "resolve", "GPU tot", "wall ms", "CPU model ms");
  for (int size : {12, 24, 120}) {
    std::vector<Glyph> gl;
    for (uint32_t cp : cps) { Glyph x; if (buildGlyph(font, cp, size, x)) gl.push_back(std::move(x)); }
    const double S = (double)size / font.unitsPerEm();
    for (int n : {100, 1000, 5000}) {
      std::vector<Cell> cells; std::vector<uint32_t> epc;
      for (int i = 0; i < n; ++i) {
        const Glyph& x = gl[(size_t)i % gl.size()];
        cells.push_back(cellFor(x, S, 20.0 * M_PI / 180.0, (i % 7) / 7.0, (i % 5) / 5.0));
        uint32_t e = 0; for (auto& s : x.unitSegs) e += exact::edgeCount(s, cells.back().xf); epc.push_back(e);
      }
      const auto batches = planBatches(cells, epc);
      std::vector<double> tot, fl, ar, rs, wall; uint32_t edgesTotal = 0;
      for (int rep = 0; rep < 9; ++rep) {
        double a = 0, b = 0, c = 0, d = 0, w = 0; uint32_t e = 0;
        for (const Batch& bt : batches) {
          BatchResult r = runBatch(g, cells, bt, nullptr);
          if (r.overflow) { std::fprintf(f, "  OVERFLOW\n"); return; }
          a += r.msFlatten; b += r.msArea; c += r.msResolve; d += r.msTotalGpu; w += r.msWall; e += r.edges;
        }
        if (rep >= 2) { fl.push_back(a); ar.push_back(b); rs.push_back(c); tot.push_back(d); wall.push_back(w); }
        edgesTotal = e;
      }
      auto med = [](std::vector<double> v) { std::sort(v.begin(), v.end()); return v[v.size() / 2]; };
      // CPU model: same work, one thread (timed once; it is deterministic work).
      const auto t0 = Clock::now();
      { std::vector<AreaEdge> scratch; std::vector<int32_t> acc; std::vector<uint8_t> cpu;
        for (const Cell& c : cells) exact::rasterize(*c.segs, c.xf, c.w, c.h, cpu, acc, scratch); }
      const double cpuMs = msSince(t0);
      std::fprintf(f, "%6d %5d | %7zu %7u | %8.3f %8.3f %8.3f %8.3f | %9.3f | %.1f\n", n, size, batches.size(), edgesTotal, med(fl), med(ar), med(rs), med(tot), med(wall), cpuMs);
    }
  }
}

int main(int argc, char** argv) {
  vfe::rasterTuning() = vfe::RasterTuning::freetypeParity();   // T20: this test is defined against FreeType's 26.6 grid
  Opts o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : ""; };
    if (a == "--font") o.font = next(); else if (a == "--spv") o.spv = next();
    else if (a == "--gpu") { const std::string v = next(); o.gpuSel = v == "all" ? -1 : std::atoi(v.c_str()); }
    else if (a == "--check") o.check = true; else if (a == "--assert") { o.check = true; o.assertMode = true; } else if (a == "--bench") o.bench = true; else if (a == "--text") o.text = next();
  }
#ifdef VFE_SPV_DIR
  if (o.spv.empty()) o.spv = VFE_SPV_DIR;
#endif
  if (o.assertMode) {  // a gate must say SKIPPED, not pass, when it cannot run
    std::ifstream t(o.font, std::ios::binary);
    if (o.font.empty() || !t) { std::printf("SKIPPED: font not found\n"); return 77; }
    std::ifstream t2(o.spv + "/exact_area.spv", std::ios::binary);
    if (!t2) { std::printf("SKIPPED: shaders not built\n"); return 77; }
  }
  if (o.font.empty() || o.spv.empty()) { std::fprintf(stderr, "usage: exact_proto --font FILE --spv DIR [--gpu N|all] [--check] [--bench] [--text STR]\n"); return 1; }
  if (!selfTestRef()) { std::fprintf(stderr, "double reference failed its self-test\n"); return 1; }

  std::ifstream ff(o.font, std::ios::binary);
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
  sfnt::Font font; std::string err;
  if (!sfnt::Font::parse(bytes.data(), bytes.size(), 0, font, &err)) { std::fprintf(stderr, "font: %s\n", err.c_str()); return 1; }
  RasterFace face;
  if (!face.openFromMemory(bytes.data(), bytes.size())) { std::fprintf(stderr, "RasterFace failed\n"); return 1; }

  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_1; ai.pApplicationName = "exact_proto";
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst;
  if (vkCreateInstance(&ici, nullptr, &inst) != VK_SUCCESS) { std::printf("SKIPPED: no Vulkan instance\n"); return o.assertMode ? 77 : 2; }
  uint32_t np = 0; vkEnumeratePhysicalDevices(inst, &np, nullptr);
  std::vector<VkPhysicalDevice> pd(np); vkEnumeratePhysicalDevices(inst, &np, pd.data());
  std::printf("font %s, %u Vulkan device(s)\n", o.font.c_str(), np);
  if (np == 0) { std::printf("SKIPPED: no Vulkan device\n"); return o.assertMode ? 77 : 2; }
  int ran = 0;
  for (uint32_t i = 0; i < np; ++i) {
    if (o.gpuSel >= 0 && (uint32_t)o.gpuSel != i) continue;
    Gpu g;
    if (!gpuInit(g, inst, pd[i], o.spv)) { std::printf("device %u: no compute queue\n", i); continue; }
    std::printf("\n#### device %u: %s (timestamp period %.2f ns, valid bits %u)\n", i, g.name.c_str(), g.tsPeriod, g.tsBits);
    ++ran;
    if (o.check) runChecks(g, font, face, o, stdout);
    if (o.bench) runBench(g, font, o, stdout);
    vkDeviceWaitIdle(g.dev);
  }
  if (o.assertMode && ran == 0) { std::printf("SKIPPED: no usable device\n"); return 77; }
  if (g_fail) { std::printf("%d assertion(s) FAILED\n", g_fail); return 1; }
  if (o.assertMode) std::printf("all assertions passed on %d device(s)\n", ran);
  return 0;
}
