// r16_check — can THIS GPU hold, copy and linearly filter the 16-bit coverage atlas (VK_FORMAT_R16_UNORM) the
// way the canvas' R16 option needs, and does it agree with the 8-bit atlas?
//
// text_r16_probe (in the canvas) answers the same question through the real shader path, but it needs
// VK_EXT_headless_surface, which only Mesa offers: it cannot run on the NVIDIA driver. This one is raw Vulkan
// (no surface, no canvas, no shader): it
//   1. rasterizes glyphs with areaRasterize16 (and areaRasterize for the 8-bit twin),
//   2. uploads each atlas to an R16_UNORM / R8_UNORM image and reads it back: must be EXACT,
//   3. magnifies it 2x with a LINEAR blit (the texture unit's own bilinear filter, which is what the text
//      shader's sampler uses) and compares with a CPU bilinear: the difference is the filter's precision,
//   4. compares the two formats' filtered results (R16 vs R8) in 1/255 units.
//   r16_check FONT [--device N]
// Exit 77 when there is no device/font or the device lacks the format features (declared, not passed).
#include "asset_reader.hh"
#include "area_raster.hh"
#include "glyph_raster.hh"
#include "gpu_util.hh"
#include "raster_tuning.hh"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define VK_OK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "r16_check: %s failed (%d)\n", #x, (int)r_); return 1; } } while (0)

namespace {
struct Gpu {
  VkPhysicalDevice pd; VkDevice dev; VkQueue queue; VkCommandPool pool;
};
struct Img { VkImage img = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint32_t w = 0, h = 0; };
struct Buf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; void* map = nullptr; };

