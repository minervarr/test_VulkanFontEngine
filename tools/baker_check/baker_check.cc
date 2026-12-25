// baker_check — does the GPU glyph baker (GlyphBaker) agree with the CPU rasterizer, glyph by glyph, INCLUDING
// glyphs whose contours overlap?
//
// GlyphBaker takes OutlineGlyph::edges as they are, so the overlap union (area_union.hh, applied when the edges
// are produced) must reach the GPU unchanged. This builds an R8 atlas on a real device, bakes a set of glyphs
// through the baker, reads the atlas back and compares every cell with areaRasterize() on the same edges.
// Raw Vulkan, no canvas. Run from a directory that holds shaders/glyph_area.spv and glyph_resolve.spv.
//
//   baker_check FONT.ttf [--device N]
// Exit 77 when there is no Vulkan device, no shaders, or no font.
#include "asset_reader.hh"
#include "area_raster.hh"
#include "glyph_baker.hh"
#include "glyph_raster.hh"
#include "gpu_util.hh"
#include "raster_tuning.hh"

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define VK_OK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { std::fprintf(stderr, "baker_check: %s failed (%d)\n", #x, (int)r_); return 77; } } while (0)

int main(int argc, char** argv) {
  std::string fontPath; int devIndex = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (a == "--device" && i + 1 < argc) devIndex = std::atoi(argv[++i]);
    else fontPath = a;
  }
  if (fontPath.empty()) { std::fprintf(stderr, "usage: baker_check FONT [--device N]\n"); return 77; }
  vfe::FileByteReader reader;
  std::vector<uint8_t> bytes;
  if (!reader.read(fontPath.c_str(), bytes) || bytes.empty()) { std::fprintf(stderr, "baker_check: cannot read %s\n", fontPath.c_str()); return 77; }
  vfe::RasterFace face;
  if (!face.openFromMemory(bytes.data(), bytes.size())) { std::fprintf(stderr, "baker_check: cannot open the font\n"); return 77; }

  VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.apiVersion = VK_API_VERSION_1_1;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo = &ai;
  VkInstance inst; VK_OK(vkCreateInstance(&ici, nullptr, &inst));
  uint32_t nd = 0; vkEnumeratePhysicalDevices(inst, &nd, nullptr);
  std::vector<VkPhysicalDevice> pds(nd); vkEnumeratePhysicalDevices(inst, &nd, pds.data());
  if ((uint32_t)devIndex >= nd) { std::fprintf(stderr, "baker_check: no device %d\n", devIndex); return 77; }
  VkPhysicalDevice pd = pds[devIndex];
  VkPhysicalDeviceProperties props; vkGetPhysicalDeviceProperties(pd, &props);
  uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, nullptr);
  std::vector<VkQueueFamilyProperties> qf(nq); vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf.data());
  uint32_t fam = UINT32_MAX;
  for (uint32_t i = 0; i < nq; ++i) if (qf[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { fam = i; break; }
  if (fam == UINT32_MAX) { std::fprintf(stderr, "baker_check: no compute queue\n"); return 77; }
  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qci.queueFamilyIndex = fam; qci.queueCount = 1; qci.pQueuePriorities = &prio;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount = 1; dci.pQueueCreateInfos = &qci;
  VkDevice dev; VK_OK(vkCreateDevice(pd, &dci, nullptr, &dev));
  VkQueue queue; vkGetDeviceQueue(dev, fam, 0, &queue);
  VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; cpi.queueFamilyIndex = fam; cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VkCommandPool pool; VK_OK(vkCreateCommandPool(dev, &cpi, nullptr, &pool));

  // glyphs: a mix that has overlaps in variable fonts and plain ones
  const uint32_t cps[] = {'e', 'D', 'W', '#', '&', '@', 'o', 'l', 'H', 'S', 'g', 'a', 'k', 'x'};
  const int size = 40;
  struct Cell { vfe::OutlineGlyph g[2]; uint32_t x, y; bool changedByUnion = false; };
  std::vector<Cell> cells;
  uint32_t cx = 0, cy = 0, rowH = 0;
  const uint32_t W = 512, H = 512;
  for (uint32_t cp : cps) {
    Cell c;
    vfe::rasterTuning().unionOverlaps = false;
    vfe::OutlineGlyph plain;
    if (!face.outlinePhases(cp, size, &plain, 1)) continue;
    vfe::rasterTuning().unionOverlaps = true;
    if (!face.outlinePhases(cp, size, &c.g[0], 1) || c.g[0].w <= 0) continue;
    c.changedByUnion = plain.edges.size() != c.g[0].edges.size();
    if (cx + c.g[0].w + 1 > W) { cx = 0; cy += rowH + 1; rowH = 0; }
    c.x = cx; c.y = cy; cx += c.g[0].w + 1; rowH = std::max<uint32_t>(rowH, c.g[0].h);
    cells.push_back(std::move(c));
  }

  // R8 atlas, one layer, in SHADER_READ_ONLY_OPTIMAL as GlyphBaker expects
  VkImageCreateInfo imgi{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  imgi.imageType = VK_IMAGE_TYPE_2D; imgi.format = VK_FORMAT_R8_UNORM; imgi.extent = {W, H, 1}; imgi.mipLevels = 1; imgi.arrayLayers = 1;
  imgi.samples = VK_SAMPLE_COUNT_1_BIT; imgi.tiling = VK_IMAGE_TILING_OPTIMAL;
  imgi.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  imgi.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImage img; VK_OK(vkCreateImage(dev, &imgi, nullptr, &img));
  VkMemoryRequirements mr; vkGetImageMemoryRequirements(dev, img, &mr);
  VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; mai.allocationSize = mr.size;
  mai.memoryTypeIndex = vfeFindMemoryType(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  VkDeviceMemory imem; VK_OK(vkAllocateMemory(dev, &mai, nullptr, &imem)); VK_OK(vkBindImageMemory(dev, img, imem, 0));
  VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bci.size = (VkDeviceSize)W * H; bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer rb; VK_OK(vkCreateBuffer(dev, &bci, nullptr, &rb));
  VkMemoryRequirements bmr; vkGetBufferMemoryRequirements(dev, rb, &bmr);
  VkMemoryAllocateInfo bmi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO}; bmi.allocationSize = bmr.size;
  bmi.memoryTypeIndex = vfeFindMemoryType(pd, bmr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  VkDeviceMemory bmem; VK_OK(vkAllocateMemory(dev, &bmi, nullptr, &bmem)); VK_OK(vkBindBufferMemory(dev, rb, bmem, 0));

  auto oneShot = [&](auto&& rec) {
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; ca.commandPool = pool; ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ca.commandBufferCount = 1;
    VkCommandBuffer cb; vkAllocateCommandBuffers(dev, &ca, &cb);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cb, &bi); rec(cb); vkEndCommandBuffer(cb);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cb;
    vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE); vkQueueWaitIdle(queue); vkFreeCommandBuffers(dev, pool, 1, &cb);
  };
  auto barrier = [&](VkCommandBuffer cb, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER}; b.oldLayout = from; b.newLayout = to; b.srcAccessMask = sa; b.dstAccessMask = da;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; b.image = img; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  };
  oneShot([&](VkCommandBuffer cb) { barrier(cb, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, 0, VK_ACCESS_SHADER_READ_BIT); });

  GlyphBaker baker;
  if (!baker.init(dev, pd, reader, pool, queue)) { std::fprintf(stderr, "baker_check: GlyphBaker::init failed (shaders/glyph_area.spv under the working directory?)\n"); return 77; }
  std::vector<GlyphBaker::Job> jobs;
  for (const Cell& c : cells) jobs.push_back({&c.g[0], 0, c.x, c.y});
  const bool ok = baker.bake(jobs, img, 1);

  oneShot([&](VkCommandBuffer cb) {
    barrier(cb, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkBufferImageCopy cp{}; cp.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; cp.imageExtent = {W, H, 1};
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &cp);
  });
  void* mp; vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, &mp);
  const uint8_t* atlas = (const uint8_t*)mp;

  int worst = 0, glyphsChecked = 0, overlapped = 0, overlappedWorst = 0;
  for (const Cell& c : cells) {
    std::vector<uint8_t> cpu; vfe::areaRasterize(c.g[0].edges, c.g[0].w, c.g[0].h, cpu);
    int w = 0;
    for (int y = 0; y < c.g[0].h; ++y) for (int x = 0; x < c.g[0].w; ++x)
      w = std::max(w, std::abs((int)atlas[(size_t)(c.y + y) * W + c.x + x] - (int)cpu[(size_t)y * c.g[0].w + x]));
    ++glyphsChecked; worst = std::max(worst, w);
    if (c.changedByUnion) { ++overlapped; overlappedWorst = std::max(overlappedWorst, w); }
  }
  vkUnmapMemory(dev, bmem);
  std::printf("baker_check on %s: bake() %s; %d glyphs compared with the CPU rasterizer, worst difference %d/255; %d of them had their contours united (worst %d/255)\n",
              props.deviceName, ok ? "ok" : "REPORTED A PROBLEM", glyphsChecked, worst, overlapped, overlappedWorst);
  baker.destroy();
  if (!ok || glyphsChecked < 8) { std::printf("baker_check: FAILED (bake ok=%d, glyphs=%d)\n", (int)ok, glyphsChecked); return 1; }
  if (overlapped == 0) { std::printf("baker_check: this font has no overlapping glyph in the set; the check proves nothing about overlaps\n"); return 77; }
  if (worst > 1) { std::printf("baker_check: FAILED, the GPU baker differs from the CPU by %d/255\n", worst); return 1; }
  std::printf("baker_check: ok\n");
  return 0;
}
