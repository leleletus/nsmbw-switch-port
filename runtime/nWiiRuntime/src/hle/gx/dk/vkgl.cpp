// vkgl: the OpenGL subset used by the runtime (see dkgl.h), implemented directly on Vulkan 1.3.
// It is the Switch 2 counterpart of dkgl.cpp (deko3d, Switch 1): same `dkgl` interface, installed as glad's
// loader, so the GX renderer is unchanged and no OpenGL driver is involved (no Zink, no Mesa GL front end):
//   GX renderer -> vkgl (this file) -> Vulkan driver (NVK on Switch 2; any Vulkan 1.3 driver on PC).
//
// Model: gl* calls only change the state kept here. Each draw records what changed into a VkCommandBuffer.
//  * Coordinates: row 0 of every image in memory is the BOTTOM row, as in GL. Vulkan maps NDC y = -1 to row 0, GL
//    maps y = -1 to the bottom row, so viewports, scissors, copies and gl_FragCoord pass through unchanged; only
//    the winding (front face) is swapped and the final blit to the swapchain is flipped.
//  * Depth: GL's [-1, 1] clip range through VK_EXT_depth_clip_control, or a fix-up in the vertex shader.
//  * Images stay in VK_IMAGE_LAYOUT_GENERAL (NVIDIA hardware does not use layouts).
//  * Every submission signals a timeline semaphore; memory is recycled when the frame that used it is done.
#ifdef NWII_VULKAN
#include "dkgl.h"
#include "dk_glsl.h"

#ifdef __SWITCH__
#include <switch.h>
#define VK_USE_PLATFORM_VI_NN 1
#endif
#include <vulkan/vulkan.h>
#include <glad/glad.h>
#include <SDL.h>
#ifndef __SWITCH__
#include <SDL_vulkan.h>
#endif
#include <glslang/Public/ShaderLang.h>
#if __has_include(<glslang/SPIRV/GlslangToSpv.h>)
#include <glslang/SPIRV/GlslangToSpv.h>  // installed glslang
#else
#include <SPIRV/GlslangToSpv.h>  // glslang source tree
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <utility>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef GL_MAP_PERSISTENT_BIT
#define GL_MAP_PERSISTENT_BIT 0x0040
#endif
#ifndef GL_PROGRAM_SEPARABLE
#define GL_PROGRAM_SEPARABLE 0x8258
#endif
#ifndef GL_VERTEX_SHADER_BIT
#define GL_VERTEX_SHADER_BIT 0x00000001
#define GL_FRAGMENT_SHADER_BIT 0x00000002
#endif
#ifndef GL_NUM_PROGRAM_BINARY_FORMATS
#define GL_NUM_PROGRAM_BINARY_FORMATS 0x87FE
#endif

namespace dkgl {

static bool s_active = false;

static void Log(const char* fmt, ...) {
  char t[1024];
  va_list ap;
  va_start(ap, fmt);
  std::vsnprintf(t, sizeof t, fmt, ap);
  va_end(ap);
  std::printf("[VK] %s\n", t);
  std::fflush(stdout);
#ifdef __SWITCH__
  if (!s_active) svcOutputDebugString(t, std::strlen(t));  // start-up problems also reach the debug console
#endif
}
static uint64_t NowNs() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch()).count();
}
static bool Check(VkResult r, const char* what) {
  if (r == VK_SUCCESS) return true;
  static int n = 0;
  if (n++ < 32) Log("%s failed: %d", what, (int)r);
  return false;
}

// ============================================================ device
static VkInstance s_inst;
static VkPhysicalDevice s_phys;
static VkDevice s_dev;
static VkQueue s_q;
static uint32_t s_qfam;
static VkPhysicalDeviceMemoryProperties s_memprops;
static VkPhysicalDeviceProperties s_props;
static VkFormat s_depth_fmt = VK_FORMAT_D24_UNORM_S8_UINT;
// Optional features; without one its state goes into the pipeline key (or a shader fix-up).
struct Caps {
  bool clip_control = false, dyn_blend = false, dyn_logicop = false, dyn_logic_en = false, dyn_clamp = false,
       dyn_vertex = false, dual_src = false, index8 = false;
} static s_caps;
#define VKFN(n) static PFN_##n p_##n
VKFN(vkCmdPushDescriptorSetKHR);
VKFN(vkCmdSetColorBlendEnableEXT);
VKFN(vkCmdSetColorBlendEquationEXT);
VKFN(vkCmdSetColorWriteMaskEXT);
VKFN(vkCmdSetLogicOpEXT);
VKFN(vkCmdSetLogicOpEnableEXT);
VKFN(vkCmdSetDepthClampEnableEXT);
VKFN(vkCmdSetVertexInputEXT);
#undef VKFN

// ============================================================ memory
struct Alloc {
  VkBuffer buf = VK_NULL_HANDLE;
  VkDeviceMemory mem = VK_NULL_HANDLE;
  uint32_t off = 0, size = 0;
  uint8_t* cpu = nullptr;
  int heap = -1, bi = -1;
  explicit operator bool() const { return mem != VK_NULL_HANDLE; }
};

static int MemType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags prefer) {
  for (int pass = 0; pass < 2; ++pass)
    for (uint32_t i = 0; i < s_memprops.memoryTypeCount; ++i) {
      const VkMemoryPropertyFlags f = s_memprops.memoryTypes[i].propertyFlags;
      if ((bits & (1u << i)) && (f & want) == want && (pass || (f & prefer) == prefer)) return (int)i;
    }
  return -1;
}