bool makeImage(const Gpu& g, VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags u, Img& o) {
  VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D; ii.format = f; ii.extent = {w, h, 1}; ii.mipLevels = 1; ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT; ii.tiling = VK_IMAGE_TILING_OPTIMAL; ii.usage = u; ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(g.dev, &ii, nullptr, &o.img) != VK_SUCCESS) return false;
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(g.dev, o.img, &mr);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size;
  mai.memoryTypeIndex = vfeFindMemoryType(g.pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  if (vkAllocateMemory(g.dev, &mai, nullptr, &o.mem) != VK_SUCCESS) return false;
  vkBindImageMemory(g.dev, o.img, o.mem, 0); o.w = w; o.h = h; return true;
}
bool makeBuf(const Gpu& g, size_t n, Buf& b) {
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = n; bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (vkCreateBuffer(g.dev, &bi, nullptr, &b.buf) != VK_SUCCESS) return false;
  VkMemoryRequirements mr; vkGetBufferMemoryRequirements(g.dev, b.buf, &mr);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size;
  mai.memoryTypeIndex = vfeFindMemoryType(g.pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  if (vkAllocateMemory(g.dev, &mai, nullptr, &b.mem) != VK_SUCCESS) return false;
  vkBindBufferMemory(g.dev, b.buf, b.mem, 0);
  return vkMapMemory(g.dev, b.mem, 0, VK_WHOLE_SIZE, 0, &b.map) == VK_SUCCESS;
}
template <class F> void oneShot(const Gpu& g, F&& rec) {
  VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = g.pool; ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount = 1;
  VkCommandBuffer cb; vkAllocateCommandBuffers(g.dev, &ca, &cb);
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &bi); rec(cb); vkEndCommandBuffer(cb);
  VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
  vkQueueSubmit(g.queue, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(g.queue); vkFreeCommandBuffers(g.dev, g.pool, 1, &cb);
}
void bar(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = from; b.newLayout = to;
  b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_WRITE_BIT | VK_ACCESS_MEMORY_READ_BIT;
  b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

struct Result { bool ran = false; bool roundtripExact = false; double bilinMaxDiff255 = 0; std::vector<double> up; uint32_t W2 = 0, H2 = 0; };

// data: normalized coverage 0..1 per texel (as the CPU holds it); bytes: 1 or 2 per texel.
int runFormat(const Gpu& g, VkFormat fmt, int bytes, uint32_t W, uint32_t H, const std::vector<double>& cov, const char* name, Result& res) {
  VkFormatProperties fp; vkGetPhysicalDeviceFormatProperties(g.pd, fmt, &fp);
  const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT |
      VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
  std::printf("  %s: optimal-tiling features sampled=%d linear-filter=%d blit-src=%d blit-dst=%d transfer=%d%d\n", name,
              !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT), !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT),
              !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT), !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT),
              !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_SRC_BIT), !!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
  if ((fp.optimalTilingFeatures & need) != need) { std::printf("  %s: the device lacks a required feature\n", name); return 77; }
  const uint32_t W2 = W * 2, H2 = H * 2;
  const VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  Img src, dst; if (!makeImage(g, fmt, W, H, u, src) || !makeImage(g, fmt, W2, H2, u, dst)) { std::printf("  %s: image creation failed\n", name); return 77; }
  Buf up, down; const size_t nb = (size_t)W2 * H2 * bytes;
  if (!makeBuf(g, nb, up) || !makeBuf(g, nb, down)) return 1;
  const double maxv = bytes == 2 ? 65535.0 : 255.0;
  std::vector<uint16_t> q((size_t)W * H);
  for (size_t i = 0; i < q.size(); ++i) q[i] = (uint16_t)std::lround(cov[i] * maxv);
  if (bytes == 2) std::memcpy(up.map, q.data(), (size_t)W * H * 2); else for (size_t i = 0; i < q.size(); ++i) ((uint8_t*)up.map)[i] = (uint8_t)q[i];
  // upload, read back
  oneShot(g, [&](VkCommandBuffer cb) {
    bar(cb, src.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy cp{}; cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; cp.imageExtent = {W, H, 1};
    vkCmdCopyBufferToImage(cb, up.buf, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    bar(cb, src.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdCopyImageToBuffer(cb, src.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down.buf, 1, &cp);
  });
  bool exact = true;
  for (size_t i = 0; i < q.size(); ++i) {
    const uint16_t v = bytes == 2 ? ((uint16_t*)down.map)[i] : ((uint8_t*)down.map)[i];
    if (v != q[i]) { exact = false; break; }
  }
  // 2x linear magnification by the texture unit
  oneShot(g, [&](VkCommandBuffer cb) {
    bar(cb, dst.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit bl{}; bl.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; bl.dstSubresource = bl.srcSubresource;
    bl.srcOffsets[1] = {(int32_t)W, (int32_t)H, 1}; bl.dstOffsets[1] = {(int32_t)W2, (int32_t)H2, 1};
    vkCmdBlitImage(cb, src.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
    bar(cb, dst.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy cp{}; cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; cp.imageExtent = {W2, H2, 1};
    vkCmdCopyImageToBuffer(cb, dst.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, up.buf, 1, &cp);
  });
  res.up.assign((size_t)W2 * H2, 0.0); res.W2 = W2; res.H2 = H2;
  double worst = 0;
  for (uint32_t y = 0; y < H2; ++y) for (uint32_t x = 0; x < W2; ++x) {
    const uint16_t v = bytes == 2 ? ((uint16_t*)up.map)[(size_t)y * W2 + x] : ((uint8_t*)up.map)[(size_t)y * W2 + x];
    const double gpu = v / maxv; res.up[(size_t)y * W2 + x] = gpu;
    const double sx = (x + 0.5) * 0.5 - 0.5, sy = (y + 0.5) * 0.5 - 0.5;
    int x0 = (int)std::floor(sx), y0 = (int)std::floor(sy); const double fx = sx - x0, fy = sy - y0;
    auto at = [&](int xx, int yy) { xx = std::clamp(xx, 0, (int)W - 1); yy = std::clamp(yy, 0, (int)H - 1); return q[(size_t)yy * W + xx] / maxv; };
    const double c = (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
    worst = std::max(worst, std::fabs(gpu - c) * 255.0);
  }
  res.ran = true; res.roundtripExact = exact; res.bilinMaxDiff255 = worst;
  std::printf("  %s: upload+readback %s; 2x LINEAR blit vs CPU bilinear: worst %.3f /255\n", name, exact ? "EXACT" : "DIFFERS", worst);
  vkDestroyImage(g.dev, src.img, nullptr); vkDestroyImage(g.dev, dst.img, nullptr);
  return 0;
}
}  // namespace

int main(int argc, char** argv) {
  std::string fontPath; int devIndex = 0;
  for (int i = 1; i < argc; ++i) { const std::string a = argv[i]; if (a == "--device" && i + 1 < argc) devIndex = std::atoi(argv[++i]); else fontPath = a; }
  if (fontPath.empty()) { std::fprintf(stderr, "usage: r16_check FONT [--device N]\n"); return 77; }
  vfe::FileByteReader reader; std::vector<uint8_t> bytes;
  if (!reader.read(fontPath.c_str(), bytes) || bytes.empty()) { std::fprintf(stderr, "r16_check: cannot read %s\n", fontPath.c_str()); return 77; }
  vfe::RasterFace face;
  if (!face.openFromMemory(bytes.data(), bytes.size())) { std::fprintf(stderr, "r16_check: cannot open the font\n"); return 77; }

  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; VK_OK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t nd = 0; vkEnumeratePhysicalDevices(inst, &nd, nullptr);
  std::vector<VkPhysicalDevice> pds(nd); vkEnumeratePhysicalDevices(inst, &nd, pds.data());
  if ((uint32_t)devIndex >= nd) { std::fprintf(stderr, "r16_check: no device %d\n", devIndex); return 77; }
  Gpu g{}; g.pd = pds[devIndex];
  VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(g.pd, &props);
  uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(g.pd, &nq, nullptr);
  std::vector<VkQueueFamilyProperties> qf(nq); vkGetPhysicalDeviceQueueFamilyProperties(g.pd, &nq, qf.data());
  uint32_t fam = UINT32_MAX;
  for (uint32_t i = 0; i < nq; ++i) if (qf[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT)) { fam = i; break; }
  if (fam == UINT32_MAX) { std::fprintf(stderr, "r16_check: no queue\n"); return 77; }
  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qci.queueFamilyIndex = fam; qci.queueCount = 1; qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
  VK_OK(vkCreateDevice(g.pd, &dci, nullptr, &g.dev)); vkGetDeviceQueue(g.dev, fam, 0, &g.queue);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.queueFamilyIndex = fam; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VK_OK(vkCreateCommandPool(g.dev, &cpi, nullptr, &g.pool));

  // A small atlas of real glyphs at 24 px (same recipe as the canvas atlas: one coverage cell per glyph).
  const uint32_t W = 128, H = 128; const int size = 24;
  std::vector<uint16_t> a16((size_t)W * H, 0); std::vector<uint8_t> a8((size_t)W * H, 0);
  uint32_t cx = 0, cy = 0, rowH = 0; int placed = 0;
  for (uint32_t cp : {'e','D','W','#','&','@','o','l','H','S','g','a','k','x','R','m'}) {
    vfe::OutlineGlyph og; if (!face.outlinePhases(cp, size, &og, 1) || og.w <= 0) continue;
    if (cx + og.w + 1 > W) { cx = 0; cy += rowH + 1; rowH = 0; }
    if (cy + og.h > H) break;
    std::vector<uint16_t> c16; std::vector<uint8_t> c8; std::vector<int32_t> acc; vfe::areaRasterize16(og.edges, og.w, og.h, c16, acc); vfe::areaRasterize(og.edges, og.w, og.h, c8, acc);
    for (int y = 0; y < og.h; ++y) for (int x = 0; x < og.w; ++x) { a16[(size_t)(cy + y) * W + cx + x] = c16[(size_t)y * og.w + x]; a8[(size_t)(cy + y) * W + cx + x] = c8[(size_t)y * og.w + x]; }
    cx += og.w + 1; rowH = std::max<uint32_t>(rowH, og.h); ++placed;
  }
  std::vector<double> cov16(a16.size()), cov8(a8.size());
  for (size_t i = 0; i < a16.size(); ++i) { cov16[i] = a16[i] / 65535.0; cov8[i] = a8[i] / 255.0; }
  std::printf("r16_check on %s: %d glyphs of %d px in a %ux%u atlas\n", props.deviceName, placed, size, W, H);
  Result r16, r8;
  int c16 = runFormat(g, VK_FORMAT_R16_UNORM, 2, W, H, cov16, "R16_UNORM", r16);
  int c8 = runFormat(g, VK_FORMAT_R8_UNORM, 1, W, H, cov8, "R8_UNORM ", r8);
  if (c16 == 77 || c8 == 77) { std::printf("r16_check: SKIPPED (device lacks the format features)\n"); return 77; }
  if (c16 || c8 || !r16.ran || !r8.ran) { std::printf("r16_check: FAILED to run\n"); return 1; }
  double d = 0; size_t differ = 0;
  for (size_t i = 0; i < r16.up.size(); ++i) { const double e = std::fabs(r16.up[i] - r8.up[i]) * 255.0; d = std::max(d, e); if (e > 0.5) ++differ; }
  std::printf("  filtered R16 vs filtered R8: worst %.3f /255, %zu of %zu texels differ by more than 0.5/255\n", d, differ, r16.up.size());
  if (!r16.roundtripExact || !r8.roundtripExact) { std::printf("r16_check: FAILED, the upload is not exact\n"); return 1; }
  if (r16.bilinMaxDiff255 > 1.0) { std::printf("r16_check: FAILED, R16 filtering differs from bilinear by more than 1/255\n"); return 1; }
  std::printf("r16_check: ok\n");
  return 0;
}