enum { kHeapData, kHeapRead, kHeapImage, kNumHeaps };
// Large blocks, first fit, merged on free. Data/read blocks carry one VkBuffer over the whole block.
struct Heap {
  int id = 0;
  uint32_t block = 0;
  struct Blk {
    VkDeviceMemory mem;
    VkBuffer buf;
    uint8_t* cpu;
    uint32_t size;
    int type;
    std::map<uint32_t, uint32_t> free;  // offset -> size
  };
  std::vector<Blk> blks;
  uint64_t total = 0, used = 0;
  Alloc Allocate(uint32_t size, uint32_t align, uint32_t type_bits = ~0u) {
    size = (size + 255) & ~255u;
    if (align < 256) align = 256;
    for (int pass = 0; pass < 2; ++pass) {
      for (size_t b = 0; b < blks.size(); ++b) {
        if (!(type_bits & (1u << blks[b].type))) continue;
        auto& fl = blks[b].free;
        for (auto it = fl.begin(); it != fl.end(); ++it) {
          const uint32_t start = (it->first + align - 1) & ~(align - 1);
          const uint32_t end = it->first + it->second;
          if ((uint64_t)start + size > end) continue;
          const uint32_t o = it->first, l = it->second;
          fl.erase(it);
          if (start > o) fl[o] = start - o;
          if (start + size < o + l) fl[start + size] = o + l - (start + size);
          Alloc a;
          a.buf = blks[b].buf;
          a.mem = blks[b].mem;
          a.off = start;
          a.size = size;
          a.cpu = blks[b].cpu ? blks[b].cpu + start : nullptr;
          a.heap = id;
          a.bi = (int)b;
          used += size;
          return a;
        }
      }
      if (pass || !AddBlock(std::max(block, (size + align + 0xFFFFu) & ~0xFFFFu), type_bits)) break;
    }
    return Alloc();
  }
  bool AddBlock(uint32_t bs, uint32_t type_bits) {
    Blk nb = {};
    nb.size = bs;
    VkMemoryRequirements mr = {bs, 0x10000, type_bits};
    if (id != kHeapImage) {
      VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      bi.size = bs;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      if (id == kHeapData)
        bi.usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
      if (!Check(vkCreateBuffer(s_dev, &bi, nullptr, &nb.buf), "vkCreateBuffer")) return false;
      vkGetBufferMemoryRequirements(s_dev, nb.buf, &mr);
    }
    constexpr VkMemoryPropertyFlags kVis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    nb.type = id == kHeapImage  ? MemType(mr.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
              : id == kHeapData ? MemType(mr.memoryTypeBits, kVis, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                                : MemType(mr.memoryTypeBits, kVis, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = (uint32_t)nb.type;
    if (nb.type < 0 || !Check(vkAllocateMemory(s_dev, &ai, nullptr, &nb.mem), "vkAllocateMemory")) {
      Log("out of GPU memory (block of %u KB, heap %d)", bs >> 10, id);
      if (nb.buf) vkDestroyBuffer(s_dev, nb.buf, nullptr);
      return false;
    }
    if (nb.buf) {
      vkBindBufferMemory(s_dev, nb.buf, nb.mem, 0);
      void* p = nullptr;
      if (!Check(vkMapMemory(s_dev, nb.mem, 0, VK_WHOLE_SIZE, 0, &p), "vkMapMemory")) return false;
      nb.cpu = (uint8_t*)p;
    }
    nb.free[0] = bs;
    total += bs;
    blks.push_back(std::move(nb));
    return true;
  }
  void Free(const Alloc& a) {
    if (!a || a.bi < 0) return;
    used -= a.size;
    auto& fl = blks[a.bi].free;
    uint32_t o = a.off, l = a.size;
    auto next = fl.lower_bound(o);
    if (next != fl.end() && o + l == next->first) { l += next->second; next = fl.erase(next); }
    if (next != fl.begin()) {
      auto prev = std::prev(next);
      if (prev->first + prev->second == o) { o = prev->first; l += prev->second; fl.erase(prev); }
    }
    fl[o] = l;
  }
};
static Heap s_heaps[kNumHeaps];

// ============================================================ submissions, frames, deferred frees
static VkSemaphore s_tl;          // timeline: value n = submission n finished
static uint64_t s_sub = 1;        // submission being recorded
static uint64_t s_sub_done = 0;
static uint64_t s_seq = 1;        // frame being recorded (SwapBuffers to SwapBuffers)
static uint64_t s_done = 0;       // last frame finished by the GPU
struct Inflight { uint64_t seq, sub; };
static std::deque<Inflight> s_inflight;
struct Deferred {
  uint64_t seq;
  Alloc a;
  VkImage img = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkBufferView bview = VK_NULL_HANDLE;
};
static std::deque<Deferred> s_deferred;

static bool WaitSub(uint64_t v, uint64_t ns) {  // false: timeout
  if (v <= s_sub_done) return true;
  if (!ns) {
    uint64_t cur = 0;
    vkGetSemaphoreCounterValue(s_dev, s_tl, &cur);
    s_sub_done = std::max(s_sub_done, cur);
    return v <= s_sub_done;
  }
  VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wi.semaphoreCount = 1;
  wi.pSemaphores = &s_tl;
  wi.pValues = &v;
  const VkResult r = vkWaitSemaphores(s_dev, &wi, ns);
  if (r == VK_TIMEOUT) return false;
  if (!Check(r, "vkWaitSemaphores")) { s_sub_done = std::max(s_sub_done, v); return true; }  // device lost: never hang
  s_sub_done = std::max(s_sub_done, v);
  return true;
}
static void PollFences(bool wait_oldest) {
  while (!s_inflight.empty()) {
    const Inflight f = s_inflight.front();
    if (!WaitSub(f.sub, wait_oldest ? 2000000000ull : 0)) {
      if (wait_oldest) Log("the GPU has not finished frame %llu after 2 s", (unsigned long long)f.seq);
      if (!wait_oldest) break;
      continue;
    }
    s_done = std::max(s_done, f.seq);
    s_inflight.pop_front();
    wait_oldest = false;
  }
  while (!s_deferred.empty() && s_deferred.front().seq <= s_done) {
    Deferred& d = s_deferred.front();
    if (d.view) vkDestroyImageView(s_dev, d.view, nullptr);
    if (d.bview) vkDestroyBufferView(s_dev, d.bview, nullptr);
    if (d.img) vkDestroyImage(s_dev, d.img, nullptr);
    if (d.a) s_heaps[d.a.heap].Free(d.a);
    s_deferred.pop_front();
  }
}
static void WaitSeq(uint64_t seq) { while (s_done < seq && !s_inflight.empty()) PollFences(true); }
static void FreeLater(const Alloc& a) { if (a) { Deferred d; d.seq = s_seq; d.a = a; s_deferred.push_back(d); } }

// Per-frame memory reused in chunks: uniforms, uploads and GL_STREAM_DRAW buffers.
struct ChunkRing {
  uint32_t chunk = 0;
  struct C { Alloc a; uint64_t seq = 0; };
  std::vector<C> chunks;
  size_t cur = (size_t)-1;
  uint32_t used = 0;
  bool Next() {
    for (size_t k = 1; k <= chunks.size(); ++k) {
      const size_t i = (cur + k) % chunks.size();
      if (chunks[i].seq > s_done) continue;  // still in use by this frame or one in flight
      cur = i;
      chunks[i].seq = s_seq;
      used = 0;
      return true;
    }
    C c;
    c.a = s_heaps[kHeapData].Allocate(chunk, 256);
    if (!c.a) return false;
    c.seq = s_seq;
    chunks.push_back(c);
    cur = chunks.size() - 1;
    used = 0;
    return true;
  }
  Alloc Take(uint32_t size, uint32_t align) {
    if (size > chunk) return Alloc();
    if (cur == (size_t)-1 || chunks[cur].seq != s_seq) { if (!Next()) return Alloc(); }
    uint32_t o = (used + align - 1) & ~(align - 1);
    if (o + size > chunk) {
      if (!Next()) return Alloc();
      o = 0;
    }
    used = o + size;
    Alloc a = chunks[cur].a;
    a.off += o;
    a.cpu += o;
    a.size = size;
    a.bi = -1;  // never freed on its own
    return a;
  }
};
static ChunkRing s_dataring;

// statistics per window of 600 frames ([VK] frames ...)
static uint64_t s_st_draw_ns = 0, s_st_push_bytes = 0, s_st_barriers = 0, s_st_rt = 0, s_st_submit_ns = 0, s_st_acquire_ns = 0;
static uint64_t s_submits = 0;

// ---- command buffers: `up` (uploads into images not used yet by this submission) runs before `cmd`
struct CmdSlot { VkCommandPool pool = VK_NULL_HANDLE; VkCommandBuffer up = VK_NULL_HANDLE, cmd = VK_NULL_HANDLE; uint64_t sub = 0; };
static std::vector<CmdSlot> s_slots;
static size_t s_slot_i = 0;
static VkCommandBuffer s_cmd, s_up;
static bool s_up_used = false;
static bool s_rendering = false;
static bool s_dirty_rt = false, s_dirty_xfer = false;  // writes not yet made visible to later commands
static void InvalidateBound();
// NWII_VK_DIAG=1 (env.txt): on the first screen with light maps, tries workarounds one after another and writes every
// small texture and the picture of each to <cache>/diag_<n>.bin. See DiagFrame. 0 = normal rendering.
static int s_dg = 0;
static bool s_dg_pass = false;
static bool s_clearing = false;

static void MemBarrier(VkCommandBuffer c, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
  VkMemoryBarrier2 mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  mb.srcStageMask = ss; mb.srcAccessMask = sa; mb.dstStageMask = ds; mb.dstAccessMask = da;
  VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.memoryBarrierCount = 1;
  di.pMemoryBarriers = &mb;
  vkCmdPipelineBarrier2(c, &di);
}
constexpr VkPipelineStageFlags2 kStXfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr VkPipelineStageFlags2 kStRt = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT |
                                        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags2 kAcRtW = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags2 kAcRt = kAcRtW | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
constexpr VkAccessFlags2 kAcXfer = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;

static void BeginCmds() {
  // a finished slot, or a new one
  CmdSlot* s = nullptr;
  WaitSub(s_sub_done + 1, 0);
  for (size_t k = 0; k < s_slots.size() && !s; ++k)
    if (s_slots[k].sub <= s_sub_done) { s = &s_slots[k]; s_slot_i = k; }
  if (!s) {
    s_slots.emplace_back();
    s = &s_slots.back();
    s_slot_i = s_slots.size() - 1;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pi.queueFamilyIndex = s_qfam;
    Check(vkCreateCommandPool(s_dev, &pi, nullptr, &s->pool), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = s->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    Check(vkAllocateCommandBuffers(s_dev, &ai, &s->up), "vkAllocateCommandBuffers");
    Check(vkAllocateCommandBuffers(s_dev, &ai, &s->cmd), "vkAllocateCommandBuffers");
  }
  vkResetCommandPool(s_dev, s->pool, 0);
  s->sub = s_sub;
  s_cmd = s->cmd;
  s_up = s->up;
  VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(s_up, &bi);
  vkBeginCommandBuffer(s_cmd, &bi);
  // everything the previous submissions wrote is visible from here on
  MemBarrier(s_up, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
             VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
  s_up_used = false;
  s_dirty_rt = s_dirty_xfer = false;
  InvalidateBound();
}
static void EndRendering() {
  if (!s_rendering) return;
  vkCmdEndRendering(s_cmd);
  s_rendering = false;
  s_dirty_rt = true;
}
// Makes attachment and transfer writes visible to what follows.
static void Submit(bool end_frame, VkSemaphore wait = VK_NULL_HANDLE, VkSemaphore signal = VK_NULL_HANDLE);
static void Sync(bool for_transfer) {
  if (s_dg == 1 || s_dg == 6) {
    MemBarrier(s_cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    s_dirty_rt = s_dirty_xfer = false;
    return;
  }
  if (s_dg == 2) {
    const uint64_t v = s_sub;
    Submit(false);
    WaitSub(v, 2000000000ull);
    return;
  }
  if (!s_dirty_rt && !s_dirty_xfer && !for_transfer) return;
  VkPipelineStageFlags2 ss = 0;
  VkAccessFlags2 sa = 0;
  if (s_dirty_rt) { ss |= kStRt; sa |= kAcRtW; }
  if (s_dirty_xfer) { ss |= kStXfer; sa |= VK_ACCESS_2_TRANSFER_WRITE_BIT; }
  if (for_transfer) ss |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;  // an image being sampled may be overwritten
  MemBarrier(s_cmd, ss, sa, kStRt | kStXfer | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT,
             kAcRt | kAcXfer | VK_ACCESS_2_SHADER_READ_BIT);
  s_dirty_rt = s_dirty_xfer = false;
  ++s_st_barriers;
}
static void Submit(bool end_frame, VkSemaphore wait, VkSemaphore signal) {
  EndRendering();
  if (s_up_used)
    MemBarrier(s_up, kStXfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
               VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
  // writes for later host reads (glReadPixels, PBOs)
  MemBarrier(s_cmd, kStXfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
  Check(vkEndCommandBuffer(s_up), "vkEndCommandBuffer(up)");
  Check(vkEndCommandBuffer(s_cmd), "vkEndCommandBuffer");
  const uint64_t t0 = NowNs();
  VkCommandBufferSubmitInfo ci[2] = {{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO}};
  ci[0].commandBuffer = s_up;
  ci[1].commandBuffer = s_cmd;
  VkSemaphoreSubmitInfo sg[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
  sg[0].semaphore = s_tl;
  sg[0].value = s_sub;
  sg[0].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  sg[1].semaphore = signal;
  sg[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkSemaphoreSubmitInfo wt = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  wt.semaphore = wait;
  wt.stageMask = kStXfer;
  VkSubmitInfo2 si = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  si.waitSemaphoreInfoCount = wait ? 1 : 0;
  si.pWaitSemaphoreInfos = &wt;
  si.commandBufferInfoCount = 2;
  si.pCommandBufferInfos = ci;
  si.signalSemaphoreInfoCount = signal ? 2 : 1;
  si.pSignalSemaphoreInfos = sg;
  if (!Check(vkQueueSubmit2(s_q, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit2")) s_sub_done = s_sub;
  s_st_submit_ns += NowNs() - t0;
  ++s_submits;
  if (end_frame) s_inflight.push_back({s_seq, s_sub});
  ++s_sub;
  BeginCmds();
}
static void Finish() {
  const uint64_t v = s_sub;
  Submit(false);
  while (!WaitSub(v, 2000000000ull)) Log("glFinish: the GPU is still busy after 2 s");
}

// ============================================================ samplers
struct SamplerKey {
  GLint minf, magf, ws, wt;
  bool operator<(const SamplerKey& o) const { return std::memcmp(this, &o, sizeof *this) < 0; }
};
static std::map<SamplerKey, VkSampler> s_samplers;
static VkSamplerAddressMode Wrap(GLint w) {
  return w == GL_REPEAT ? VK_SAMPLER_ADDRESS_MODE_REPEAT : w == GL_MIRRORED_REPEAT ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
                                                                                 : VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
}
static VkSampler SamplerFor(const SamplerKey& k) {
  auto it = s_samplers.find(k);
  if (it != s_samplers.end()) return it->second;
  VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  si.magFilter = k.magf == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.minFilter = (k.minf == GL_LINEAR || k.minf == GL_LINEAR_MIPMAP_NEAREST || k.minf == GL_LINEAR_MIPMAP_LINEAR)
                     ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;  // the runtime has no mipmaps
  si.maxLod = 0.25f;                               // keeps the min/mag choice with one level (Vulkan spec note)
  si.addressModeU = Wrap(k.ws);
  si.addressModeV = Wrap(k.wt);
  si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  VkSampler s = VK_NULL_HANDLE;
  Check(vkCreateSampler(s_dev, &si, nullptr, &s), "vkCreateSampler");
  s_samplers[k] = s;
  return s;
}

// ============================================================ GL objects
template <class T>
struct Table {
  std::vector<std::unique_ptr<T>> v{1};  // 0 = none
  std::vector<GLuint> freeids;
  GLuint Gen() {
    if (!freeids.empty()) { GLuint id = freeids.back(); freeids.pop_back(); v[id].reset(new T()); return id; }
    v.emplace_back(new T());
    return (GLuint)v.size() - 1;
  }
  T* Get(GLuint id) { return id && id < v.size() ? v[id].get() : nullptr; }
  void Del(GLuint id) { if (id && id < v.size() && v[id]) { v[id].reset(); freeids.push_back(id); } }
};

struct Buf {
  Alloc mem;
  uint32_t size = 0;
  bool heap = false;  // own memory (freed deferred); else from the data ring
  uint64_t gpu_write = 0;  // submission of the last glReadPixels into it
};
struct Tex {
  GLenum target = 0;
  uint32_t w = 0, h = 0;
  VkFormat fmt = VK_FORMAT_UNDEFINED;
  Alloc mem;
  VkImage img = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;    // images
  VkBufferView bview = VK_NULL_HANDLE;  // GL_TEXTURE_BUFFER
  uint64_t used_sub = 0;                // last submission whose main command buffer touches it
  uint64_t rt_sub = 0;                  // last submission that rendered to it (diagnostics)
  uint64_t up_sub = 0;                  // last submission with an upload in `up`
  bool ok = false;
  GLint minf = GL_NEAREST_MIPMAP_LINEAR, magf = GL_LINEAR, ws = GL_REPEAT, wt = GL_REPEAT;
};
struct Rbo { Tex t; };
struct Fbo { GLuint color = 0, depth_rbo = 0, depth_tex = 0; };
struct Sampler { GLint minf = GL_NEAREST_MIPMAP_LINEAR, magf = GL_LINEAR, ws = GL_REPEAT, wt = GL_REPEAT; };
struct Attrib { bool en = false; GLint size = 4; GLenum type = GL_FLOAT; bool norm = false, integer = false; GLsizei stride = 0; uintptr_t off = 0; GLuint buf = 0; GLuint divisor = 0; };
struct Vao { Attrib a[16]; GLuint ebo = 0; };

struct Code {  // one compiled shader, shared by every program with the same converted text
  VkShaderModule mod = VK_NULL_HANDLE;
  uint64_t key = 0;
  dkglsl::Reflection refl;
  uint32_t nsmp = 0, bufmask = 0;  // samplers by binding; bit = texel buffer
  uint32_t in_mask = 0, in_uint = 0;  // vertex inputs the shader declares, by location; bit = integer
  bool ok = false;
};
struct Shd {
  GLenum type = 0;
  std::string src;
  Code* code = nullptr;
  bool compiled = false;
  std::string log;
};
struct StageProg {
  Code* code = nullptr;
  std::vector<uint8_t> ubo;
  Alloc ubo_mem;           // copy in the data ring with the current contents
  uint64_t ubo_seq = 0;    // frame that copy belongs to
  uint32_t dlo = ~0u, dhi = 0;  // dirty range
  uint8_t unit[32] = {};   // sampler binding -> texture unit
};
struct Loc { std::string name; int u[2] = {-1, -1}; int smp[2] = {-1, -1}; };
struct Prog {
  std::vector<GLuint> shaders;
  bool separable = false, linked = false;
  std::string log;
  StageProg st[2];  // 0 VS, 1 FS
  std::vector<Loc> locs;
};
struct Pipe { GLuint vs = 0, fs = 0; };
struct FenceObj { uint64_t sub = 0; };

static Table<Buf> s_bufs;
static Table<Tex> s_texs;
static Table<Rbo> s_rbos;
static Table<Fbo> s_fbos;
static Table<Sampler> s_smps;
static Table<Vao> s_vaos;
static Table<Shd> s_shds;
static Table<Prog> s_progs;
static Table<Pipe> s_pipes;
constexpr GLuint kProgBase = 0x100000;  // programs and shaders share the GL name space

// ============================================================ GL state
struct State {
  GLuint array_buf = 0, pack_buf = 0, texbuf_bind = 0, vao = 0;
  GLuint draw_fbo = 0, read_fbo = 0, rbo = 0;
  GLuint prog = 0, pipe = 0;
  int active_unit = 0;
  GLuint tex2d[32] = {}, texbuf[32] = {}, smp[32] = {};
  bool blend = false, depth_test = false, cull = false, scissor = false, logic = false, depth_clamp = false,
       raster_discard = false;
  GLenum blend_eq_rgb = GL_FUNC_ADD, blend_eq_a = GL_FUNC_ADD;
  GLenum bsrc_rgb = GL_ONE, bdst_rgb = GL_ZERO, bsrc_a = GL_ONE, bdst_a = GL_ZERO;
  GLenum depth_func = GL_LESS;
  bool depth_mask = true;
  bool cmask[4] = {true, true, true, true};
  GLenum logic_op = GL_COPY;
  GLenum cull_face = GL_BACK, front_face = GL_CCW;
  GLint vp[4] = {0, 0, 0, 0};
  float vpf[4] = {0, 0, 0, 0};  // viewport en float (glViewportIndexedf, resolución fraccionaria del frente RES)
  double dr[2] = {0.0, 1.0};
  GLint sc[4] = {0, 0, 0, 0};
  float clear_color[4] = {0, 0, 0, 0};
  double clear_depth = 1.0;
  GLint pack_align = 4, unpack_align = 4;
  GLenum error = GL_NO_ERROR;
};
static State g;
static Vao s_default_vao;

static bool s_rt_changed = false;  // attachments may have changed under the same pointers


// ============================================================ framebuffer 0
// An image of our own, blitted (flipped) to the swapchain in SwapBuffers.
static int kFbW = 1920, kFbH = 1080;
static Tex s_fb, s_fbdepth, s_black;
static Alloc s_zero;  // zeros: the "buffer" of disabled attributes
static int s_swap_interval = 1;

// ============================================================ shaders: GLSL -> SPIR-V, cached on disk
static std::unordered_map<uint64_t, Code*> s_code;
static std::unordered_map<uint64_t, std::vector<uint8_t>> s_disk;
static FILE* s_diskf = nullptr;
static std::string s_cache_dir;
static uint64_t Fnv(const void* p, size_t n, uint64_t h = 14695981039346656037ull) { return dkglsl::Fnv64(p, n, h); }
constexpr char kSpvMagic[5] = "VKS1";
static void DiskInit() {
  const char* sc = std::getenv("NWII_SHADERCACHE");
  std::string path = sc ? sc : "shadercache.bin";
  const size_t sl = path.find_last_of('/');
  s_cache_dir = sl == std::string::npos ? std::string() : path.substr(0, sl + 1);
  path = s_cache_dir + "spvcache.bin";
  if (FILE* f = std::fopen(path.c_str(), "rb")) {
    char magic[4];
    long good = 0;
    if (std::fread(magic, 1, 4, f) == 4 && !std::memcmp(magic, kSpvMagic, 4)) {
      good = 4;
      for (;;) {
        uint64_t key;
        uint32_t len;
        if (std::fread(&key, 8, 1, f) != 1 || std::fread(&len, 4, 1, f) != 1 || len > (4u << 20) || (len & 3)) break;
        std::vector<uint8_t> d(len);
        if (std::fread(d.data(), 1, len, f) != len) break;
        // a damaged record must never reach the driver
        uint32_t w0 = 0;
        if (len >= 20) std::memcpy(&w0, d.data(), 4);
        if (w0 != 0x07230203u) break;
        s_disk[key] = std::move(d);
        good += 12 + (long)len;
      }
    }
    std::fseek(f, 0, SEEK_END);
    const long total = std::ftell(f);
    std::fclose(f);
    if (good != total)  // a torn record at the end (closed while writing): rewrite the good ones
      if (FILE* w = std::fopen(path.c_str(), "wb")) {
        std::fwrite(kSpvMagic, 1, 4, w);
        for (const auto& kv : s_disk) {
          const uint32_t len = (uint32_t)kv.second.size();
          std::fwrite(&kv.first, 8, 1, w);
          std::fwrite(&len, 4, 1, w);
          std::fwrite(kv.second.data(), 1, len, w);
        }
        std::fclose(w);
      }
  }
  s_diskf = std::fopen(path.c_str(), "ab");
  if (s_diskf && std::ftell(s_diskf) == 0) std::fwrite(kSpvMagic, 1, 4, s_diskf);
  Log("SPIR-V cache %s: %zu shaders", path.c_str(), s_disk.size());
}

static void ReplaceAll(std::string& s, const std::string& a, const std::string& b) {
  for (size_t p = 0; (p = s.find(a, p)) != std::string::npos; p += b.size()) s.replace(p, a.size(), b);
}
constexpr uint32_t kVsSmpBase = 2, kFsSmpBase = 10;
constexpr uint32_t kMaxVsSmp = kFsSmpBase - kVsSmpBase, kMaxFsSmp = 16;
// dk_glsl's output (GLSL 4.60 with a uniform block and explicit bindings per stage) -> Vulkan GLSL.
static std::string ToVulkan(std::string s, dkglsl::Stage st, const dkglsl::Reflection& r) {
  const bool vs = st == dkglsl::Vertex;
  ReplaceAll(s, "layout(std140, binding = 0) uniform DkUniforms",
             vs ? "layout(std140, set = 0, binding = 0) uniform VkUniformsV" : "layout(std140, set = 0, binding = 1) uniform VkUniformsF");
  for (int i = (int)r.samplers.size() - 1; i >= 0; --i)
    ReplaceAll(s, "layout(binding = " + std::to_string(i) + ") uniform",
               "layout(set = 0, binding = " + std::to_string((vs ? kVsSmpBase : kFsSmpBase) + i) + " + 0) uniform");
  if (vs) {
    ReplaceAll(s, "gl_VertexID", "gl_VertexIndex");
    const size_t m = s.find("void main()");
    const size_t open = m == std::string::npos ? m : s.find('{', m);
    if (open != std::string::npos) {
      s.replace(m, open + 1 - m, "void vkgl_body() {");
      s += "\nvoid main() {\n  vkgl_body();\n  gl_PointSize = 1.0;\n";
      if (!s_caps.clip_control) s += "  gl_Position.z = (gl_Position.z + gl_Position.w) * 0.5;\n";
      s += "}\n";
    }
  }
  return s;
}
static const TBuiltInResource* Limits() {
  static TBuiltInResource r = [] {
    TBuiltInResource x = {};
    x.maxLights = 32; x.maxClipPlanes = 6; x.maxTextureUnits = 32; x.maxTextureCoords = 32; x.maxVertexAttribs = 64;
    x.maxVertexUniformComponents = 4096; x.maxVaryingFloats = 64; x.maxVertexTextureImageUnits = 32;
    x.maxCombinedTextureImageUnits = 80; x.maxTextureImageUnits = 32; x.maxFragmentUniformComponents = 4096;
    x.maxDrawBuffers = 32; x.maxVertexUniformVectors = 128; x.maxVaryingVectors = 8; x.maxFragmentUniformVectors = 16;
    x.maxVertexOutputVectors = 16; x.maxFragmentInputVectors = 15; x.minProgramTexelOffset = -8; x.maxProgramTexelOffset = 7;
    x.maxClipDistances = 8; x.maxVaryingComponents = 60; x.maxVertexOutputComponents = 64; x.maxFragmentInputComponents = 128;
    x.maxCombinedImageUnitsAndFragmentOutputs = 8; x.maxCombinedShaderOutputResources = 8;
    x.maxCullDistances = 8; x.maxCombinedClipAndCullDistances = 8; x.maxSamples = 4; x.maxDualSourceDrawBuffersEXT = 1;
    x.limits.nonInductiveForLoops = x.limits.whileLoops = x.limits.doWhileLoops = true;
    x.limits.generalUniformIndexing = x.limits.generalAttributeMatrixVectorIndexing = x.limits.generalVaryingIndexing = true;
    x.limits.generalSamplerIndexing = x.limits.generalVariableIndexing = x.limits.generalConstantMatrixVectorIndexing = true;
    return x;
  }();
  return &r;
}
struct Job { std::string glsl; int stage; std::vector<uint8_t> out; std::string log; bool ok = false; };
static void Compile(Job* j) {
  const EShLanguage lang = j->stage == dkglsl::Vertex ? EShLangVertex : EShLangFragment;
  glslang::TShader sh(lang);
  const char* src = j->glsl.c_str();
  sh.setStrings(&src, 1);
  sh.setEnvInput(glslang::EShSourceGlsl, lang, glslang::EShClientVulkan, 100);
  sh.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_2);
  sh.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_5);
  const EShMessages msg = (EShMessages)(EShMsgSpvRules | EShMsgVulkanRules);
  if (!sh.parse(Limits(), 460, false, msg)) { j->log = sh.getInfoLog(); return; }
  glslang::TProgram pr;
  pr.addShader(&sh);
  if (!pr.link(msg)) { j->log = pr.getInfoLog(); return; }
  std::vector<unsigned int> spv;
  glslang::SpvOptions opt;
  opt.disableOptimizer = true;
  glslang::GlslangToSpv(*pr.getIntermediate(lang), spv, &opt);
  j->out.resize(spv.size() * 4);
  std::memcpy(j->out.data(), spv.data(), j->out.size());
  j->ok = !spv.empty();
}
#ifdef __SWITCH__
static void JobThread(void* p) { Compile((Job*)p); }
#endif
static uint64_t s_compile_us = 0;
static int s_compiles = 0;
// Vertex inputs by location. Vulkan leaves an input without data undefined (GL gives it 0,0,0,1): PrepareDraw fills them.
static void VertexInputs(const std::string& s, Code* c) {
  static const char kLoc[] = "layout(location = ";
  for (size_t p = s.find(kLoc); p != std::string::npos; p = s.find(kLoc, p + 1)) {
    int loc = -1, used = 0;
    char type[32] = "";
    if (std::sscanf(s.c_str() + p + sizeof kLoc - 1, "%d) in %31s%n", &loc, type, &used) != 2 || loc < 0 || loc > 15) continue;
    c->in_mask |= 1u << loc;
    if (!std::strncmp(type, "uint", 4) || !std::strncmp(type, "uvec", 4)) c->in_uint |= 1u << loc;
  }
}
static Code* GetCode(const std::string& src, GLenum type, std::string& log) {
  const dkglsl::Stage st = type == GL_VERTEX_SHADER ? dkglsl::Vertex : dkglsl::Fragment;
  dkglsl::Reflection refl;
  const std::string conv = ToVulkan(dkglsl::Convert(src, st, refl), st, refl);
  const uint64_t key = Fnv(conv.data(), conv.size(), Fnv("vkgl 1", 6));
  auto it = s_code.find(key);
  if (it != s_code.end()) return it->second;
  if (!refl.error.empty()) Log("GLSL conversion: %s", refl.error.c_str());
  if (refl.samplers.size() > (st == dkglsl::Vertex ? kMaxVsSmp : kMaxFsSmp)) { log = "too many samplers"; return nullptr; }
  auto dit = s_disk.find(key);
  if (dit == s_disk.end()) {
    Job j;
    j.glsl = conv;
    j.stage = (int)st;
    const uint64_t t0 = NowNs();
#ifdef __SWITCH__
    Thread t;  // glslang needs more stack than the main thread has
    if (R_FAILED(threadCreate(&t, JobThread, &j, nullptr, 8 << 20, 0x2C, -2))) { log = "threadCreate"; return nullptr; }
    threadStart(&t);
    threadWaitForExit(&t);
    threadClose(&t);
#else
    Compile(&j);
#endif
    if (!j.ok) {
      log = j.log.empty() ? "shader compilation failed" : j.log;
      Log("glslang FAILED (%s): %s\n%s", st == dkglsl::Vertex ? "VS" : "FS", log.c_str(), conv.c_str());
      return nullptr;
    }
    s_compile_us += (NowNs() - t0) / 1000;
    ++s_compiles;
    if (s_diskf) {
      const uint32_t len = (uint32_t)j.out.size();
      std::vector<uint8_t> rec(12 + len);
      std::memcpy(rec.data(), &key, 8);
      std::memcpy(rec.data() + 8, &len, 4);
      std::memcpy(rec.data() + 12, j.out.data(), len);
      std::fwrite(rec.data(), 1, rec.size(), s_diskf);
      std::fflush(s_diskf);
    }
    dit = s_disk.emplace(key, std::move(j.out)).first;
  }
  VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  mi.codeSize = dit->second.size();
  mi.pCode = (const uint32_t*)dit->second.data();
  Code* c = new Code();
  if (!Check(vkCreateShaderModule(s_dev, &mi, nullptr, &c->mod), "vkCreateShaderModule")) { delete c; log = "shader module"; return nullptr; }
  c->refl = refl;
  c->key = key;
  c->nsmp = (uint32_t)refl.samplers.size();
  for (const auto& s : refl.samplers) if (s.buffer) c->bufmask |= 1u << s.binding;
  if (st == dkglsl::Vertex) VertexInputs(conv, c);
  c->ok = true;
  s_code[key] = c;
  return c;
}

// ============================================================ images
static bool IsDepth(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }
static VkImageAspectFlags AspectOf(VkFormat f) { return IsDepth(f) ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT; }
static void ReleaseImage(Tex& t) {
  if (t.img || t.view || t.bview) {
    Deferred d;
    d.seq = s_seq;
    if (t.img) d.a = t.mem;  // a texel buffer does not own its memory
    d.img = t.img;
    d.view = t.view;
    d.bview = t.bview;
    s_deferred.push_back(d);
  }
  t.img = VK_NULL_HANDLE; t.view = VK_NULL_HANDLE; t.bview = VK_NULL_HANDLE;
  t.mem = Alloc();
  t.ok = false;
}
static void ToGeneral(VkCommandBuffer c, VkImage img, VkImageAspectFlags asp) {
  VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  ib.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
  ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
  ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  ib.image = img;
  ib.subresourceRange = {asp, 0, 1, 0, 1};
  VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  di.imageMemoryBarrierCount = 1;
  di.pImageMemoryBarriers = &ib;
  vkCmdPipelineBarrier2(c, &di);
}
static bool MakeImage(Tex& t, uint32_t w, uint32_t h, VkFormat fmt) {
  ReleaseImage(t);
  t.w = w; t.h = h; t.fmt = fmt;
  VkImageCreateInfo ii = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = fmt;
  ii.extent = {w, h, 1};
  ii.mipLevels = ii.arrayLayers = 1;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
             (IsDepth(fmt) ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  if (!Check(vkCreateImage(s_dev, &ii, nullptr, &t.img), "vkCreateImage")) { t.img = VK_NULL_HANDLE; return false; }
  VkMemoryRequirements mr;
  vkGetImageMemoryRequirements(s_dev, t.img, &mr);
  t.mem = s_heaps[kHeapImage].Allocate((uint32_t)mr.size, (uint32_t)mr.alignment, mr.memoryTypeBits);
  if (!t.mem) { vkDestroyImage(s_dev, t.img, nullptr); t.img = VK_NULL_HANDLE; return false; }
  vkBindImageMemory(s_dev, t.img, t.mem.mem, t.mem.off);
  VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  vi.image = t.img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = fmt;
  // one view for both uses: an attachment view needs depth + stencil, nothing samples depth
  vi.subresourceRange = {AspectOf(fmt), 0, 1, 0, 1};
  Check(vkCreateImageView(s_dev, &vi, nullptr, &t.view), "vkCreateImageView");
  ToGeneral(s_up, t.img, AspectOf(fmt));
  s_up_used = true;
  t.used_sub = 0;
  t.ok = t.view != VK_NULL_HANDLE;
  return t.ok;
}
static void Upload(Tex& t, int x, int y, int w, int h, GLenum format, const void* data) {
  if (!data || w <= 0 || h <= 0 || !t.ok) return;
  if (x < 0 || y < 0 || (uint32_t)(x + w) > t.w || (uint32_t)(y + h) > t.h) { Log("texture upload out of bounds: skipped"); return; }
  if (format != GL_RGBA && format != GL_RGBA8) { Log("glTex*Image: format 0x%x not supported", format); return; }
  const uint32_t row = (uint32_t)w * 4;
  static const bool s_big = std::getenv("NWII_VK_TEXLOG") != nullptr;  // diagnostics: uploads over 2 MB
  if (s_big && row * h > (2u << 20)) Log("upload %dx%d = %u KB (frame %llu)", w, h, (row * h) >> 10, (unsigned long long)s_seq);
  Alloc st = s_dataring.Take(row * h, 256);
  if (!st) {
    st = s_heaps[kHeapData].Allocate(row * h, 256);
    if (!st) return;
    FreeLater(st);
  }
  const uint32_t src_row = (row + g.unpack_align - 1) & ~(uint32_t)(g.unpack_align - 1);
  if (src_row == row) std::memcpy(st.cpu, data, (size_t)row * h);
  else for (int r = 0; r < h; ++r) std::memcpy(st.cpu + (size_t)r * row, (const uint8_t*)data + (size_t)r * src_row, row);
  VkBufferImageCopy c = {};
  c.bufferOffset = st.off;
  c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  c.imageOffset = {x, y, 0};
  c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
  if (t.used_sub != s_sub && s_dg != 5 && s_dg != 6) {  // not touched by the draws recorded so far: upload ahead of them, no pass break
    if (t.up_sub == s_sub) MemBarrier(s_up, kStXfer, VK_ACCESS_2_TRANSFER_WRITE_BIT, kStXfer, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdCopyBufferToImage(s_up, st.buf, t.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    t.up_sub = s_sub;
    s_up_used = true;
  } else {
    EndRendering();
    Sync(true);
    vkCmdCopyBufferToImage(s_cmd, st.buf, t.img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    s_dirty_xfer = true;
  }
}

// ============================================================ descriptor and pipeline layouts
// Set 0, push descriptors: 0 VS uniforms, 1 FS uniforms, 2.. VS samplers, 10.. FS samplers.
struct Layout { VkDescriptorSetLayout set; VkPipelineLayout pipe; };
static std::unordered_map<uint32_t, Layout> s_layouts;
static uint32_t LayoutSig(const Code* vs, const Code* fs) {
  const uint32_t nf = fs->nsmp <= 8 ? 8 : fs->nsmp;
  return vs->nsmp | ((vs->bufmask & 0xFF) << 8) | (nf << 16);
}
static const Layout& LayoutFor(uint32_t sig) {
  auto it = s_layouts.find(sig);
  if (it != s_layouts.end()) return it->second;
  std::vector<VkDescriptorSetLayoutBinding> b;
  b.push_back({0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr});
  b.push_back({1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
  for (uint32_t i = 0; i < (sig & 0xFF); ++i)
    b.push_back({kVsSmpBase + i, (sig >> 8 >> i) & 1 ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr});
  for (uint32_t i = 0; i < ((sig >> 16) & 0xFF); ++i)
    b.push_back({kFsSmpBase + i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
  VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
  li.bindingCount = (uint32_t)b.size();
  li.pBindings = b.data();
  Layout l = {};
  Check(vkCreateDescriptorSetLayout(s_dev, &li, nullptr, &l.set), "vkCreateDescriptorSetLayout");
  VkPipelineLayoutCreateInfo pi = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pi.setLayoutCount = 1;
  pi.pSetLayouts = &l.set;
  Check(vkCreatePipelineLayout(s_dev, &pi, nullptr, &l.pipe), "vkCreatePipelineLayout");
  return s_layouts[sig] = l;
}

// ============================================================ pipelines
struct VtxAttr { uint8_t fmt = 0, inst = 0; uint16_t stride = 0; };  // fmt: VkFormat (all used ones are < 256)
struct PKey {
  uint64_t vs = 0, fs = 0;
  uint32_t sig = 0;
  uint8_t topo = 0, has_color = 0, has_depth = 0, uint_rt = 0;
  uint8_t clamp = 0, logic_en = 0, logic_op = 0, cmask = 0;
  uint8_t blend = 0, eq_rgb = 0, eq_a = 0, src_rgb = 0, dst_rgb = 0, src_a = 0, dst_a = 0, nattr = 0;
  VtxAttr at[16];
};
static_assert(sizeof(PKey) == 16 + 4 + 16 + 4 * 16 + 4, "PKey must not have hidden padding");
struct PKeyHash { size_t operator()(const PKey& k) const { return (size_t)Fnv(&k, sizeof k); } };
struct PKeyEq { bool operator()(const PKey& a, const PKey& b) const { return !std::memcmp(&a, &b, sizeof a); } };
static std::unordered_map<PKey, VkPipeline, PKeyHash, PKeyEq> s_pipelines;
static VkPipelineCache s_pcache;
static std::atomic<uint64_t> s_pipe_us{0};  // the start-up workers count too
static std::atomic<int> s_pipe_n{0};
static int s_pipe_unsaved = 0;

static VkBlendFactor BF(GLenum f) {
  switch (f) {
    case GL_ZERO: return VK_BLEND_FACTOR_ZERO;
    case GL_ONE: return VK_BLEND_FACTOR_ONE;
    case GL_SRC_COLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case GL_ONE_MINUS_SRC_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case GL_SRC_ALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case GL_ONE_MINUS_SRC_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case GL_DST_ALPHA: return VK_BLEND_FACTOR_DST_ALPHA;
    case GL_ONE_MINUS_DST_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case GL_DST_COLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case GL_ONE_MINUS_DST_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case GL_SRC_ALPHA_SATURATE: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case GL_SRC1_COLOR: return VK_BLEND_FACTOR_SRC1_COLOR;
    case GL_ONE_MINUS_SRC1_COLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case GL_SRC1_ALPHA: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case GL_ONE_MINUS_SRC1_ALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default: return VK_BLEND_FACTOR_ONE;
  }
}
static VkBlendOp BO(GLenum e) {
  switch (e) {
    case GL_FUNC_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case GL_FUNC_REVERSE_SUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case GL_MIN: return VK_BLEND_OP_MIN;
    case GL_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
  }
}
static VkLogicOp LO(GLenum op) {
  switch (op) {  // GL and Vulkan order them differently
    case GL_CLEAR: return VK_LOGIC_OP_CLEAR;
    case GL_AND: return VK_LOGIC_OP_AND;
    case GL_AND_REVERSE: return VK_LOGIC_OP_AND_REVERSE;
    case GL_COPY: return VK_LOGIC_OP_COPY;
    case GL_AND_INVERTED: return VK_LOGIC_OP_AND_INVERTED;
    case GL_NOOP: return VK_LOGIC_OP_NO_OP;
    case GL_XOR: return VK_LOGIC_OP_XOR;
    case GL_OR: return VK_LOGIC_OP_OR;
    case GL_NOR: return VK_LOGIC_OP_NOR;
    case GL_EQUIV: return VK_LOGIC_OP_EQUIVALENT;
    case GL_INVERT: return VK_LOGIC_OP_INVERT;
    case GL_OR_REVERSE: return VK_LOGIC_OP_OR_REVERSE;
    case GL_COPY_INVERTED: return VK_LOGIC_OP_COPY_INVERTED;
    case GL_OR_INVERTED: return VK_LOGIC_OP_OR_INVERTED;
    case GL_NAND: return VK_LOGIC_OP_NAND;
    case GL_SET: return VK_LOGIC_OP_SET;
    default: return VK_LOGIC_OP_COPY;
  }
}
static VkCompareOp CO(GLenum f) { return (VkCompareOp)(f - GL_NEVER); }  // same order
static VkPrimitiveTopology Prim(GLenum m) {
  switch (m) {
    case GL_POINTS: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case GL_LINES: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case GL_LINE_STRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case GL_TRIANGLE_STRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case GL_TRIANGLE_FAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  }
}
static uint8_t TopoClass(VkPrimitiveTopology t) {
  return t == VK_PRIMITIVE_TOPOLOGY_POINT_LIST ? 0 : t <= VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ? 1 : 2;
}

// Thread safe: touches no table of ours.
static VkPipeline CreatePipeline(const PKey& k, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout) {
  VkPipelineShaderStageCreateInfo st[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
  st[0].stage = VK_SHADER_STAGE_VERTEX_BIT; st[0].module = vs; st[0].pName = "main";
  st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT; st[1].module = fs; st[1].pName = "main";
  VkVertexInputBindingDescription vb[16];
  VkVertexInputAttributeDescription va[16];
  for (int i = 0; i < k.nattr; ++i) {
    vb[i] = {(uint32_t)i, k.at[i].stride, k.at[i].inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    va[i] = {(uint32_t)i, (uint32_t)i, (VkFormat)k.at[i].fmt, 0};
  }
  VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  vi.vertexBindingDescriptionCount = vi.vertexAttributeDescriptionCount = k.nattr;
  vi.pVertexBindingDescriptions = vb;
  vi.pVertexAttributeDescriptions = va;
  VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = k.topo == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : k.topo == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = vp.scissorCount = 1;
  VkPipelineViewportDepthClipControlCreateInfoEXT cc = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_DEPTH_CLIP_CONTROL_CREATE_INFO_EXT};
  cc.negativeOneToOne = VK_TRUE;
  if (s_caps.clip_control) vp.pNext = &cc;
  VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.depthClampEnable = k.clamp;
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  ds.maxDepthBounds = 1.0f;
  VkPipelineColorBlendAttachmentState ba = {};
  ba.blendEnable = k.blend;
  ba.srcColorBlendFactor = (VkBlendFactor)k.src_rgb; ba.dstColorBlendFactor = (VkBlendFactor)k.dst_rgb;
  ba.srcAlphaBlendFactor = (VkBlendFactor)k.src_a; ba.dstAlphaBlendFactor = (VkBlendFactor)k.dst_a;
  ba.colorBlendOp = (VkBlendOp)k.eq_rgb; ba.alphaBlendOp = (VkBlendOp)k.eq_a;
  ba.colorWriteMask = k.cmask;
  VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  cb.logicOpEnable = k.logic_en;
  cb.logicOp = (VkLogicOp)k.logic_op;
  cb.attachmentCount = k.has_color;
  cb.pAttachments = &ba;
  std::vector<VkDynamicState> dy = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_CULL_MODE,
      VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
  if (s_caps.dyn_blend) {
    dy.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT);
    dy.push_back(VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT);
    dy.push_back(VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT);
  }
  if (s_caps.dyn_logicop) dy.push_back(VK_DYNAMIC_STATE_LOGIC_OP_EXT);
  if (s_caps.dyn_logic_en) dy.push_back(VK_DYNAMIC_STATE_LOGIC_OP_ENABLE_EXT);
  if (s_caps.dyn_clamp) dy.push_back(VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT);
  if (s_caps.dyn_vertex) dy.push_back(VK_DYNAMIC_STATE_VERTEX_INPUT_EXT);
  VkPipelineDynamicStateCreateInfo dn = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dn.dynamicStateCount = (uint32_t)dy.size();
  dn.pDynamicStates = dy.data();
  const VkFormat cf = k.uint_rt ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R8G8B8A8_UNORM;
  VkPipelineRenderingCreateInfo ri = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
  ri.colorAttachmentCount = k.has_color;
  ri.pColorAttachmentFormats = &cf;
  if (k.has_depth) ri.depthAttachmentFormat = s_depth_fmt;
  VkGraphicsPipelineCreateInfo gi = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  gi.pNext = &ri;
  gi.stageCount = 2;
  gi.pStages = st;
  gi.pVertexInputState = &vi;
  gi.pInputAssemblyState = &ia;
  gi.pViewportState = &vp;
  gi.pRasterizationState = &rs;
  gi.pMultisampleState = &ms;
  gi.pDepthStencilState = &ds;
  gi.pColorBlendState = &cb;
  gi.pDynamicState = &dn;
  gi.layout = layout;
  VkPipeline p = VK_NULL_HANDLE;
  const uint64_t t0 = NowNs();
  if (!Check(vkCreateGraphicsPipelines(s_dev, s_pcache, 1, &gi, nullptr, &p), "vkCreateGraphicsPipelines")) p = VK_NULL_HANDLE;
  s_pipe_us += (NowNs() - t0) / 1000;
  ++s_pipe_n;
  return p;
}

// ---- files: <cache>/vkpipes.bin (keys, to build every pipeline seen before at start-up) and vkcache.bin (driver cache)
struct FileHdr { char magic[4]; uint32_t n; uint64_t sum; };
static bool ReadFile(const std::string& path, const char* magic, std::vector<uint8_t>& d) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  FileHdr h;
  bool ok = std::fread(&h, sizeof h, 1, f) == 1 && !std::memcmp(h.magic, magic, 4) && h.n <= (256u << 20);
  if (ok) {
    d.resize(h.n);
    ok = std::fread(d.data(), 1, h.n, f) == h.n && Fnv(d.data(), h.n) == h.sum;
  }
  std::fclose(f);
  if (!ok) d.clear();
  return ok;
}
static void WriteFile(const std::string& path, const char* magic, const void* p, size_t n) {
  const std::string tmp = path + ".tmp";
  FILE* f = std::fopen(tmp.c_str(), "wb");
  if (!f) return;
  FileHdr h;
  std::memcpy(h.magic, magic, 4);
  h.n = (uint32_t)n;
  h.sum = Fnv(p, n);
  const bool ok = std::fwrite(&h, sizeof h, 1, f) == 1 && std::fwrite(p, 1, n, f) == n;
  std::fclose(f);
  if (ok) { std::remove(path.c_str()); std::rename(tmp.c_str(), path.c_str()); }  // FAT: rename does not replace
}
static void SavePipelines() {
  if (!s_pipe_unsaved) return;
  std::vector<PKey> keys;
  for (const auto& kv : s_pipelines) if (kv.second) keys.push_back(kv.first);
  WriteFile(s_cache_dir + "vkpipes.bin", "VKP1", keys.data(), keys.size() * sizeof(PKey));
  size_t n = 0;
  if (vkGetPipelineCacheData(s_dev, s_pcache, &n, nullptr) == VK_SUCCESS && n) {
    std::vector<uint8_t> d(n);
    if (vkGetPipelineCacheData(s_dev, s_pcache, &n, d.data()) == VK_SUCCESS) WriteFile(s_cache_dir + "vkcache.bin", "VKC1", d.data(), n);
  }
  s_pipe_unsaved = 0;
}
static VkShaderModule DiskModule(uint64_t key) {
  static std::unordered_map<uint64_t, VkShaderModule> mods;
  auto it = mods.find(key);
  if (it != mods.end()) return it->second;
  VkShaderModule m = VK_NULL_HANDLE;
  auto d = s_disk.find(key);
  if (d != s_disk.end()) {
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = d->second.size();
    mi.pCode = (const uint32_t*)d->second.data();
    if (vkCreateShaderModule(s_dev, &mi, nullptr, &m) != VK_SUCCESS) m = VK_NULL_HANDLE;
  }
  return mods[key] = m;
}
// Start-up: every pipeline seen before is built by worker threads, one per core this thread is not on (Switch 2, no driver
// cache yet: ~65 ms each). The renderer shows the progress bar meanwhile (BootBuild); a draw that comes first waits.
// <cache>/vkbuild.tmp exists while they run: found at start-up (it crashed or was closed), that boot uses one thread.
struct BuildJob { PKey k; VkShaderModule vs, fs; VkPipelineLayout layout; VkPipeline p; };
static std::vector<BuildJob> s_build;  // not empty: workers running
static std::atomic<size_t> s_build_next{0}, s_build_done{0};
static uint64_t s_build_t0 = 0;
static size_t s_build_cache = 0;
static void FinishBuild();
static void BuildWork() {
  for (size_t i; (i = s_build_next.fetch_add(1)) < s_build.size();) {
    BuildJob& j = s_build[i];
    j.p = CreatePipeline(j.k, j.vs, j.fs, j.layout);
    s_build_done.fetch_add(1);
  }
}
#ifdef __SWITCH__
static std::deque<Thread> s_build_thr;
static void BuildThread(void*) { BuildWork(); }
#else
static std::vector<std::thread> s_build_thr;
#endif
static std::string BuildMark() { return s_cache_dir + "vkbuild.tmp"; }
static void StartBuild(size_t cache_bytes) {
  s_build_t0 = NowNs();
  s_build_cache = cache_bytes;
  s_build_next = s_build_done = 0;
  bool one = false;
  if (FILE* f = std::fopen(BuildMark().c_str(), "rb")) { std::fclose(f); one = true; }
  else if (FILE* w = std::fopen(BuildMark().c_str(), "wb")) std::fclose(w);
  if (const char* e = std::getenv("NWII_VK_BUILD_THREADS")) one = std::atoi(e) == 1;
#ifdef __SWITCH__
  u64 mask = 0;
  if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0))) mask = 7;
  const int self = svcGetCurrentProcessorNumber();
  for (int c = 0, n = 0; c < 8 && n < (one ? 1 : 4); ++c) {
    if (!(mask >> c & 1) || c == self) continue;
    s_build_thr.emplace_back();  // created in place: libnx keeps the address
    Thread* t = &s_build_thr.back();
    if (R_FAILED(threadCreate(t, BuildThread, nullptr, nullptr, 4 << 20, 0x2C, c))) { s_build_thr.pop_back(); continue; }
    if (R_FAILED(threadStart(t))) { threadClose(t); s_build_thr.pop_back(); continue; }
    ++n;
  }
#else
  const int n = one ? 1 : std::clamp((int)std::thread::hardware_concurrency() - 1, 1, 4);
  for (int i = 0; i < n; ++i) s_build_thr.emplace_back(BuildWork);
#endif
}
static void SavePipelines();
static void FinishBuild() {
  if (s_build.empty()) return;
  if (s_build_thr.empty()) BuildWork();  // no thread could be made
  const size_t threads = s_build_thr.size();
#ifdef __SWITCH__
  for (Thread& t : s_build_thr) { threadWaitForExit(&t); threadClose(&t); }
#else
  for (std::thread& t : s_build_thr) t.join();
#endif
  s_build_thr.clear();
  int n = 0;
  for (const BuildJob& j : s_build) {
    if (!j.p) continue;
    if (s_pipelines.emplace(j.k, j.p).second) ++n;
    else vkDestroyPipeline(s_dev, j.p, nullptr);
  }
  s_build.clear();
  s_build.shrink_to_fit();
  const double ms = (NowNs() - s_build_t0) / 1e6;
  Log("%d pipelines built at start-up in %.0f ms (%zu threads, driver cache %zu KB)", n, ms, threads, s_build_cache >> 10);
  if (!s_build_cache) { ++s_pipe_unsaved; SavePipelines(); }  // keep the work even if the game is closed right away
  std::remove(BuildMark().c_str());
}
bool BootBuild(int* done, int* total) {
  if (s_build.empty()) return false;
  *done = (int)s_build_done.load();
  *total = (int)s_build.size();
  if (*done < *total && !s_build_thr.empty()) return true;
  FinishBuild();
  return false;
}
static void LoadPipelines() {
  std::vector<uint8_t> d;
  VkPipelineCacheCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  if (ReadFile(s_cache_dir + "vkcache.bin", "VKC1", d)) { ci.initialDataSize = d.size(); ci.pInitialData = d.data(); }
  if (vkCreatePipelineCache(s_dev, &ci, nullptr, &s_pcache) != VK_SUCCESS) {
    ci.initialDataSize = 0;
    ci.pInitialData = nullptr;
    Check(vkCreatePipelineCache(s_dev, &ci, nullptr, &s_pcache), "vkCreatePipelineCache");
  }
  const size_t cache_bytes = ci.initialDataSize;
  if (!ReadFile(s_cache_dir + "vkpipes.bin", "VKP1", d) || d.size() % sizeof(PKey)) return;
  for (size_t i = 0; i < d.size() / sizeof(PKey); ++i) {
    PKey k;
    std::memcpy(&k, d.data() + i * sizeof k, sizeof k);
    if (k.nattr > 16 || k.has_color > 1 || (k.sig & 0xFF) > kMaxVsSmp || ((k.sig >> 16) & 0xFF) > kMaxFsSmp) continue;
    const VkShaderModule vs = DiskModule(k.vs), fs = DiskModule(k.fs);
    if (vs && fs) s_build.push_back({k, vs, fs, LayoutFor(k.sig).pipe, VK_NULL_HANDLE});
  }
  if (!s_build.empty()) StartBuild(cache_bytes);
}

// ============================================================ state applied to the command buffer
struct Fixed {
  uint8_t cull = 0, front = 0, discard = 0, clamp = 0, logic_en = 0, logic_op = 0, blend = 0, cmask = 0;
  uint8_t eq_rgb = 0, eq_a = 0, src_rgb = 0, dst_rgb = 0, src_a = 0, dst_a = 0, dtest = 0, dwrite = 0;
  uint32_t dfunc = 0;
};
struct Bound {
  const Tex *rt_color = nullptr, *rt_depth = nullptr;
  bool fixed_valid = false, vp_valid = false, topo_valid = false, vfmt_valid = false, vbuf_valid = false, desc_valid = false;
  Fixed fx;
  VkViewport vp;
  VkRect2D sc;
  VkPrimitiveTopology topo;
  VkPipeline pipe = VK_NULL_HANDLE;
  PKey pkey;
  uint32_t sig = 0;
  VkBuffer ubuf[2] = {};
  uint32_t uoff[2] = {};
  VkImageView view[26] = {};
  VkSampler smp[26] = {};
  VkBufferView bview[26] = {};
  uint64_t vfmt_hash = 0, vbuf_hash = 0;
  VkBuffer ibuf = VK_NULL_HANDLE;
  VkIndexType itype = VK_INDEX_TYPE_UINT16;
};
static Bound b;
static void InvalidateBound() { b = Bound(); }
static bool s_fb_drawn = false;

static Tex* FboColor(GLuint fbo) {
  if (!fbo) return &s_fb;
  Fbo* f = s_fbos.Get(fbo);
  return f ? s_texs.Get(f->color) : nullptr;
}
static Tex* FboDepth(GLuint fbo) {
  if (!fbo) return &s_fbdepth;
  Fbo* f = s_fbos.Get(fbo);
  if (!f) return nullptr;
  if (f->depth_rbo) { Rbo* r = s_rbos.Get(f->depth_rbo); return r && r->t.ok ? &r->t : nullptr; }
  if (f->depth_tex) { Tex* t = s_texs.Get(f->depth_tex); return t && t->ok && IsDepth(t->fmt) ? t : nullptr; }
  return nullptr;
}
static VkExtent2D s_rt_ext;
static void DiagPass(const Tex* t);
static bool BindTargets() {
  Tex* c = FboColor(g.draw_fbo);
  Tex* d = FboDepth(g.draw_fbo);
  if (c && !c->ok) c = nullptr;
  if ((s_dg == 4 || s_dg == 6) && c && !g.depth_test && !s_clearing) d = nullptr;
  if (!c && !d) return false;
  if (c == &s_fb) s_fb_drawn = true;
  if (c) c->used_sub = s_sub;
  if (d) d->used_sub = s_sub;
  if (s_rendering && c == b.rt_color && d == b.rt_depth && !s_rt_changed) return true;
  if (s_dg_pass && s_rendering && b.rt_color) DiagPass(b.rt_color);
  EndRendering();
  Sync(false);
  if (c) c->used_sub = c->rt_sub = s_sub;
  if (d) d->used_sub = s_sub;
  s_rt_changed = false;
  ++s_st_rt;
  VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, da = ca;
  ca.imageLayout = da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
  ca.loadOp = da.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  ca.storeOp = da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  if (c) ca.imageView = c->view;
  if (d) da.imageView = d->view;
  s_rt_ext = {std::min(c ? c->w : ~0u, d ? d->w : ~0u), std::min(c ? c->h : ~0u, d ? d->h : ~0u)};
  VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea.extent = s_rt_ext;
  ri.layerCount = 1;
  ri.colorAttachmentCount = c ? 1 : 0;
  ri.pColorAttachments = &ca;
  if (d) ri.pDepthAttachment = &da;
  vkCmdBeginRendering(s_cmd, &ri);
  s_rendering = true;
  b.rt_color = c;
  b.rt_depth = d;
  b.vp_valid = false;  // the scissor is clamped to the target
  return true;
}

static VkRect2D CurScissor() {
  int x0 = 0, y0 = 0, x1 = (int)s_rt_ext.width, y1 = (int)s_rt_ext.height;
  if (g.scissor) {
    x0 = std::clamp(g.sc[0], 0, x1);
    y0 = std::clamp(g.sc[1], 0, y1);
    x1 = std::clamp(g.sc[0] + std::max(0, g.sc[2]), x0, x1);
    y1 = std::clamp(g.sc[1] + std::max(0, g.sc[3]), y0, y1);
  }
  return {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
}
static uint8_t CMask() { return (g.cmask[0] ? 1 : 0) | (g.cmask[1] ? 2 : 0) | (g.cmask[2] ? 4 : 0) | (g.cmask[3] ? 8 : 0); }

static void ApplyFixedState(PKey& k) {
  Fixed f;
  f.cull = !g.cull ? VK_CULL_MODE_NONE : g.cull_face == GL_FRONT ? VK_CULL_MODE_FRONT_BIT
                                     : g.cull_face == GL_BACK ? VK_CULL_MODE_BACK_BIT : VK_CULL_MODE_FRONT_AND_BACK;
  f.front = g.front_face == GL_CW ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;  // see the top of the file
  f.discard = g.raster_discard;
  f.clamp = g.depth_clamp;
  f.logic_en = g.logic;
  f.logic_op = (uint8_t)LO(g.logic_op);
  f.blend = g.blend && !g.logic;  // GL: the logic op turns blending off
  f.cmask = CMask();
  f.eq_rgb = (uint8_t)BO(g.blend_eq_rgb); f.eq_a = (uint8_t)BO(g.blend_eq_a);
  f.src_rgb = (uint8_t)BF(g.bsrc_rgb); f.dst_rgb = (uint8_t)BF(g.bdst_rgb);
  f.src_a = (uint8_t)BF(g.bsrc_a); f.dst_a = (uint8_t)BF(g.bdst_a);
  f.dtest = g.depth_test;
  f.dwrite = g.depth_test && g.depth_mask;
  f.dfunc = (uint32_t)CO(g.depth_func);
  if (!s_caps.dyn_blend) {
    k.blend = f.blend; k.cmask = f.cmask;
    if (f.blend) { k.eq_rgb = f.eq_rgb; k.eq_a = f.eq_a; k.src_rgb = f.src_rgb; k.dst_rgb = f.dst_rgb; k.src_a = f.src_a; k.dst_a = f.dst_a; }
  }
  if (!s_caps.dyn_logic_en) k.logic_en = f.logic_en;
  if (!s_caps.dyn_logicop && f.logic_en) k.logic_op = f.logic_op;
  if (!s_caps.dyn_clamp) k.clamp = f.clamp;
  const bool all = !b.fixed_valid;
  const Fixed& o = b.fx;
  if (all || std::memcmp(&f, &o, sizeof f)) {
    if (all || f.cull != o.cull) vkCmdSetCullMode(s_cmd, f.cull);
    if (all || f.front != o.front) vkCmdSetFrontFace(s_cmd, (VkFrontFace)f.front);
    if (all || f.discard != o.discard) vkCmdSetRasterizerDiscardEnable(s_cmd, f.discard);
    if (all || f.dtest != o.dtest) vkCmdSetDepthTestEnable(s_cmd, f.dtest);
    if (all || f.dwrite != o.dwrite) vkCmdSetDepthWriteEnable(s_cmd, f.dwrite);
    if (all || f.dfunc != o.dfunc) vkCmdSetDepthCompareOp(s_cmd, (VkCompareOp)f.dfunc);
    if (s_caps.dyn_clamp && (all || f.clamp != o.clamp)) p_vkCmdSetDepthClampEnableEXT(s_cmd, f.clamp);
    if (s_caps.dyn_logic_en && (all || f.logic_en != o.logic_en)) p_vkCmdSetLogicOpEnableEXT(s_cmd, f.logic_en);
    if (s_caps.dyn_logicop && (all || f.logic_op != o.logic_op)) p_vkCmdSetLogicOpEXT(s_cmd, (VkLogicOp)f.logic_op);
    if (s_caps.dyn_blend) {
      const VkBool32 en = f.blend;
      const VkColorComponentFlags cm = f.cmask;
      if (all || f.blend != o.blend) p_vkCmdSetColorBlendEnableEXT(s_cmd, 0, 1, &en);
      if (all || f.cmask != o.cmask) p_vkCmdSetColorWriteMaskEXT(s_cmd, 0, 1, &cm);
      if (all || std::memcmp(&f.eq_rgb, &o.eq_rgb, 6)) {
        VkColorBlendEquationEXT e = {(VkBlendFactor)f.src_rgb, (VkBlendFactor)f.dst_rgb, (VkBlendOp)f.eq_rgb,
                                     (VkBlendFactor)f.src_a, (VkBlendFactor)f.dst_a, (VkBlendOp)f.eq_a};
        p_vkCmdSetColorBlendEquationEXT(s_cmd, 0, 1, &e);
      }
    }
    b.fx = f;
    b.fixed_valid = true;
  }
  VkViewport vp = {g.vpf[0], g.vpf[1], std::max(1.0f, g.vpf[2]), std::max(1.0f, g.vpf[3]),
                   (float)std::clamp(g.dr[0], 0.0, 1.0), (float)std::clamp(g.dr[1], 0.0, 1.0)};
  const VkRect2D sc = CurScissor();
  if (!b.vp_valid || std::memcmp(&vp, &b.vp, sizeof vp)) { vkCmdSetViewport(s_cmd, 0, 1, &vp); b.vp = vp; }
  if (!b.vp_valid || std::memcmp(&sc, &b.sc, sizeof sc)) { vkCmdSetScissor(s_cmd, 0, 1, &sc); b.sc = sc; }
  b.vp_valid = true;
}

static StageProg* CurStage(int s) {
  Prog* p = nullptr;
  if (g.prog) p = s_progs.Get(g.prog - kProgBase);
  else if (Pipe* pp = g.pipe ? s_pipes.Get(g.pipe) : nullptr) p = s_progs.Get((s ? pp->fs : pp->vs) - kProgBase);
  return p && p->linked && p->st[s].code ? &p->st[s] : nullptr;
}

static VkFormat AttrFormat(const Attrib& a) {
  const int c = std::clamp(a.size, 1, 4) - 1;
  static const VkFormat f32[4] = {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT};
  // R8/R16 families: UNORM, SNORM, USCALED, SSCALED, UINT, SINT are consecutive
  static const VkFormat b8[4] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
  static const VkFormat b16[4] = {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16A16_UNORM};
  static const VkFormat u32[4] = {VK_FORMAT_R32_UINT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32A32_UINT};
  const int kind = a.integer ? 4 : a.norm ? 0 : 2;
  switch (a.type) {
    case GL_UNSIGNED_BYTE: return (VkFormat)(b8[c] + kind);
    case GL_BYTE: return (VkFormat)(b8[c] + kind + 1);
    case GL_UNSIGNED_SHORT: return (VkFormat)(b16[c] + kind);
    case GL_SHORT: return (VkFormat)(b16[c] + kind + 1);
    case GL_UNSIGNED_INT: return a.integer ? u32[c] : f32[c];
    case GL_INT: return a.integer ? (VkFormat)(u32[c] + 1) : f32[c];
    default: return f32[c];
  }
}
static uint32_t AttrBytes(const Attrib& a) {
  const uint32_t comp = (a.type == GL_FLOAT || a.type == GL_UNSIGNED_INT || a.type == GL_INT) ? 4
                        : (a.type == GL_UNSIGNED_SHORT || a.type == GL_SHORT) ? 2 : 1;
  return (uint32_t)std::clamp(a.size, 1, 4) * comp;
}

static bool PrepareDraw(VkPrimitiveTopology topo) {
  StageProg* sp[2] = {CurStage(0), CurStage(1)};
  if (!sp[0] || !sp[1]) {
    static int n = 0;
    if (n++ < 8) Log("draw without a complete program (vs %p fs %p): skipped", (void*)sp[0], (void*)sp[1]);
    return false;
  }
  if (!BindTargets()) return false;
  PKey k;
  ApplyFixedState(k);
  if (!b.topo_valid || b.topo != topo) { vkCmdSetPrimitiveTopology(s_cmd, topo); b.topo = topo; b.topo_valid = true; }

  // vertices: one binding per attribute (address = buffer + offset)
  Vao* v = g.vao ? s_vaos.Get(g.vao) : &s_default_vao;
  if (!v) v = &s_default_vao;
  int n = 0;
  const uint32_t want = sp[0]->code->in_mask;
  for (int i = 0; i < 16; ++i) if (v->a[i].en || (want >> i & 1)) n = i + 1;
  VtxAttr at[16];
  VkBuffer vb[16];
  VkDeviceSize vo[16];
  for (int i = 0; i < n; ++i) {
    const Attrib& a = v->a[i];
    Buf* bf = a.en ? s_bufs.Get(a.buf) : nullptr;
    if (!bf || !bf->mem) {
      at[i].fmt = (sp[0]->code->in_uint >> i & 1) ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32G32B32A32_SFLOAT;
      vb[i] = s_zero.buf;
      vo[i] = s_zero.off;
    } else {
      at[i].fmt = (uint8_t)AttrFormat(a);
      at[i].inst = a.divisor ? 1 : 0;
      at[i].stride = (uint16_t)(a.stride ? a.stride : AttrBytes(a));
      vb[i] = bf->mem.buf;
      vo[i] = bf->mem.off + a.off;
    }
  }
  if (n) {
    const uint64_t h = Fnv(vo, n * sizeof vo[0], Fnv(vb, n * sizeof vb[0]));
    if (!b.vbuf_valid || h != b.vbuf_hash) { vkCmdBindVertexBuffers(s_cmd, 0, (uint32_t)n, vb, vo); b.vbuf_hash = h; b.vbuf_valid = true; }
  }
  if (s_caps.dyn_vertex) {
    const uint64_t h = Fnv(at, n * sizeof at[0], (uint64_t)n + 1);
    if (!b.vfmt_valid || h != b.vfmt_hash) {
      VkVertexInputBindingDescription2EXT bd[16];
      VkVertexInputAttributeDescription2EXT ad[16];
      for (int i = 0; i < n; ++i) {
        bd[i] = {VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT, nullptr, (uint32_t)i, at[i].stride,
                 at[i].inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX, 1};
        ad[i] = {VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT, nullptr, (uint32_t)i, (uint32_t)i, (VkFormat)at[i].fmt, 0};
      }
      p_vkCmdSetVertexInputEXT(s_cmd, (uint32_t)n, bd, (uint32_t)n, ad);
      b.vfmt_hash = h;
      b.vfmt_valid = true;
    }
  } else {
    k.nattr = (uint8_t)n;
    for (int i = 0; i < n; ++i) k.at[i] = at[i];
  }

  // pipeline
  Code *vs = sp[0]->code, *fs = sp[1]->code;
  k.vs = vs->key;
  k.fs = fs->key;
  k.sig = LayoutSig(vs, fs);
  k.topo = TopoClass(topo);
  k.has_color = b.rt_color != nullptr;
  k.has_depth = b.rt_depth != nullptr;
  k.uint_rt = b.rt_color && b.rt_color->fmt == VK_FORMAT_R32G32B32A32_UINT;
  if (!b.pipe || std::memcmp(&k, &b.pkey, sizeof k)) {
    if (!s_build.empty()) FinishBuild();
    auto it = s_pipelines.find(k);
    if (it == s_pipelines.end()) {
      it = s_pipelines.emplace(k, CreatePipeline(k, vs->mod, fs->mod, LayoutFor(k.sig).pipe)).first;
      ++s_pipe_unsaved;
    }
    if (!it->second) return false;
    vkCmdBindPipeline(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, it->second);
    b.pipe = it->second;
    b.pkey = k;
  }

  // uniforms and textures
  const bool all = !b.desc_valid || b.sig != k.sig;
  VkWriteDescriptorSet wr[26];
  VkDescriptorBufferInfo bi[2];
  VkDescriptorImageInfo ii[26];
  uint32_t nw = 0;
  auto add = [&](uint32_t binding, VkDescriptorType ty) -> VkWriteDescriptorSet& {
    VkWriteDescriptorSet& w = wr[nw++];
    w = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.dstBinding = binding;
    w.descriptorCount = 1;
    w.descriptorType = ty;
    return w;
  };
  for (int s = 0; s < 2; ++s) {
    StageProg& p = *sp[s];
    if (!p.ubo.empty()) {
      if (p.dlo < p.dhi || p.ubo_seq != s_seq || !p.ubo_mem) {
        p.ubo_mem = s_dataring.Take((uint32_t)p.ubo.size(), 256);
        if (!p.ubo_mem) return false;
        std::memcpy(p.ubo_mem.cpu, p.ubo.data(), p.ubo.size());
        p.ubo_seq = s_seq;
        p.dlo = ~0u;
        p.dhi = 0;
        s_st_push_bytes += p.ubo.size();
      }
      if (all || b.ubuf[s] != p.ubo_mem.buf || b.uoff[s] != p.ubo_mem.off) {
        bi[s] = {p.ubo_mem.buf, p.ubo_mem.off, p.ubo.size()};
        add((uint32_t)s, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &bi[s];
        b.ubuf[s] = p.ubo_mem.buf;
        b.uoff[s] = p.ubo_mem.off;
      }
    } else if (all) {
      b.ubuf[s] = VK_NULL_HANDLE;
    }
    for (const auto& smp : p.code->refl.samplers) {
      const int unit = p.unit[smp.binding] & 31;
      const uint32_t bind = (s ? kFsSmpBase : kVsSmpBase) + smp.binding;
      if (smp.buffer) {
        Tex* t = s_texs.Get(g.texbuf[unit]);
        if (!t || !t->bview) return false;
        if (all || b.bview[bind] != t->bview) {
          b.bview[bind] = t->bview;
          add(bind, VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER).pTexelBufferView = &b.bview[bind];
        }
        continue;
      }
      Tex* t = s_texs.Get(g.tex2d[unit]);
      SamplerKey sk{GL_NEAREST, GL_NEAREST, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE};
      if (!t || !t->ok || !t->view || IsDepth(t->fmt)) {
        t = &s_black;  // like an incomplete GL texture
      } else {
        sk = {t->minf, t->magf, t->ws, t->wt};
        if (Sampler* so = s_smps.Get(g.smp[unit])) sk = {so->minf, so->magf, so->ws, so->wt};
      }
      t->used_sub = s_sub;
      const VkSampler so = SamplerFor(sk);
      if (all || b.view[bind] != t->view || b.smp[bind] != so) {
        b.view[bind] = t->view;
        b.smp[bind] = so;
        ii[bind] = {so, t->view, VK_IMAGE_LAYOUT_GENERAL};
        add(bind, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER).pImageInfo = &ii[bind];
      }
    }
  }
  if (all) {
    // bindings this program does not use were not pushed for the new layout: forget them
    bool used[26] = {};
    for (uint32_t i = 0; i < nw; ++i) used[wr[i].dstBinding] = true;
    for (int i = 0; i < 26; ++i) if (!used[i]) { b.view[i] = VK_NULL_HANDLE; b.bview[i] = VK_NULL_HANDLE; }
    b.sig = k.sig;
    b.desc_valid = true;
  }
  if (nw) p_vkCmdPushDescriptorSetKHR(s_cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, LayoutFor(k.sig).pipe, 0, nw, wr);
  return true;
}

// ============================================================ GL functions
static void ActiveTexture(GLenum t) { g.active_unit = (int)(t - GL_TEXTURE0) & 31; }
static GLuint CreateShader(GLenum type) { GLuint id = s_shds.Gen(); s_shds.Get(id)->type = type; return id; }
static void ShaderSource(GLuint id, GLsizei n, const GLchar* const* str, const GLint* len) {
  Shd* s = s_shds.Get(id);
  if (!s) return;
  s->src.clear();
  for (GLsizei i = 0; i < n; ++i) s->src += len && len[i] >= 0 ? std::string(str[i], len[i]) : std::string(str[i]);
}
static void CompileShader(GLuint id) {
  Shd* s = s_shds.Get(id);
  if (!s) return;
  s->code = GetCode(s->src, s->type, s->log);
  s->compiled = s->code != nullptr;
}
static void GetShaderiv(GLuint id, GLenum pn, GLint* v) {
  Shd* s = s_shds.Get(id);
  if (pn == GL_COMPILE_STATUS) *v = s && s->compiled;
  else if (pn == GL_INFO_LOG_LENGTH) *v = s ? (GLint)s->log.size() + 1 : 0;
  else if (pn == GL_SHADER_TYPE) *v = s ? (GLint)s->type : 0;
  else *v = 0;
}
static void GetShaderInfoLog(GLuint id, GLsizei max, GLsizei* len, GLchar* log) {
  Shd* s = s_shds.Get(id);
  const std::string l = s ? s->log : "";
  const GLsizei n = std::min<GLsizei>(max > 0 ? max - 1 : 0, (GLsizei)l.size());
  if (max > 0) { std::memcpy(log, l.data(), n); log[n] = 0; }
  if (len) *len = n;
}
static void DeleteShader(GLuint id) { s_shds.Del(id); }
static GLuint CreateProgram() { return s_progs.Gen() + kProgBase; }
static Prog* P(GLuint id) { return id >= kProgBase ? s_progs.Get(id - kProgBase) : nullptr; }
static void AttachShader(GLuint p, GLuint s) { if (Prog* pr = P(p)) pr->shaders.push_back(s); }
static void DetachShader(GLuint p, GLuint s) {
  if (Prog* pr = P(p)) pr->shaders.erase(std::remove(pr->shaders.begin(), pr->shaders.end(), s), pr->shaders.end());
}
static void ProgramParameteri(GLuint p, GLenum pn, GLint v) { if (Prog* pr = P(p)) if (pn == GL_PROGRAM_SEPARABLE) pr->separable = v; }
static int LocIndex(Prog* p, const std::string& name) {
  for (size_t i = 0; i < p->locs.size(); ++i) if (p->locs[i].name == name) return (int)i;
  Loc l;
  l.name = name;
  p->locs.push_back(l);
  return (int)p->locs.size() - 1;
}
static void LinkProgram(GLuint id) {
  Prog* p = P(id);
  if (!p) return;
  p->linked = false;
  p->locs.clear();
  for (int s = 0; s < 2; ++s) { p->st[s] = StageProg(); }
  bool ok = true;
  for (GLuint sid : p->shaders) {
    Shd* s = s_shds.Get(sid);
    if (!s) continue;
    if (!s->compiled) { ok = false; p->log = s->log; continue; }
    const int st = s->type == GL_VERTEX_SHADER ? 0 : 1;
    StageProg& sp = p->st[st];
    sp.code = s->code;
    const auto& refl = s->code->refl;
    sp.ubo.assign(refl.ubo_size, 0);
    if (refl.ubo_size) { sp.dlo = 0; sp.dhi = refl.ubo_size; }
    for (size_t u = 0; u < refl.uniforms.size(); ++u) p->locs[LocIndex(p, refl.uniforms[u].name)].u[st] = (int)u;
    for (const auto& smp : refl.samplers) p->locs[LocIndex(p, smp.name)].smp[st] = smp.binding;
  }
  p->linked = ok;
}
static void GetProgramiv(GLuint id, GLenum pn, GLint* v) {
  Prog* p = P(id);
  if (pn == GL_LINK_STATUS) *v = p && p->linked;
  else if (pn == GL_INFO_LOG_LENGTH) *v = p ? (GLint)p->log.size() + 1 : 0;
  else *v = 0;
}
static void GetProgramInfoLog(GLuint id, GLsizei max, GLsizei* len, GLchar* log) {
  Prog* p = P(id);
  const std::string l = p ? p->log : "";
  const GLsizei n = std::min<GLsizei>(max > 0 ? max - 1 : 0, (GLsizei)l.size());
  if (max > 0) { std::memcpy(log, l.data(), n); log[n] = 0; }
  if (len) *len = n;
}
static void DeleteProgram(GLuint id) {
  Prog* p = P(id);
  if (!p) return;
  if (g.prog == id) g.prog = 0;
  s_progs.Del(id - kProgBase);
}
static void UseProgram(GLuint id) { g.prog = id; }
static GLint GetUniformLocation(GLuint id, const GLchar* name) {
  Prog* p = P(id);
  if (!p || !p->linked) return -1;
  std::string n = name;
  int elem = 0;
  const size_t br = n.find('[');
  if (br != std::string::npos) { elem = std::atoi(n.c_str() + br + 1); n = n.substr(0, br); }
  for (size_t i = 0; i < p->locs.size(); ++i)
    if (p->locs[i].name == n) return (GLint)(i * 64 + elem);
  return -1;
}
// writes `count` elements of `bytes` bytes each from the location on
static void SetU(GLuint prog, GLint loc, GLsizei count, const void* data, uint32_t bytes, bool is_int) {
  Prog* p = P(prog);
  if (!p || loc < 0) return;
  const size_t li = (size_t)loc / 64;
  const int elem = loc % 64;
  if (li >= p->locs.size()) return;
  const Loc& l = p->locs[li];
  for (int s = 0; s < 2; ++s) {
    StageProg& sp = p->st[s];
    if (l.smp[s] >= 0 && is_int) {  // sampler: texture unit
      sp.unit[l.smp[s] & 31] = (uint8_t)(*(const GLint*)data);
      continue;
    }
    if (l.u[s] < 0 || !sp.code) continue;
    const dkglsl::Uniform& u = sp.code->refl.uniforms[l.u[s]];
    for (GLsizei e = 0; e < count && elem + e < u.count; ++e) {
      const uint32_t off = u.offset + (uint32_t)(elem + e) * u.stride;
      const uint32_t n = std::min<uint32_t>(bytes, u.cols > 1 ? u.cols * 16u : u.comps * 4u);
      if (off + n > sp.ubo.size()) break;
      const uint8_t* src = (const uint8_t*)data + (size_t)e * bytes;
      if (!std::memcmp(sp.ubo.data() + off, src, n)) continue;  // unchanged
      std::memcpy(sp.ubo.data() + off, src, n);
      sp.dlo = std::min(sp.dlo, off);
      sp.dhi = std::max(sp.dhi, off + n);
    }
  }
}
static GLuint CurProgForUniform() {
  if (g.prog) return g.prog;
  return 0;
}
static void Uniform1i(GLint l, GLint v) { SetU(CurProgForUniform(), l, 1, &v, 4, true); }
static void Uniform1f(GLint l, GLfloat v) { SetU(CurProgForUniform(), l, 1, &v, 4, false); }
static void Uniform1ui(GLint l, GLuint v) { SetU(CurProgForUniform(), l, 1, &v, 4, false); }
static void Uniform1iv(GLint l, GLsizei n, const GLint* v) { SetU(CurProgForUniform(), l, n, v, 4, true); }
static void Uniform2fv(GLint l, GLsizei n, const GLfloat* v) { SetU(CurProgForUniform(), l, n, v, 8, false); }
static void Uniform3i(GLint l, GLint x, GLint y, GLint z) { GLint v[3] = {x, y, z}; SetU(CurProgForUniform(), l, 1, v, 12, false); }
static void Uniform4fv(GLint l, GLsizei n, const GLfloat* v) { SetU(CurProgForUniform(), l, n, v, 16, false); }
static void Uniform4iv(GLint l, GLsizei n, const GLint* v) { SetU(CurProgForUniform(), l, n, v, 16, false); }
static void UniformMatrix4fv(GLint l, GLsizei n, GLboolean tr, const GLfloat* v) {
  if (tr) Log("glUniformMatrix4fv with transpose: not supported");
  SetU(CurProgForUniform(), l, n, v, 64, false);
}
static void ProgramUniform1i(GLuint p, GLint l, GLint v) { SetU(p, l, 1, &v, 4, true); }
static void ProgramUniform1ui(GLuint p, GLint l, GLuint v) { SetU(p, l, 1, &v, 4, false); }
static void ProgramUniform1f(GLuint p, GLint l, GLfloat v) { SetU(p, l, 1, &v, 4, false); }
static void ProgramUniform1iv(GLuint p, GLint l, GLsizei n, const GLint* v) { SetU(p, l, n, v, 4, true); }
static void ProgramUniform2fv(GLuint p, GLint l, GLsizei n, const GLfloat* v) { SetU(p, l, n, v, 8, false); }
static void ProgramUniform4fv(GLuint p, GLint l, GLsizei n, const GLfloat* v) { SetU(p, l, n, v, 16, false); }
static void ProgramUniform4iv(GLuint p, GLint l, GLsizei n, const GLint* v) { SetU(p, l, n, v, 16, false); }
static void ProgramUniformMatrix4fv(GLuint p, GLint l, GLsizei n, GLboolean, const GLfloat* v) { SetU(p, l, n, v, 64, false); }

static void GenProgramPipelines(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_pipes.Gen(); }
static void DeleteProgramPipelines(GLsizei n, const GLuint* ids) { for (GLsizei i = 0; i < n; ++i) s_pipes.Del(ids[i]); }
static void BindProgramPipeline(GLuint id) { g.pipe = id; }
static void UseProgramStages(GLuint pp, GLbitfield bits, GLuint prog) {
  Pipe* p = s_pipes.Get(pp);
  if (!p) return;
  if (bits & GL_VERTEX_SHADER_BIT) p->vs = prog;
  if (bits & GL_FRAGMENT_SHADER_BIT) p->fs = prog;
}

// ---- buffers
static GLuint* BindPoint(GLenum t) {
  static GLuint dummy;
  switch (t) {
    case GL_ARRAY_BUFFER: return &g.array_buf;
    case GL_ELEMENT_ARRAY_BUFFER: { Vao* v = g.vao ? s_vaos.Get(g.vao) : &s_default_vao; return v ? &v->ebo : &dummy; }
    case GL_PIXEL_PACK_BUFFER: return &g.pack_buf;
    case GL_TEXTURE_BUFFER: return &g.texbuf_bind;
    default: return &dummy;
  }
}
static void GenBuffers(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_bufs.Gen(); }
static void DeleteBuffers(GLsizei n, const GLuint* ids) {
  for (GLsizei i = 0; i < n; ++i) {
    Buf* bf = s_bufs.Get(ids[i]);
    if (bf && bf->heap) FreeLater(bf->mem);
    s_bufs.Del(ids[i]);
  }
}
static void BindBuffer(GLenum t, GLuint id) { *BindPoint(t) = id; }
static void BindBufferBase(GLenum, GLuint, GLuint) {}
static void BufAlloc(Buf* bf, uint32_t size, bool persistent, bool read = false) {  // persistent=false: GL_STREAM_DRAW
  if (bf->heap) FreeLater(bf->mem);
  bf->mem = Alloc();
  bf->heap = false;
  bf->size = size;
  bf->gpu_write = 0;
  if (!persistent && size <= (1u << 20)) {
    bf->mem = s_dataring.Take(std::max<uint32_t>(size, 4), 256);
  }
  if (!bf->mem) {
    bf->mem = s_heaps[read ? kHeapRead : kHeapData].Allocate(std::max<uint32_t>(size, 256), 256);
    bf->heap = true;
  }
}
static void BufferData(GLenum t, GLsizeiptr size, const void* data, GLenum usage) {
  Buf* bf = s_bufs.Get(*BindPoint(t));
  if (!bf) return;
  // only GL_STREAM_DRAW goes to the data ring (valid for one frame); the rest has its own memory
  BufAlloc(bf, (uint32_t)size, usage != GL_STREAM_DRAW, usage == GL_STREAM_READ || usage == GL_STATIC_READ || usage == GL_DYNAMIC_READ);
  if (data && bf->mem) std::memcpy(bf->mem.cpu, data, (size_t)size);
}
static void BufferStorage(GLenum t, GLsizeiptr size, const void* data, GLbitfield) {
  Buf* bf = s_bufs.Get(*BindPoint(t));
  if (!bf) return;
  BufAlloc(bf, (uint32_t)size, true);
  if (data && bf->mem) std::memcpy(bf->mem.cpu, data, (size_t)size);
}
static void BufferSubData(GLenum t, GLintptr off, GLsizeiptr size, const void* data) {
  Buf* bf = s_bufs.Get(*BindPoint(t));
  if (bf && bf->mem && off + size <= bf->size) std::memcpy(bf->mem.cpu + off, data, (size_t)size);
}
static void WaitWrite(Buf* bf) {  // a glReadPixels into this buffer has finished
  if (!bf->gpu_write) return;
  if (bf->gpu_write == s_sub) Submit(false);
  while (!WaitSub(bf->gpu_write, 2000000000ull)) Log("still waiting for a pixel read");
  bf->gpu_write = 0;
}
static void* MapBufferRange(GLenum t, GLintptr off, GLsizeiptr, GLbitfield access) {
  Buf* bf = s_bufs.Get(*BindPoint(t));
  if (!bf || !bf->mem) return nullptr;
  if (access & GL_MAP_READ_BIT) WaitWrite(bf);
  return bf->mem.cpu + off;
}
static GLboolean UnmapBuffer(GLenum) { return GL_TRUE; }
static void GetBufferSubData(GLenum t, GLintptr off, GLsizeiptr size, void* data) {
  Buf* bf = s_bufs.Get(*BindPoint(t));
  if (bf) WaitWrite(bf);
  if (bf && bf->mem) std::memcpy(data, bf->mem.cpu + off, (size_t)size);
}

// ---- VAO
static void GenVertexArrays(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_vaos.Gen(); }
static void DeleteVertexArrays(GLsizei n, const GLuint* ids) { for (GLsizei i = 0; i < n; ++i) s_vaos.Del(ids[i]); }
static void BindVertexArray(GLuint id) { g.vao = id; }
static Vao* CurVao() { Vao* v = g.vao ? s_vaos.Get(g.vao) : &s_default_vao; return v ? v : &s_default_vao; }
static void EnableVertexAttribArray(GLuint i) { if (i < 16) CurVao()->a[i].en = true; }
static void DisableVertexAttribArray(GLuint i) { if (i < 16) CurVao()->a[i].en = false; }
static void VertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride, const void* ptr) {
  if (i >= 16) return;
  Attrib& a = CurVao()->a[i];
  a.size = size; a.type = type; a.norm = norm; a.integer = false; a.stride = stride; a.off = (uintptr_t)ptr; a.buf = g.array_buf;
}
static void VertexAttribIPointer(GLuint i, GLint size, GLenum type, GLsizei stride, const void* ptr) {
  if (i >= 16) return;
  Attrib& a = CurVao()->a[i];
  a.size = size; a.type = type; a.norm = false; a.integer = true; a.stride = stride; a.off = (uintptr_t)ptr; a.buf = g.array_buf;
}
static void VertexAttribDivisor(GLuint i, GLuint d) { if (i < 16) CurVao()->a[i].divisor = d; }

// ---- textures
static void GenTextures(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_texs.Gen(); }
static void DeleteTextures(GLsizei n, const GLuint* ids) {
  for (GLsizei i = 0; i < n; ++i) {
    Tex* t = s_texs.Get(ids[i]);
    if (!t) continue;
    ReleaseImage(*t);
    s_rt_changed = true;
    s_texs.Del(ids[i]);
  }
}
static void BindTexture(GLenum target, GLuint id) {
  if (Tex* t = s_texs.Get(id)) if (!t->target) t->target = target;
  if (target == GL_TEXTURE_BUFFER) g.texbuf[g.active_unit] = id;
  else g.tex2d[g.active_unit] = id;
}
static Tex* BoundTex(GLenum target) {
  return s_texs.Get(target == GL_TEXTURE_BUFFER ? g.texbuf[g.active_unit] : g.tex2d[g.active_unit]);
}
static void TexImage2D(GLenum target, GLint level, GLint ifmt, GLsizei w, GLsizei h, GLint, GLenum fmt, GLenum type, const void* data) {
  Tex* t = BoundTex(target);
  if (!t || level != 0) return;
  const bool u32 = ifmt == GL_RGBA32UI;  // target of the transform feedback emulation (renderer_gl.cpp)
  if (!u32 && type != GL_UNSIGNED_BYTE) Log("glTexImage2D: type 0x%x not supported", type);
  if (!u32 && ifmt != GL_RGBA8 && ifmt != GL_RGBA) Log("glTexImage2D: internal format 0x%x treated as RGBA8", ifmt);
  const VkFormat vf = u32 ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R8G8B8A8_UNORM;
  w = std::max(1, w);
  h = std::max(1, h);
  if (!t->ok || t->w != (uint32_t)w || t->h != (uint32_t)h || t->fmt != vf) {
    MakeImage(*t, (uint32_t)w, (uint32_t)h, vf);
    s_rt_changed = true;
  }
  if (!u32) Upload(*t, 0, 0, w, h, fmt, data);
}
static void TexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum, const void* data) {
  Tex* t = BoundTex(target);
  if (t && t->ok && level == 0) Upload(*t, x, y, w, h, fmt, data);
}
static void TexImage3D(GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) {
  static bool once = false;
  if (!once) { once = true; Log("glTexImage3D not supported (PC F12 capture)"); }
}
static void TexParameteri(GLenum target, GLenum pn, GLint v) {
  Tex* t = BoundTex(target);
  if (!t) return;
  if (pn == GL_TEXTURE_MIN_FILTER) t->minf = v;
  else if (pn == GL_TEXTURE_MAG_FILTER) t->magf = v;
  else if (pn == GL_TEXTURE_WRAP_S) t->ws = v;
  else if (pn == GL_TEXTURE_WRAP_T) t->wt = v;
}
static void TexBuffer(GLenum, GLenum ifmt, GLuint buf) {
  Tex* t = BoundTex(GL_TEXTURE_BUFFER);
  Buf* bf = s_bufs.Get(buf);
  if (!t || !bf || !bf->mem) return;
  const uint32_t bpt = ifmt == GL_RGBA32UI ? 16 : 4;
  ReleaseImage(*t);
  t->target = GL_TEXTURE_BUFFER;
  t->w = std::min(bf->size / bpt, s_props.limits.maxTexelBufferElements);
  t->h = 1;
  t->fmt = ifmt == GL_RGBA32UI ? VK_FORMAT_R32G32B32A32_UINT : VK_FORMAT_R32_UINT;
  VkBufferViewCreateInfo vi = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
  vi.buffer = bf->mem.buf;
  vi.format = t->fmt;
  vi.offset = bf->mem.off;
  vi.range = (VkDeviceSize)t->w * bpt;
  t->ok = Check(vkCreateBufferView(s_dev, &vi, nullptr, &t->bview), "vkCreateBufferView");
}
static void GenSamplers(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_smps.Gen(); }
static void SamplerParameteri(GLuint id, GLenum pn, GLint v) {
  Sampler* s = s_smps.Get(id);
  if (!s) return;
  if (pn == GL_TEXTURE_MIN_FILTER) s->minf = v;
  else if (pn == GL_TEXTURE_MAG_FILTER) s->magf = v;
  else if (pn == GL_TEXTURE_WRAP_S) s->ws = v;
  else if (pn == GL_TEXTURE_WRAP_T) s->wt = v;
}
static void BindSampler(GLuint unit, GLuint id) { if (unit < 32) g.smp[unit] = id; }
static void PixelStorei(GLenum pn, GLint v) {
  if (pn == GL_PACK_ALIGNMENT) g.pack_align = v;
  else if (pn == GL_UNPACK_ALIGNMENT) g.unpack_align = v;
}

// ---- framebuffers
static void GenFramebuffers(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_fbos.Gen(); }
static void DeleteFramebuffers(GLsizei n, const GLuint* ids) { for (GLsizei i = 0; i < n; ++i) s_fbos.Del(ids[i]); s_rt_changed = true; }
static void BindFramebuffer(GLenum t, GLuint id) {
  if (t == GL_FRAMEBUFFER || t == GL_DRAW_FRAMEBUFFER) g.draw_fbo = id;
  if (t == GL_FRAMEBUFFER || t == GL_READ_FRAMEBUFFER) g.read_fbo = id;
}
static Fbo* TargetFbo(GLenum t) { return s_fbos.Get(t == GL_READ_FRAMEBUFFER ? g.read_fbo : g.draw_fbo); }
static void FramebufferTexture2D(GLenum t, GLenum att, GLenum, GLuint tex, GLint) {
  Fbo* f = TargetFbo(t);
  if (!f) return;
  if (att == GL_COLOR_ATTACHMENT0) f->color = tex;
  else if (att == GL_DEPTH_ATTACHMENT || att == GL_DEPTH_STENCIL_ATTACHMENT) { f->depth_tex = tex; f->depth_rbo = 0; }
  s_rt_changed = true;
}
static void FramebufferTextureLayer(GLenum, GLenum, GLuint, GLint, GLint) {}
static void GenRenderbuffers(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = s_rbos.Gen(); }
static void DeleteRenderbuffers(GLsizei n, const GLuint* ids) {
  for (GLsizei i = 0; i < n; ++i) {
    if (Rbo* r = s_rbos.Get(ids[i])) ReleaseImage(r->t);
    s_rbos.Del(ids[i]);
  }
  s_rt_changed = true;
}
static void BindRenderbuffer(GLenum, GLuint id) { g.rbo = id; }
static void RenderbufferStorage(GLenum, GLenum, GLsizei w, GLsizei h) {
  Rbo* r = s_rbos.Get(g.rbo);
  if (!r) return;
  MakeImage(r->t, (uint32_t)std::max(1, w), (uint32_t)std::max(1, h), s_depth_fmt);
  s_rt_changed = true;
}
static void FramebufferRenderbuffer(GLenum t, GLenum att, GLenum, GLuint rbo) {
  Fbo* f = TargetFbo(t);
  if (!f) return;
  if (att == GL_DEPTH_ATTACHMENT || att == GL_DEPTH_STENCIL_ATTACHMENT) { f->depth_rbo = rbo; f->depth_tex = 0; }
  s_rt_changed = true;
}
static GLenum CheckFramebufferStatus(GLenum) { return GL_FRAMEBUFFER_COMPLETE; }
static void GetFramebufferAttachmentParameteriv(GLenum t, GLenum att, GLenum pn, GLint* v) {
  *v = 0;
  const GLuint id = (t == GL_READ_FRAMEBUFFER) ? g.read_fbo : g.draw_fbo;
  Fbo* f = s_fbos.Get(id);
  if (f && pn == GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME && att == GL_COLOR_ATTACHMENT0) *v = (GLint)f->color;
}

// ---- blits, copies, reads
// Clips one axis of a scaled copy to both images, keeping the scale. False: nothing left.
static bool ClipAxis(int& s0, int& s1, int& d0, int& d1, int smax, int dmax) {
  if (s0 == s1 || d0 == d1) return false;
  double a0 = s0, a1 = s1, c0 = d0, c1 = d1;
  auto clip = [](double& p0, double& p1, double& q0, double& q1, double lim) {
    const double k = (q1 - q0) / (p1 - p0);
    auto one = [&](double& p, double& q) {
      const double c = std::clamp(p, 0.0, lim);
      if (c != p) { q += (c - p) * k; p = c; }
    };
    one(p0, q0);
    one(p1, q1);
    return p0 != p1;
  };
  if (!clip(a0, a1, c0, c1, smax) || !clip(c0, c1, a0, a1, dmax)) return false;
  s0 = (int)std::lround(a0); s1 = (int)std::lround(a1);
  d0 = (int)std::lround(c0); d1 = (int)std::lround(c1);
  return s0 != s1 && d0 != d1;
}
static void CopyRect(Tex* s, Tex* d, int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, VkFilter filter) {
  if (!ClipAxis(sx0, sx1, dx0, dx1, (int)s->w, (int)d->w) || !ClipAxis(sy0, sy1, dy0, dy1, (int)s->h, (int)d->h)) return;
  const VkImageAspectFlags asp = AspectOf(s->fmt);
  if (asp != AspectOf(d->fmt)) return;
  s->used_sub = d->used_sub = s_sub;
  if (d == &s_fb) s_fb_drawn = true;
  if (sx1 - sx0 == dx1 - dx0 && sy1 - sy0 == dy1 - dy0 && s->fmt == d->fmt) {
    VkImageCopy c = {};
    c.srcSubresource = c.dstSubresource = {asp, 0, 0, 1};
    c.srcOffset = {std::min(sx0, sx1), std::min(sy0, sy1), 0};
    c.dstOffset = {std::min(dx0, dx1), std::min(dy0, dy1), 0};
    c.extent = {(uint32_t)std::abs(sx1 - sx0), (uint32_t)std::abs(sy1 - sy0), 1};
    vkCmdCopyImage(s_cmd, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
  } else {
    VkImageBlit c = {};
    c.srcSubresource = c.dstSubresource = {asp, 0, 0, 1};
    c.srcOffsets[0] = {sx0, sy0, 0}; c.srcOffsets[1] = {sx1, sy1, 1};
    c.dstOffsets[0] = {dx0, dy0, 0}; c.dstOffsets[1] = {dx1, dy1, 1};
    vkCmdBlitImage(s_cmd, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &c, IsDepth(s->fmt) ? VK_FILTER_NEAREST : filter);
  }
  s_dirty_xfer = true;
}
static void BlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1, GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                            GLbitfield mask, GLenum filter) {
  EndRendering();
  Sync(true);
  const VkFilter f = filter == GL_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  if (mask & GL_COLOR_BUFFER_BIT) {
    Tex *s = FboColor(g.read_fbo), *d = FboColor(g.draw_fbo);
    if (s && d && s->ok && d->ok) CopyRect(s, d, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, f);
  }
  if (mask & GL_DEPTH_BUFFER_BIT) {
    Tex *s = FboDepth(g.read_fbo), *d = FboDepth(g.draw_fbo);
    if (s && d && s->ok && d->ok) CopyRect(s, d, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, f);
  }
}
static void CopyTexSubImage2D(GLenum target, GLint, GLint xo, GLint yo, GLint x, GLint y, GLsizei w, GLsizei h) {
  Tex* d = BoundTex(target);
  Tex* s = FboColor(g.read_fbo);
  if (!d || !s || !d->ok || !s->ok || w <= 0 || h <= 0) return;
  EndRendering();
  Sync(true);
  CopyRect(s, d, x, y, x + w, y + h, xo, yo, xo + w, yo + h, VK_FILTER_NEAREST);
}
static void ReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum fmt, GLenum, void* out) {
  Tex* s = FboColor(g.read_fbo);
  if (!s || !s->ok || w <= 0 || h <= 0) return;
  if (x < 0 || y < 0 || (uint32_t)(x + w) > s->w || (uint32_t)(y + h) > s->h) { Log("glReadPixels out of bounds: skipped"); return; }
  const uint32_t sbpp = s->fmt == VK_FORMAT_R32G32B32A32_UINT ? 16 : 4;
  const uint32_t row = (uint32_t)w * sbpp;
  Buf* pb = g.pack_buf ? s_bufs.Get(g.pack_buf) : nullptr;
  if (g.pack_buf && (!pb || !pb->mem)) return;
  // into a PBO with the image's own layout: the GPU writes it, glMapBufferRange waits for it
  const bool direct = pb && (fmt == GL_RGBA || sbpp == 16) && !((uintptr_t)out & 15) && (uintptr_t)out + (size_t)row * h <= pb->size;
  Alloc rb = direct ? pb->mem : s_heaps[kHeapRead].Allocate(row * h, 256);
  if (!rb) return;
  EndRendering();
  Sync(true);
  s->used_sub = s_sub;
  VkBufferImageCopy c = {};
  c.bufferOffset = rb.off + (direct ? (uintptr_t)out : 0);
  c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  c.imageOffset = {x, y, 0};
  c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
  vkCmdCopyImageToBuffer(s_cmd, s->img, VK_IMAGE_LAYOUT_GENERAL, rb.buf, 1, &c);
  s_dirty_xfer = true;
  if (direct) { pb->gpu_write = s_sub; return; }
  Finish();
  uint8_t* dstp = pb ? pb->mem.cpu + (uintptr_t)out : (uint8_t*)out;
  const uint32_t bpp = sbpp == 16 ? 16 : fmt == GL_RGB ? 3 : 4;
  const uint32_t orow = ((uint32_t)w * bpp + g.pack_align - 1) & ~(uint32_t)(g.pack_align - 1);
  if (!pb || (uintptr_t)out + (size_t)orow * h <= pb->size)
    for (int r2 = 0; r2 < h; ++r2) {
      const uint8_t* sp = rb.cpu + (size_t)r2 * row;
      uint8_t* dp = dstp + (size_t)r2 * orow;
      if (bpp != 3) std::memcpy(dp, sp, row);
      else for (int i = 0; i < w; ++i) { dp[i * 3] = sp[i * 4]; dp[i * 3 + 1] = sp[i * 4 + 1]; dp[i * 3 + 2] = sp[i * 4 + 2]; }
    }
  s_heaps[kHeapRead].Free(rb);
}

// ---- fixed state
static bool* Cap(GLenum c) {
  switch (c) {
    case GL_BLEND: return &g.blend;
    case GL_DEPTH_TEST: return &g.depth_test;
    case GL_CULL_FACE: return &g.cull;
    case GL_SCISSOR_TEST: return &g.scissor;
    case GL_COLOR_LOGIC_OP: return &g.logic;
    case GL_DEPTH_CLAMP: return &g.depth_clamp;
    case GL_RASTERIZER_DISCARD: return &g.raster_discard;
    default: return nullptr;
  }
}
static void Enable(GLenum c) { if (bool* p = Cap(c)) *p = true; }
static void Disable(GLenum c) { if (bool* p = Cap(c)) *p = false; }
static GLboolean IsEnabled(GLenum c) { bool* p = Cap(c); return p && *p; }
static void BlendEquationSeparate(GLenum r, GLenum a) { g.blend_eq_rgb = r; g.blend_eq_a = a; }
static void BlendFuncSeparate(GLenum sr, GLenum dr, GLenum sa, GLenum da) { g.bsrc_rgb = sr; g.bdst_rgb = dr; g.bsrc_a = sa; g.bdst_a = da; }
static void DepthFunc(GLenum f) { g.depth_func = f; }
static void DepthMask(GLboolean m) { g.depth_mask = m; }
static void DepthRange(GLdouble n, GLdouble f) { g.dr[0] = n; g.dr[1] = f; }
static void ColorMask(GLboolean r, GLboolean gg, GLboolean bb, GLboolean a) { g.cmask[0] = r; g.cmask[1] = gg; g.cmask[2] = bb; g.cmask[3] = a; }
static void LogicOp(GLenum op) { g.logic_op = op; }
static void CullFace(GLenum f) { g.cull_face = f; }
static void FrontFace(GLenum f) { g.front_face = f; }
static void Viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
  g.vp[0] = x; g.vp[1] = y; g.vp[2] = w; g.vp[3] = h;
  g.vpf[0] = (float)x; g.vpf[1] = (float)y; g.vpf[2] = (float)w; g.vpf[3] = (float)h;
}
static void ViewportIndexedf(GLuint i, GLfloat x, GLfloat y, GLfloat w, GLfloat h) {
  if (i) return;
  g.vpf[0] = x; g.vpf[1] = y; g.vpf[2] = w; g.vpf[3] = h;
  g.vp[0] = (GLint)x; g.vp[1] = (GLint)y; g.vp[2] = (GLint)w; g.vp[3] = (GLint)h;
}
static void Scissor(GLint x, GLint y, GLsizei w, GLsizei h) { g.sc[0] = x; g.sc[1] = y; g.sc[2] = w; g.sc[3] = h; }
static void ClearColor(GLfloat r, GLfloat gg, GLfloat bb, GLfloat a) { g.clear_color[0] = r; g.clear_color[1] = gg; g.clear_color[2] = bb; g.clear_color[3] = a; }
static void ClearDepth(GLdouble d) { g.clear_depth = d; }
// ---- draws
static uint64_t s_draws = 0;
struct DrawTimer {
  uint64_t t0 = NowNs();
  ~DrawTimer() { s_st_draw_ns += NowNs() - t0; }
};
static void DrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count, GLsizei inst, GLuint base) {
  DrawTimer dt;
  if (count <= 0 || inst <= 0 || !PrepareDraw(Prim(mode))) return;
  vkCmdDraw(s_cmd, (uint32_t)count, (uint32_t)inst, (uint32_t)first, base);
  ++s_draws;
}
static void DrawArrays(GLenum mode, GLint first, GLsizei count) { DrawArraysInstancedBaseInstance(mode, first, count, 1, 0); }
static void DrawIndexed(GLenum mode, GLsizei count, GLenum type, uintptr_t off, GLsizei inst, GLint base, GLuint first_inst) {
  DrawTimer dt;
  if (count <= 0 || inst <= 0 || !PrepareDraw(Prim(mode))) return;
  Buf* ib = s_bufs.Get(CurVao()->ebo);
  if (!ib || !ib->mem) return;
  const uint32_t isz = type == GL_UNSIGNED_INT ? 4 : type == GL_UNSIGNED_SHORT ? 2 : 1;
  if (isz == 1 && !s_caps.index8) { static int n = 0; if (n++ < 4) Log("8-bit indices not supported"); return; }
  const VkIndexType it = isz == 4 ? VK_INDEX_TYPE_UINT32 : isz == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT8_EXT;
  // bound once per memory block: the draw's place goes in firstIndex
  if (b.ibuf != ib->mem.buf || b.itype != it) { vkCmdBindIndexBuffer(s_cmd, ib->mem.buf, 0, it); b.ibuf = ib->mem.buf; b.itype = it; }
  vkCmdDrawIndexed(s_cmd, (uint32_t)count, (uint32_t)inst, (uint32_t)((ib->mem.off + off) / isz), base, first_inst);
  ++s_draws;
}
static void DrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* off, GLint base) { DrawIndexed(mode, count, type, (uintptr_t)off, 1, base, 0); }
static void DrawElements(GLenum mode, GLsizei count, GLenum type, const void* off) { DrawIndexed(mode, count, type, (uintptr_t)off, 1, 0, 0); }
static void DrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type, const void* off, GLsizei inst, GLuint base) {
  DrawIndexed(mode, count, type, (uintptr_t)off, inst, 0, base);
}

// vkCmdClearAttachments ignores the write mask: a masked colour clear is a full-screen triangle.
static void ClearMasked() {
  static GLuint prog = 0, vao = 0;
  static GLint loc = -1;
  if (!prog) {
    const char* vs = "#version 330 core\nvoid main() { gl_Position = vec4(float((gl_VertexID & 1) * 4) - 1.0, float((gl_VertexID & 2) * 2) - 1.0, 0.0, 1.0); }\n";
    const char* fs = "#version 330 core\nuniform vec4 uCol;\nout vec4 FragColor;\nvoid main() { FragColor = uCol; }\n";
    const GLuint sh[2] = {CreateShader(GL_VERTEX_SHADER), CreateShader(GL_FRAGMENT_SHADER)};
    ShaderSource(sh[0], 1, &vs, nullptr);
    ShaderSource(sh[1], 1, &fs, nullptr);
    prog = CreateProgram();
    for (GLuint s : sh) { CompileShader(s); AttachShader(prog, s); }
    LinkProgram(prog);
    for (GLuint s : sh) DeleteShader(s);
    loc = GetUniformLocation(prog, "uCol");
    GenVertexArrays(1, &vao);
  }
  const State save = g;
  g.prog = prog;
  g.vao = vao;
  g.blend = g.logic = g.depth_test = g.cull = g.raster_discard = false;
  g.vpf[0] = g.vpf[1] = 0;
  g.vpf[2] = (float)s_rt_ext.width;
  g.vpf[3] = (float)s_rt_ext.height;
  g.dr[0] = 0; g.dr[1] = 1;
  Uniform4fv(loc, 1, save.clear_color);
  DrawArrays(GL_TRIANGLES, 0, 3);
  g = save;
}
static void Clear(GLbitfield mask) {
  s_clearing = true;
  const bool bound = BindTargets();
  s_clearing = false;
  if (!bound) return;
  VkClearAttachment ca[2];
  uint32_t n = 0;
  if ((mask & GL_COLOR_BUFFER_BIT) && b.rt_color) {
    const uint8_t cm = CMask();
    if (cm == 15 && s_dg != 3 && s_dg != 6) {
      ca[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      ca[n].colorAttachment = 0;
      std::memcpy(ca[n].clearValue.color.float32, g.clear_color, 16);
      ++n;
    } else if (cm) {
      ClearMasked();
    }
  }
  if ((mask & GL_DEPTH_BUFFER_BIT) && g.depth_mask && b.rt_depth) {
    ca[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    ca[n].clearValue.depthStencil = {(float)std::clamp(g.clear_depth, 0.0, 1.0), 0};
    ++n;
  }
  VkClearRect r = {CurScissor(), 0, 1};
  if (n && r.rect.extent.width && r.rect.extent.height) vkCmdClearAttachments(s_cmd, n, ca, 1, &r);
}

// ---- synchronisation
static GLsync FenceSync(GLenum, GLbitfield) { FenceObj* f = new FenceObj(); f->sub = s_sub; return (GLsync)f; }
static GLenum ClientWaitSync(GLsync sy, GLbitfield flags, GLuint64 timeout) {
  FenceObj* f = (FenceObj*)sy;
  if (!f) return GL_WAIT_FAILED;
  if (f->sub == s_sub) {
    if (!timeout && !(flags & GL_SYNC_FLUSH_COMMANDS_BIT)) return GL_TIMEOUT_EXPIRED;  // a poll does not split the frame
    Submit(false);
  }
  return WaitSub(f->sub, timeout) ? GL_CONDITION_SATISFIED : GL_TIMEOUT_EXPIRED;
}
static void DeleteSync(GLsync sy) { delete (FenceObj*)sy; }
static void GlFinish() { Finish(); }
static void Flush() { Submit(false); }

// ---- queries
static GLenum GetError() { GLenum e = g.error; g.error = GL_NO_ERROR; return e; }
static const char* const kExt[] = {"GL_ARB_separate_shader_objects", "GL_ARB_buffer_storage", "GL_ARB_gpu_shader5",
                                   "GL_ARB_blend_func_extended", "GL_ARB_texture_buffer_object"};
static const GLubyte* GetString(GLenum n) {
  switch (n) {
    case GL_VENDOR: return (const GLubyte*)"vkgl";
    case GL_RENDERER: return (const GLubyte*)s_props.deviceName;
    case GL_VERSION: return (const GLubyte*)"4.3 vkgl (Vulkan)";
    case GL_SHADING_LANGUAGE_VERSION: return (const GLubyte*)"4.60 (SPIR-V)";
    default: return (const GLubyte*)"";
  }
}
static const GLubyte* GetStringi(GLenum n, GLuint i) {
  if (n == GL_EXTENSIONS && i < sizeof(kExt) / sizeof(kExt[0])) return (const GLubyte*)kExt[i];
  return nullptr;
}
static void GetIntegerv(GLenum pn, GLint* v) {
  switch (pn) {
    case GL_MAJOR_VERSION: *v = 4; break;
    case GL_MINOR_VERSION: *v = 3; break;
    case GL_NUM_EXTENSIONS: *v = (GLint)(sizeof(kExt) / sizeof(kExt[0])); break;
    case GL_DRAW_FRAMEBUFFER_BINDING: *v = (GLint)g.draw_fbo; break;
    case GL_READ_FRAMEBUFFER_BINDING: *v = (GLint)g.read_fbo; break;
    case GL_CURRENT_PROGRAM: *v = (GLint)g.prog; break;
    case GL_VIEWPORT: std::memcpy(v, g.vp, 16); break;
    case GL_SCISSOR_BOX: std::memcpy(v, g.sc, 16); break;
    case GL_PACK_ALIGNMENT: *v = g.pack_align; break;
    case GL_UNPACK_ALIGNMENT: *v = g.unpack_align; break;
    case GL_MAX_TEXTURE_BUFFER_SIZE: *v = (GLint)std::min<uint32_t>(s_props.limits.maxTexelBufferElements, 1u << 27); break;
    case GL_MAX_TEXTURE_SIZE: *v = 16384; break;
    case GL_NUM_PROGRAM_BINARY_FORMATS: *v = 0; break;
    case GL_ACTIVE_TEXTURE: *v = GL_TEXTURE0 + g.active_unit; break;
    case GL_VERTEX_ARRAY_BINDING: *v = (GLint)g.vao; break;
    case GL_ARRAY_BUFFER_BINDING: *v = (GLint)g.array_buf; break;
    case GL_TEXTURE_BINDING_2D: *v = (GLint)g.tex2d[g.active_unit]; break;
    default: *v = 0; break;
  }
}
static void GetFloatv(GLenum pn, GLfloat* v) {
  if (pn == GL_COLOR_CLEAR_VALUE) std::memcpy(v, g.clear_color, 16);
  else *v = 0;
}
static void GetBooleanv(GLenum pn, GLboolean* v) {
  if (pn == GL_COLOR_WRITEMASK) for (int i = 0; i < 4; ++i) v[i] = g.cmask[i];
  else *v = 0;
}
// timer queries: not available (result 0, always "ready")
static void GenQueries(GLsizei n, GLuint* ids) { for (GLsizei i = 0; i < n; ++i) ids[i] = (GLuint)(i + 1); }
static void BeginQuery(GLenum, GLuint) {}
static void EndQuery(GLenum) {}
static void QueryCounter(GLuint, GLenum) {}
static void GetQueryObjectiv(GLuint, GLenum pn, GLint* v) { *v = pn == GL_QUERY_RESULT_AVAILABLE ? 1 : 0; }
static void GetQueryObjectui64v(GLuint, GLenum, GLuint64* v) { *v = 0; }
static void TransformFeedbackVaryings(GLuint, GLsizei, const GLchar* const*, GLenum) {}
static void BeginTransformFeedback(GLenum) {}
static void EndTransformFeedback() {}

static GLuint GetUniformBlockIndex(GLuint, const GLchar*) { return GL_INVALID_INDEX; }  // no user blocks (NWII_R2_XDUBO stays off)
static void UniformBlockBinding(GLuint, GLuint, GLuint) {}

// ---- loaded by glad but not used by the runtime
// Each missing name gets its own stub, so a call says which function it was (once).
constexpr int kMaxMissing = 400;
static const char* s_missing[kMaxMissing];
static int s_nmissing = 0;
template <int N> static void Missing() {
  static bool said = false;
  if (!said) Log("%s is not implemented: call ignored", s_missing[N] ? s_missing[N] : "a GL function");
  said = true;
}
template <int... N> static void* MissingStub(int i, std::integer_sequence<int, N...>) {
  static void* const t[] = {(void*)&Missing<N>...};
  return t[i];
}

// ============================================================ name table
struct Fn { const char* name; void* fn; };
#define F(n) {"gl" #n, (void*)&n}
static const Fn kFns[] = {
    F(GetUniformBlockIndex), F(UniformBlockBinding),
    F(ActiveTexture), F(AttachShader), F(BeginQuery), F(BeginTransformFeedback), F(BindBuffer), F(BindBufferBase),
    F(BindFramebuffer), F(BindProgramPipeline), F(BindRenderbuffer), F(BindSampler), F(BindTexture),
    F(BindVertexArray), F(BlendEquationSeparate), F(BlendFuncSeparate), F(BlitFramebuffer), F(BufferData),
    F(BufferStorage), F(BufferSubData), F(CheckFramebufferStatus), F(Clear), F(ClearColor), F(ClearDepth),
    F(ClientWaitSync), F(ColorMask), F(CompileShader), F(CopyTexSubImage2D), F(CreateProgram), F(CreateShader),
    F(CullFace), F(DeleteBuffers), F(DeleteFramebuffers), F(DeleteProgram), F(DeleteProgramPipelines),
    F(DeleteRenderbuffers), F(DeleteShader), F(DeleteSync), F(DeleteTextures), F(DeleteVertexArrays), F(DepthFunc),
    F(DepthMask), F(DepthRange), F(DetachShader), F(Disable), F(DisableVertexAttribArray), F(DrawArrays),
    F(DrawElements), F(DrawElementsBaseVertex), F(Enable), F(EnableVertexAttribArray), F(EndQuery),
    F(EndTransformFeedback), F(FenceSync), F(Flush), F(FramebufferRenderbuffer), F(FramebufferTexture2D),
    F(FramebufferTextureLayer), F(FrontFace), F(GenBuffers), F(GenFramebuffers), F(GenProgramPipelines),
    F(GenQueries), F(QueryCounter), F(GenRenderbuffers), F(GenSamplers), F(GenTextures), F(GenVertexArrays), F(GetBooleanv),
    F(GetBufferSubData), F(GetError), F(GetFloatv), F(GetFramebufferAttachmentParameteriv), F(GetIntegerv),
    F(GetProgramInfoLog), F(GetProgramiv), F(GetQueryObjectiv), F(GetQueryObjectui64v), F(GetShaderInfoLog),
    F(GetShaderiv), F(GetString), F(GetStringi), F(GetUniformLocation), F(IsEnabled), F(LinkProgram), F(LogicOp),
    F(MapBufferRange), F(PixelStorei), F(ProgramParameteri), F(ProgramUniform1i), F(ProgramUniform1ui),
    F(ProgramUniform1f), F(ProgramUniform1iv), F(ProgramUniform2fv), F(ProgramUniform4fv), F(ProgramUniform4iv),
    F(ProgramUniformMatrix4fv), F(ReadPixels), F(RenderbufferStorage), F(SamplerParameteri), F(Scissor),
    F(ShaderSource), F(TexBuffer), F(TexImage2D), F(TexImage3D), F(TexParameteri), F(TexSubImage2D),
    F(TransformFeedbackVaryings), F(Uniform1i), F(Uniform1f), F(Uniform1ui), F(Uniform1iv), F(Uniform2fv),
    F(Uniform3i), F(Uniform4fv), F(Uniform4iv), F(UniformMatrix4fv), F(UnmapBuffer), F(UseProgram),
    F(UseProgramStages), F(ViewportIndexedf), F(VertexAttribPointer), F(VertexAttribIPointer), F(VertexAttribDivisor), F(Viewport),
    F(DrawElementsInstancedBaseInstance), F(DrawArraysInstancedBaseInstance),
    {"glFinish", (void*)&GlFinish},
};
#undef F

void* GetProcAddress(const char* name) {
  for (const auto& f : kFns)
    if (!std::strcmp(f.name, name)) return f.fn;
  // program binaries (vkgl has its own caches), multidraw: reported as missing
  if (!std::strcmp(name, "glGetProgramBinary") || !std::strcmp(name, "glProgramBinary") ||
      !std::strcmp(name, "glMultiDrawElementsIndirect") || !std::strcmp(name, "glClearTexSubImage")) return nullptr;
  for (int i = 0; i < s_nmissing; ++i)
    if (!std::strcmp(s_missing[i], name)) return MissingStub(i, std::make_integer_sequence<int, kMaxMissing>());
  if (s_nmissing < kMaxMissing - 1) s_missing[s_nmissing++] = strdup(name);
  return MissingStub(s_nmissing - 1, std::make_integer_sequence<int, kMaxMissing>());
}

// ============================================================ swapchain
static VkSurfaceKHR s_surf;
static VkSwapchainKHR s_swap;
static VkExtent2D s_swap_ext;
struct SwapImg { VkImage img; VkSemaphore rendered; };
static std::vector<SwapImg> s_swimg;
static VkSemaphore s_acq[4];
static uint32_t s_acq_i = 0;
static bool s_swap_stale = false, s_swap_novsync = false;  // novsync: how the current swapchain was made
#ifndef __SWITCH__
static SDL_Window* s_win;
#endif

static void DestroySwapchain() {
  for (auto& i : s_swimg) if (i.rendered) vkDestroySemaphore(s_dev, i.rendered, nullptr);
  s_swimg.clear();
  if (s_swap) vkDestroySwapchainKHR(s_dev, s_swap, nullptr);
  s_swap = VK_NULL_HANDLE;
}
static bool CreateSwapchain() {
  if (!s_surf) return false;
  vkDeviceWaitIdle(s_dev);
  DestroySwapchain();
  VkSurfaceCapabilitiesKHR caps;
  if (!Check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_phys, s_surf, &caps), "surface capabilities")) return false;
  VkExtent2D e = caps.currentExtent;
  if (e.width == 0xFFFFFFFFu) {
    e = {(uint32_t)kFbW, (uint32_t)kFbH};
#ifndef __SWITCH__
    int w = 0, h = 0;
    SDL_Vulkan_GetDrawableSize(s_win, &w, &h);
    if (w > 0 && h > 0) e = {(uint32_t)w, (uint32_t)h};
#endif
    e.width = std::clamp(e.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    e.height = std::clamp(e.height, caps.minImageExtent.height, caps.maxImageExtent.height);
  }
  if (!e.width || !e.height) return false;  // minimised
  uint32_t n = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surf, &n, nullptr);
  std::vector<VkSurfaceFormatKHR> fm(n);
  vkGetPhysicalDeviceSurfaceFormatsKHR(s_phys, s_surf, &n, fm.data());
  if (!n) return false;
  VkSurfaceFormatKHR pick = fm[0];
  for (const auto& f : fm)  // no sRGB conversion: the runtime writes display values
    if (f.format == VK_FORMAT_R8G8B8A8_UNORM || f.format == VK_FORMAT_B8G8R8A8_UNORM) { pick = f; break; }
  VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;
  if (!s_swap_interval) {
    vkGetPhysicalDeviceSurfacePresentModesKHR(s_phys, s_surf, &n, nullptr);
    std::vector<VkPresentModeKHR> pms(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(s_phys, s_surf, &n, pms.data());
    for (VkPresentModeKHR m : pms) if (m == VK_PRESENT_MODE_IMMEDIATE_KHR || (m == VK_PRESENT_MODE_MAILBOX_KHR && pm == VK_PRESENT_MODE_FIFO_KHR)) pm = m;
  }
  VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
  ci.surface = s_surf;
  ci.minImageCount = std::max(3u, caps.minImageCount);
  if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
  ci.imageFormat = pick.format;
  ci.imageColorSpace = pick.colorSpace;
  ci.imageExtent = e;
  ci.imageArrayLayers = 1;
  ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.preTransform = caps.currentTransform;
  ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  ci.presentMode = pm;
  ci.clipped = VK_TRUE;
  if (!Check(vkCreateSwapchainKHR(s_dev, &ci, nullptr, &s_swap), "vkCreateSwapchainKHR")) { s_swap = VK_NULL_HANDLE; return false; }
  vkGetSwapchainImagesKHR(s_dev, s_swap, &n, nullptr);
  std::vector<VkImage> im(n);
  vkGetSwapchainImagesKHR(s_dev, s_swap, &n, im.data());
  VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  for (VkImage i : im) { SwapImg s = {i, VK_NULL_HANDLE}; vkCreateSemaphore(s_dev, &si, nullptr, &s.rendered); s_swimg.push_back(s); }
  s_swap_ext = e;
  s_swap_stale = false;
  s_swap_novsync = !s_swap_interval;
  Log("swapchain %ux%u, %u images, format %d, %s", e.width, e.height, n, (int)pick.format, pm == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : "no vsync");
  return true;
}
static void MakeFb(int w, int h) {
  kFbW = w;
  kFbH = h;
  MakeImage(s_fb, (uint32_t)w, (uint32_t)h, VK_FORMAT_R8G8B8A8_UNORM);
  MakeImage(s_fbdepth, (uint32_t)w, (uint32_t)h, s_depth_fmt);
  s_rt_changed = true;
}

// ============================================================ start-up
bool Active() { return s_active; }

static VKAPI_ATTR VkBool32 VKAPI_CALL DebugCb(VkDebugUtilsMessageSeverityFlagBitsEXT, VkDebugUtilsMessageTypeFlagsEXT,
                                              const VkDebugUtilsMessengerCallbackDataEXT* d, void*) {
  static int n = 0;
  if (n++ < 60) Log("validation: %s", d->pMessage);
  return VK_FALSE;
}

static bool CreateInstance(bool& want_surface) {
  std::vector<const char*> ext, lay;
#ifdef __SWITCH__
  ext = {VK_KHR_SURFACE_EXTENSION_NAME, VK_NN_VI_SURFACE_EXTENSION_NAME};
#else
  const char* hl = std::getenv("NWII_VK_HEADLESS");
  if (!(hl && *hl == '1')) {
    s_win = SDL_CreateWindow("NWiiRecomp", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                             SDL_WINDOW_VULKAN | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!s_win) Log("no Vulkan window (%s): rendering without a screen", SDL_GetError());
  }
  want_surface = s_win != nullptr;
  if (s_win) {
    unsigned n = 0;
    SDL_Vulkan_GetInstanceExtensions(s_win, &n, nullptr);
    ext.resize(n);
    SDL_Vulkan_GetInstanceExtensions(s_win, &n, ext.data());
  }
  const char* val = std::getenv("NWII_VK_VALIDATE");
  const bool validate = val && *val == '1';
  if (validate) { lay.push_back("VK_LAYER_KHRONOS_validation"); ext.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME); }
#endif
  VkApplicationInfo ai = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  ai.pApplicationName = "NSMBW Recomp";
  ai.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ii = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ii.pApplicationInfo = &ai;
  ii.enabledExtensionCount = (uint32_t)ext.size();
  ii.ppEnabledExtensionNames = ext.data();
  ii.enabledLayerCount = (uint32_t)lay.size();
  ii.ppEnabledLayerNames = lay.data();
  if (!Check(vkCreateInstance(&ii, nullptr, &s_inst), "vkCreateInstance")) return false;
#ifdef __SWITCH__
  NWindow* nw = nwindowGetDefault();
  const char* e = std::getenv("NWII_DK_FB");  // same option as the deko3d backend: height of the output image
  if (const int h = e ? std::atoi(e) : 0; h == 720 || h == 1080 || h == 1440 || h == 2160) { kFbH = h; kFbW = h * 16 / 9; }
  nwindowSetDimensions(nw, (u32)kFbW, (u32)kFbH);
  VkViSurfaceCreateInfoNN si = {VK_STRUCTURE_TYPE_VI_SURFACE_CREATE_INFO_NN};
  si.window = nw;
  if (!Check(vkCreateViSurfaceNN(s_inst, &si, nullptr, &s_surf), "vkCreateViSurfaceNN")) return false;
#else
  if (validate) {
    VkDebugUtilsMessengerCreateInfoEXT di = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    di.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
    di.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    di.pfnUserCallback = DebugCb;
    VkDebugUtilsMessengerEXT m;
    if (auto f = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(s_inst, "vkCreateDebugUtilsMessengerEXT")) f(s_inst, &di, nullptr, &m);
  }
  if (s_win && !SDL_Vulkan_CreateSurface(s_win, s_inst, &s_surf)) { Log("SDL_Vulkan_CreateSurface: %s", SDL_GetError()); s_surf = VK_NULL_HANDLE; want_surface = false; }
#endif
  return true;
}

static bool CreateDevice(bool want_surface) {
  uint32_t n = 0;
  vkEnumeratePhysicalDevices(s_inst, &n, nullptr);
  std::vector<VkPhysicalDevice> pd(n);
  vkEnumeratePhysicalDevices(s_inst, &n, pd.data());
  if (!n) { Log("no Vulkan device"); return false; }
  const char* de = std::getenv("NWII_VK_DEVICE");
  s_phys = pd[de ? (size_t)std::clamp(std::atoi(de), 0, (int)n - 1) : 0];
  vkGetPhysicalDeviceProperties(s_phys, &s_props);
  vkGetPhysicalDeviceMemoryProperties(s_phys, &s_memprops);
  if (s_props.apiVersion < VK_API_VERSION_1_3) { Log("%s: Vulkan 1.3 is needed", s_props.deviceName); return false; }

  vkEnumerateDeviceExtensionProperties(s_phys, nullptr, &n, nullptr);
  std::vector<VkExtensionProperties> ep(n);
  vkEnumerateDeviceExtensionProperties(s_phys, nullptr, &n, ep.data());
  auto has = [&](const char* e) { for (auto& p : ep) if (!std::strcmp(p.extensionName, e)) return true; return false; };
  if (!has(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) { Log("VK_KHR_push_descriptor is missing"); return false; }

  vkGetPhysicalDeviceQueueFamilyProperties(s_phys, &n, nullptr);
  std::vector<VkQueueFamilyProperties> qp(n);
  vkGetPhysicalDeviceQueueFamilyProperties(s_phys, &n, qp.data());
  s_qfam = ~0u;
  for (uint32_t i = 0; i < n && s_qfam == ~0u; ++i) {
    VkBool32 pres = VK_TRUE;
    if (want_surface) vkGetPhysicalDeviceSurfaceSupportKHR(s_phys, i, s_surf, &pres);
    if ((qp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && pres) s_qfam = i;
  }
  if (s_qfam == ~0u) { Log("no graphics queue"); return false; }

  VkPhysicalDeviceFeatures2 have = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  VkPhysicalDeviceVulkan12Features h12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceVulkan13Features h13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceDepthClipControlFeaturesEXT hcc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT};
  VkPhysicalDeviceExtendedDynamicState2FeaturesEXT hd2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
  VkPhysicalDeviceExtendedDynamicState3FeaturesEXT hd3 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
  VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT hvi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
  VkPhysicalDeviceIndexTypeUint8FeaturesEXT hi8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT};
  std::vector<const char*> ext = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME};
  if (want_surface) ext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
  void** tail = &have.pNext;
  auto chain = [&](auto& s, const char* e) {
    if (e && !has(e)) return;
    if (e) ext.push_back(e);
    *tail = &s;
    tail = &s.pNext;
  };
  // NWII_VK_MIN=1: without the optional extensions (tests the fallback paths)
  const char* mn = std::getenv("NWII_VK_MIN");
  const bool minimal = mn && *mn == '1';
  chain(h12, nullptr);
  chain(h13, nullptr);
  if (!minimal) {
    chain(hcc, VK_EXT_DEPTH_CLIP_CONTROL_EXTENSION_NAME);
    chain(hd2, VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    chain(hd3, VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);
    chain(hvi, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
    chain(hi8, VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME);
  }
  vkGetPhysicalDeviceFeatures2(s_phys, &have);
  if (!h12.timelineSemaphore || !h13.dynamicRendering || !h13.synchronization2) { Log("needed Vulkan 1.3 features are missing"); return false; }
  s_caps.clip_control = hcc.depthClipControl;
  s_caps.dyn_logicop = hd2.extendedDynamicState2LogicOp;
  s_caps.dyn_blend = hd3.extendedDynamicState3ColorBlendEnable && hd3.extendedDynamicState3ColorBlendEquation && hd3.extendedDynamicState3ColorWriteMask;
  s_caps.dyn_logic_en = hd3.extendedDynamicState3LogicOpEnable;
  s_caps.dyn_clamp = hd3.extendedDynamicState3DepthClampEnable;
  s_caps.dyn_vertex = hvi.vertexInputDynamicState;
  s_caps.dual_src = have.features.dualSrcBlend;
  s_caps.index8 = hi8.indexTypeUint8;
  // only what is used
  const VkPhysicalDeviceFeatures hf = have.features;
  have.features = {};
  have.features.dualSrcBlend = hf.dualSrcBlend;
  have.features.logicOp = hf.logicOp;
  have.features.depthClamp = hf.depthClamp;
  auto keep12 = h12;
  h12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  h12.pNext = keep12.pNext;
  h12.timelineSemaphore = VK_TRUE;
  auto keep13 = h13;
  h13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  h13.pNext = keep13.pNext;
  h13.dynamicRendering = h13.synchronization2 = VK_TRUE;

  const float prio = 1.0f;
  VkDeviceQueueCreateInfo qi = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qi.queueFamilyIndex = s_qfam;
  qi.queueCount = 1;
  qi.pQueuePriorities = &prio;
  VkDeviceCreateInfo di = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  di.pNext = &have;
  di.queueCreateInfoCount = 1;
  di.pQueueCreateInfos = &qi;
  di.enabledExtensionCount = (uint32_t)ext.size();
  di.ppEnabledExtensionNames = ext.data();
  if (!Check(vkCreateDevice(s_phys, &di, nullptr, &s_dev), "vkCreateDevice")) return false;
  vkGetDeviceQueue(s_dev, s_qfam, 0, &s_q);
#define LOAD(fn) p_##fn = (PFN_##fn)vkGetDeviceProcAddr(s_dev, #fn)
  LOAD(vkCmdPushDescriptorSetKHR);
  LOAD(vkCmdSetColorBlendEnableEXT);
  LOAD(vkCmdSetColorBlendEquationEXT);
  LOAD(vkCmdSetColorWriteMaskEXT);
  LOAD(vkCmdSetLogicOpEXT);
  LOAD(vkCmdSetLogicOpEnableEXT);
  LOAD(vkCmdSetDepthClampEnableEXT);
  LOAD(vkCmdSetVertexInputEXT);
#undef LOAD
  if (!p_vkCmdPushDescriptorSetKHR) return false;
  VkFormatProperties fp;
  vkGetPhysicalDeviceFormatProperties(s_phys, VK_FORMAT_D24_UNORM_S8_UINT, &fp);
  constexpr VkFormatFeatureFlags need = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
  if ((fp.optimalTilingFeatures & need) != need) s_depth_fmt = VK_FORMAT_D32_SFLOAT_S8_UINT;
  Log("%s, Vulkan %u.%u.%u, depth %s; dynamic: blend %d logic %d/%d clamp %d vertex %d; clip control %d, dual source %d",
      s_props.deviceName, VK_API_VERSION_MAJOR(s_props.apiVersion), VK_API_VERSION_MINOR(s_props.apiVersion),
      VK_API_VERSION_PATCH(s_props.apiVersion), s_depth_fmt == VK_FORMAT_D24_UNORM_S8_UINT ? "D24S8" : "D32S8", s_caps.dyn_blend,
      s_caps.dyn_logic_en, s_caps.dyn_logicop, s_caps.dyn_clamp, s_caps.dyn_vertex, s_caps.clip_control, s_caps.dual_src);
  return true;
}

bool Init() {
  if (s_active) return true;
  bool want_surface = true;
  if (!CreateInstance(want_surface) || !CreateDevice(want_surface)) return false;
  glslang::InitializeProcess();
  for (int i = 0; i < kNumHeaps; ++i) s_heaps[i].id = i;
  // small blocks: the console may give the program little memory (applet mode, Switch 1 titles)
  s_heaps[kHeapData].block = 8u << 20;
  s_heaps[kHeapRead].block = 2u << 20;
  s_heaps[kHeapImage].block = 16u << 20;
  s_dataring.chunk = 1u << 20;
  VkSemaphoreTypeCreateInfo ty = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
  ty.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  for (auto& a : s_acq) if (!Check(vkCreateSemaphore(s_dev, &si, nullptr, &a), "vkCreateSemaphore")) return false;
  si.pNext = &ty;
  if (!Check(vkCreateSemaphore(s_dev, &si, nullptr, &s_tl), "vkCreateSemaphore")) return false;
  BeginCmds();
  if (want_surface) {
    if (!CreateSwapchain()) return false;
    kFbW = (int)s_swap_ext.width;
    kFbH = (int)s_swap_ext.height;
  }
  MakeFb(kFbW, kFbH);
  MakeImage(s_black, 1, 1, VK_FORMAT_R8G8B8A8_UNORM);
  if (!s_fb.ok || !s_fbdepth.ok || !s_black.ok) return false;
  const uint32_t px = 0xFF000000u;
  Upload(s_black, 0, 0, 1, 1, GL_RGBA, &px);
  s_zero = s_heaps[kHeapData].Allocate(256, 256);
  if (!s_zero) return false;
  std::memset(s_zero.cpu, 0, 256);
  { const float one = 1.0f; std::memcpy(s_zero.cpu + 12, &one, 4); }  // GL's default attribute: 0,0,0,1
  DiskInit();
  LoadPipelines();
  Finish();
  s_active = true;
  Log("Vulkan backend ready (no OpenGL driver): output %dx%d", kFbW, kFbH);
  return true;
}

// ---- diagnostics (NWII_VK_DIAG=1)
// File: text line "VKD1 <variant>", then per image "<kind> <id> <w> <h> <rendered>\n" + RGBA rows (row 0 first).
struct DiagCopy { Alloc a; int w, h; };
static std::vector<DiagCopy> s_dg_copies;
static void DiagPass(const Tex* t) {
  if (t->w < 512 || t == &s_fb) return;
  const int w = (int)t->w * 27 / 64, h = (int)t->h * 9 / 64;  // the corner where the light maps are drawn
  Alloc a = s_heaps[kHeapRead].Allocate((uint32_t)(w * h * 4), 256);
  if (!a) return;
  EndRendering();
  Sync(true);
  VkBufferImageCopy c = {};
  c.bufferOffset = a.off;
  c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  c.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
  vkCmdCopyImageToBuffer(s_cmd, t->img, VK_IMAGE_LAYOUT_GENERAL, a.buf, 1, &c);
  s_dirty_xfer = true;
  s_dg_copies.push_back({a, w, h});
}
static void DiagWrite(int n) {
  const uint64_t cur = s_sub;
  const std::string path = s_cache_dir + "diag_" + std::to_string(n) + ".bin";
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) { Log("diag: cannot write %s", path.c_str()); return; }
  std::fprintf(f, "VKD1 %d\n", s_dg);
  std::vector<uint8_t> px;
  const State save = g;
  GLuint fbo = 0;
  GenFramebuffers(1, &fbo);
  if (s_dg_pass) {
    Finish();
    for (size_t i = 0; i < s_dg_copies.size(); ++i) {
      DiagCopy& c = s_dg_copies[i];
      std::fprintf(f, "P %d %d %d 1\n", (int)i, c.w, c.h);
      std::fwrite(c.a.cpu, 1, (size_t)c.w * c.h * 4, f);
      s_heaps[kHeapRead].Free(c.a);
    }
    s_dg_copies.clear();
  }
  std::vector<GLuint> ids;
  for (size_t i = 1; i < s_texs.v.size(); ++i) {
    Tex* t = s_texs.v[i].get();
    if (t && t->ok && t->fmt == VK_FORMAT_R8G8B8A8_UNORM && t->w <= 160 && t->h <= 160 && (t->used_sub == cur || s_dg == 2)) ids.push_back((GLuint)i);
  }
  g.read_fbo = fbo;
  g.pack_buf = 0;
  g.pack_align = 1;
  for (GLuint id : ids) {
    Tex* t = s_texs.Get(id);
    s_fbos.Get(fbo)->color = id;
    px.resize((size_t)t->w * t->h * 4);
    const bool rt = t->rt_sub == cur;
    ReadPixels(0, 0, (GLsizei)t->w, (GLsizei)t->h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    std::fprintf(f, "T %u %u %u %d\n", id, t->w, t->h, rt);
    std::fwrite(px.data(), 1, px.size(), f);
  }
  g.read_fbo = 0;
  px.resize((size_t)s_fb.w * s_fb.h * 4);
  ReadPixels(0, 0, (GLsizei)s_fb.w, (GLsizei)s_fb.h, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
  std::vector<uint8_t> half;
  for (uint32_t y = 0; y + 1 < s_fb.h; y += 2)
    for (uint32_t x = 0; x + 1 < s_fb.w; x += 2) half.insert(half.end(), &px[((size_t)y * s_fb.w + x) * 4], &px[((size_t)y * s_fb.w + x) * 4] + 4);
  std::fprintf(f, "F 0 %u %u 1\n", s_fb.w / 2, s_fb.h / 2);
  std::fwrite(half.data(), 1, half.size(), f);
  std::fclose(f);
  DeleteFramebuffers(1, &fbo);
  g = save;
  Log("diag: variant %d, %d small textures -> %s", s_dg, (int)ids.size(), path.c_str());
}
static void DiagFrame() {
  static const bool on = [] { const char* e = std::getenv("NWII_VK_DIAG"); return e && *e == '1'; }();
  static int phase = -1, wait = 0;
  constexpr int kPhases = 8, kFrames = 45;  // 0..6 = the variants, 7 = normal + the EFB corner after every pass
  if (!on || phase >= kPhases) return;
  int maps = 0;
  for (auto& t : s_texs.v) if (t && t->ok && t->w <= 160 && t->h == t->w && t->rt_sub + (s_dg == 2 ? 200 : 0) >= s_sub) ++maps;
  if (maps < 12) { wait = 0; return; }  // not a screen with light maps
  if (phase < 0) {
    if (++wait < 240) return;  // 4 s on it: the title has finished fading in
    phase = 0;
    wait = 0;
  }
  ++wait;
  if (phase == 7 && wait == kFrames - 1) s_dg_pass = true;
  if (wait < kFrames) return;
  DiagWrite(phase);
  s_dg_pass = false;
  wait = 0;
  ++phase;
  s_dg = phase < 7 ? phase : 0;
  if (phase == kPhases) Log("diag: finished");
}

void SwapBuffers() {
  if (!s_active) return;
  DiagFrame();
  if (!s_fb_drawn) {  // nothing drawn to framebuffer 0 this frame: black
    const State save = g;
    g.draw_fbo = 0;
    g.scissor = false;
    for (bool& c : g.cmask) c = true;
    g.clear_color[0] = g.clear_color[1] = g.clear_color[2] = 0;
    g.clear_color[3] = 1;
    Clear(GL_COLOR_BUFFER_BIT);
    g = save;
  }
  s_fb_drawn = false;
  uint32_t idx = 0;
  bool present = false;
  VkSemaphore acq = VK_NULL_HANDLE;
  if (s_surf) {
    static int differ = 0;
    differ = (s_swap_interval == 0) != s_swap_novsync ? differ + 1 : 0;
    if (differ >= 4) s_swap_stale = true;
    if (!s_swap || s_swap_stale) {
      differ = 0;
      Finish();
      CreateSwapchain();
    }
    for (int tries = 0; s_swap && tries < 2 && !present; ++tries) {
      acq = s_acq[s_acq_i];
      const uint64_t t0 = NowNs();
      const VkResult r = vkAcquireNextImageKHR(s_dev, s_swap, 2000000000ull, acq, VK_NULL_HANDLE, &idx);
      s_st_acquire_ns += NowNs() - t0;
      if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        present = true;
        s_acq_i = (s_acq_i + 1) % 4;
        if (r == VK_SUBOPTIMAL_KHR) s_swap_stale = true;
      } else if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        Finish();
        CreateSwapchain();
      } else {
        Check(r, "vkAcquireNextImageKHR");
        break;
      }
    }
  }
  if (present) {
    EndRendering();
    Sync(true);
    VkImageMemoryBarrier2 ib = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    ib.srcStageMask = kStXfer;
    ib.dstStageMask = kStXfer;
    ib.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ib.image = s_swimg[idx].img;
    ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &ib;
    vkCmdPipelineBarrier2(s_cmd, &di);
    VkImageBlit bl = {};
    bl.srcSubresource = bl.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    bl.srcOffsets[0] = {0, (int32_t)s_fb.h, 0};  // row 0 is the bottom one: flip
    bl.srcOffsets[1] = {(int32_t)s_fb.w, 0, 1};
    bl.dstOffsets[1] = {(int32_t)s_swap_ext.width, (int32_t)s_swap_ext.height, 1};
    const bool same = s_fb.w == s_swap_ext.width && s_fb.h == s_swap_ext.height;
    vkCmdBlitImage(s_cmd, s_fb.img, VK_IMAGE_LAYOUT_GENERAL, ib.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                   same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    ib.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    ib.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
    ib.dstAccessMask = 0;
    ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    ib.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    vkCmdPipelineBarrier2(s_cmd, &di);
    s_fb.used_sub = s_sub;
    Submit(true, acq, s_swimg[idx].rendered);
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &s_swimg[idx].rendered;
    pi.swapchainCount = 1;
    pi.pSwapchains = &s_swap;
    pi.pImageIndices = &idx;
    const VkResult r = vkQueuePresentKHR(s_q, &pi);
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) s_swap_stale = true;
    else Check(r, "vkQueuePresentKHR");
  } else {
    Submit(true);
  }
  ++s_seq;
  PollFences(false);
  while (s_inflight.size() > 2) PollFences(true);  // at most 2 frames in flight
  if (s_swap && ((int)s_swap_ext.width != kFbW || (int)s_swap_ext.height != kFbH)) MakeFb((int)s_swap_ext.width, (int)s_swap_ext.height);
  static uint64_t frames = 0, saved_at = 0, t_win = NowNs();
  // new pipelines go to disk once things have settled, and at exit
  if (++frames - saved_at >= 1800) { saved_at = frames; SavePipelines(); }
  if (frames % 600 == 0) {
    auto us = [](uint64_t t) { return t / 1000.0 / 600.0; };
    const uint64_t now = NowNs();
    Log("frames %llu (%.1f fps), per frame: %.0f draws (%.0f us in vkgl), uniforms %.1f KB, barriers %.1f, passes %.1f, submits %.1f (%.0f us), "
        "acquire %.0f us; %d shaders compiled (%.0f ms), %d pipelines (%.0f ms); GPU memory %llu MB (in use: data %.1f, read %.1f, images %.1f)",
        (unsigned long long)frames, 600e9 / (double)(now - t_win), s_draws / 600.0, us(s_st_draw_ns), s_st_push_bytes / 600.0 / 1024.0,
        s_st_barriers / 600.0, s_st_rt / 600.0, s_submits / 600.0, us(s_st_submit_ns), us(s_st_acquire_ns), s_compiles, s_compile_us / 1000.0,
        s_pipe_n.load(), s_pipe_us.load() / 1000.0, (unsigned long long)((s_heaps[0].total + s_heaps[1].total + s_heaps[2].total) >> 20),
        s_heaps[0].used / 1048576.0, s_heaps[1].used / 1048576.0, s_heaps[2].used / 1048576.0);
    t_win = now;
    s_draws = s_st_draw_ns = s_st_push_bytes = s_st_barriers = s_st_rt = s_submits = s_st_submit_ns = s_st_acquire_ns = 0;
  }
}

void GetDrawableSize(int* w, int* h) { *w = kFbW; *h = kFbH; }
// The loading bar asks for interval 0 around each of its swaps: only a change that lasts recreates the swapchain
// (recreating it twice per step made the bar flicker on Switch 2). See SwapBuffers.
void SetSwapInterval(int i) { s_swap_interval = i; }
void Shutdown() {
  if (!s_dev) {  // start-up failed before the device: release the display so that a message can be shown
    if (s_surf) vkDestroySurfaceKHR(s_inst, s_surf, nullptr);
    s_surf = VK_NULL_HANDLE;
    return;
  }
  if (s_active) { FinishBuild(); Finish(); SavePipelines(); }
  s_active = false;
  vkDeviceWaitIdle(s_dev);
  // the display must be handed back clean (hbmenu uses it next); the rest goes with the process
  DestroySwapchain();
  if (s_surf) vkDestroySurfaceKHR(s_inst, s_surf, nullptr);
  s_surf = VK_NULL_HANDLE;
  if (s_diskf) std::fclose(s_diskf);
  s_diskf = nullptr;
}

}  // namespace dkgl
#endif  // NWII_VULKAN
