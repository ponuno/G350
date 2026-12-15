// gtav - native renderer: render thread, Plume device and the shadow window.

#include "renderer.h"

#include "backend.h"
#include "deferred_list.h"
#include "capture.h"
#include "frame.h"
#include "menu.h"
#include "paths.h"
#include "shader_compiler.h"

#include <rex/platform/exceptions.h>  // SehException: the render thread survives Mali blob segfaults

#include <plume_render_interface.h>

#ifdef _WIN32
// rexruntime.dll links SDL statically and exports none of it, so on Windows the native window is a
// plain Win32 window (Plume's HWND path) instead of an SDL one.
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include <rex/cvar.h>
#include <rex/logging.h>
#include <fmt/ranges.h>

#if defined(__linux__)
#include <execinfo.h>
#include <signal.h>
#include <unistd.h>
namespace {
void GtavCrashHandler(int sig) {
  void* frames[64];
  int count = backtrace(frames, 64);
  const char header[] = "\n[gtav_fast] CRASH SIGNAL\n";
  (void)!write(STDERR_FILENO, header, sizeof(header) - 1);
  backtrace_symbols_fd(frames, count, STDERR_FILENO);
  signal(sig, SIG_DFL);
  raise(sig);
}
__attribute__((constructor)) void GtavInstallCrashHandler() {
  signal(SIGSEGV, GtavCrashHandler);
  signal(SIGABRT, GtavCrashHandler);
  signal(SIGBUS, GtavCrashHandler);
}
}  // namespace
#endif

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <set>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <pthread/qos.h>
#endif

REXCVAR_DEFINE_STRING(gtav_native, "off", "GTAV", "Native renderer: off | shadow | on");
REXCVAR_DEFINE_BOOL(gtav_native_vsync, true, "GTAV", "Native renderer: wait for vertical sync when presenting");
REXCVAR_DEFINE_BOOL(gtav_native_exact_barriers, true, "GTAV",
                    "Native renderer: no TOP_OF_PIPE / BOTTOM_OF_PIPE next to other barrier stages (MoltenVK waits less)");
#ifdef __ANDROID__
#define GTAV_LOAD_CLEARS_DEFAULT false  // no measured gain; walk tests showed more lighting squares with it
#else
#define GTAV_LOAD_CLEARS_DEFAULT false
#endif
REXCVAR_DEFINE_BOOL(gtav_native_record_thread, false, "GTAV",
                    "Native renderer: a second thread turns the frame's commands into the Vulkan command buffer "
                    "while the render thread prepares the next draws (deferred_list.h)");
REXCVAR_DEFINE_BOOL(gtav_native_load_clears, GTAV_LOAD_CLEARS_DEFAULT, "GTAV",
                    "Native renderer: a whole-target clear at the start of a render pass becomes its load op (tile "
                    "GPUs skip loading the old contents)");
REXCVAR_DEFINE_STRING(gtav_native_ab, "", "GTAV",
                      "Native renderer benchmark: name=a|b flips cvar name between a and b every 60 frames, logs averages");
REXCVAR_DEFINE_BOOL(gtav_native_flicker_catch, false, "GTAV",
                    "Native renderer: detect one-frame glitches (a frame unlike both neighbours), save them to "
                    "logs/flicker and log them");
REXCVAR_DEFINE_INT32(gtav_native_flicker_min_blocks, 6, "GTAV",
                     "Native renderer: --gtav_native_flicker_catch saves (up to 40) only glitches covering at "
                     "least this many 32-px blocks; smaller ones (often thin poles while driving) are only logged");
REXCVAR_DEFINE_BOOL(gtav_native_replay, false, "GTAV",
                    "Native renderer: keep the last 90 presented frames; F8 writes them to logs/replay");
REXCVAR_DEFINE_BOOL(gtav_native_fps, false, "GTAV", "Native renderer: on-screen frames-per-second counter");
REXCVAR_DEFINE_BOOL(gtav_native_hidden, false, "GTAV",
                    "Native renderer: keep every game window hidden (unattended test runs)");
REXCVAR_DEFINE_STRING(gtav_native_device, "NVIDIA", "GTAV",
                      "Substring of the Vulkan device name the native renderer prefers");
REXCVAR_DEFINE_STRING(gtav_native_spirv_dir, "", "GTAV",
                      "Directory of precompiled shaders (<vs|ps>_<hash>.spv); default derive/native/census1/spirv");

namespace plume {
std::unique_ptr<RenderInterface> CreateVulkanInterface();  // SDL3 build: window comes later
void SetVulkanPipelineCacheData(std::vector<uint8_t> data);  // plume-gtav.patch
std::vector<uint8_t> GetVulkanPipelineCacheData(RenderDevice* device);
extern uint32_t g_statRenderPasses, g_statBarriers;  // plume-gtav.patch
extern bool g_exactBarrierStages;
extern bool g_clearLoadOps;
extern uint32_t g_statLoadClears, g_statClearsInPass, g_statClearsPartial;
extern bool g_colorInputAttachments;
}


#ifdef __ANDROID__
#include <sched.h>
#include <unistd.h>
// Phones mix core sizes (Snapdragon 8 Gen 1: 4 little, 3 mid, 1 prime). The scheduler kept moving
// the renderer threads onto little cores, where recording a frame takes about 3x as long: keep
// them on the cores of the top two clusters (the upper half of the CPU numbers), except the last
// (prime) one, which the game's main thread gets (android_threads.cpp, --gtav_android_main_prime).
static void PinToBigCores() {
  int n = int(sysconf(_SC_NPROCESSORS_CONF));
  if (n < 4) return;
  cpu_set_t set;
  CPU_ZERO(&set);
  for (int i = n / 2; i < n - 1; i++) CPU_SET(i, &set);
  sched_setaffinity(0, sizeof(set), &set);
}
#else
static void PinToBigCores() {}
#endif

namespace gtav::native {
namespace {

#ifdef __APPLE__
// MoltenVK compiles shaders with Metal fast math by default, which assumes no inf/NaN. The
// recompiled shaders rely on IEEE results (the radar's clamp(rsqrt(0)) * 0 = 0 became NaN: only
// the map's edges were drawn). Set before any Vulkan instance exists; an explicit setting wins.
const int g_mvk_precise_math = setenv("MVK_CONFIG_FAST_MATH_ENABLED", "0", 0);
// New pipelines arrive in bursts of hundreds when an area or cutscene loads; Metal compiles them
// with more threads this way (fewer frames shown from the hold, see gtav_native_hold_lost_frames).
const int g_mvk_concurrent_compile = setenv("MVK_CONFIG_SHOULD_MAXIMIZE_CONCURRENT_COMPILATION", "1", 0);
#endif

#if defined(__APPLE__) || defined(__ANDROID__)
// Render passes declare their colour attachments as input attachments: the backend's in-pass
// resolves read them by framebuffer fetch (FetchResolve). Before any Plume resource exists.
// GTAV_NATIVE_FETCH_RESOLVE=0 turns them off (resolves copy in passes of their own); on Android
// they are opt-in (=1) until checked on Adreno.
const bool g_plume_input_attachments = (plume::g_colorInputAttachments = [] {
  const char* e = std::getenv("GTAV_NATIVE_FETCH_RESOLVE");
  // iPhone: they strobed the whole screen white (A15 / MoltenVK); off as on Android.
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
  return e && std::string(e) != "0";
#else
  return !e || std::string(e) != "0";
#endif
}());
#endif

// Frames queued for the render thread before Submit blocks the guest (like a full GPU ring). No
// frame is ever dropped: the game renders some textures once (static shadow-map caches, ...) and
// reuses them for many frames, so a dropped frame lost them for good.
constexpr size_t kMaxQueuedFrames = 2;
// Two frames in flight + one being presented. Android lets an app hold only
// (images - minImageCount + 1) images before presenting (minImageCount is 3 on Adreno), so it needs
// more images or vkAcquireNextImageKHR blocks forever with frames still in flight.
#ifdef __ANDROID__
constexpr uint32_t kSwapchainBuffers = 5;
#else
constexpr uint32_t kSwapchainBuffers = 3;
#endif
// Android swap chains offer RGBA8 (not BGRA8) on most GPUs (Adreno, Mali). The Mali blob used
// here also fails to create a graphics pipeline rendering into B8G8R8A8_UNORM, so use RGBA8
// everywhere; the Wayland compositor advertises both.
constexpr plume::RenderFormat kSwapchainFormat = plume::RenderFormat::R8G8B8A8_UNORM;

// Stable wrapper around the currently active raw command list. The backend receives this pointer
// once per frame; async segment pairs can switch its target between the main list and the extra
// list without changing any pointer the backend holds. Always pass the raw list (target()) to
// RenderCommandQueue::executeCommandLists: Plume static_casts it to VulkanCommandList.
class ActiveCommandList final : public plume::RenderCommandList {
 public:
  void setTarget(plume::RenderCommandList* target) { target_ = target; }
  plume::RenderCommandList* target() const { return target_; }
  void begin() override { target_->begin(); }
  void end() override { target_->end(); }
  void barriers(plume::RenderBarrierStages stages, const plume::RenderBufferBarrier* bufferBarriers,
                uint32_t bufferBarriersCount, const plume::RenderTextureBarrier* textureBarriers,
                uint32_t textureBarriersCount) override {
    target_->barriers(stages, bufferBarriers, bufferBarriersCount, textureBarriers, textureBarriersCount);
  }
  void dispatch(uint32_t x, uint32_t y, uint32_t z) override { target_->dispatch(x, y, z); }
  void traceRays(uint32_t width, uint32_t height, uint32_t depth, plume::RenderBufferReference shaderBindingTable,
                 const plume::RenderShaderBindingGroupsInfo& groups) override {
    target_->traceRays(width, height, depth, shaderBindingTable, groups);
  }
  void drawInstanced(uint32_t vertexCountPerInstance, uint32_t instanceCount, uint32_t startVertexLocation,
                     uint32_t startInstanceLocation) override {
    target_->drawInstanced(vertexCountPerInstance, instanceCount, startVertexLocation, startInstanceLocation);
  }
  void drawIndexedInstanced(uint32_t indexCountPerInstance, uint32_t instanceCount, uint32_t startIndexLocation,
                            int32_t baseVertexLocation, uint32_t startInstanceLocation) override {
    target_->drawIndexedInstanced(indexCountPerInstance, instanceCount, startIndexLocation, baseVertexLocation,
                                  startInstanceLocation);
  }
  void setPipeline(const plume::RenderPipeline* pipeline) override { target_->setPipeline(pipeline); }
  void setComputePipelineLayout(const plume::RenderPipelineLayout* layout) override {
    target_->setComputePipelineLayout(layout);
  }
  void setComputePushConstants(uint32_t rangeIndex, const void* data, uint32_t offset, uint32_t size) override {
    target_->setComputePushConstants(rangeIndex, data, offset, size);
  }
  void setComputeDescriptorSet(plume::RenderDescriptorSet* set, uint32_t setIndex) override {
    target_->setComputeDescriptorSet(set, setIndex);
  }
  void setGraphicsPipelineLayout(const plume::RenderPipelineLayout* layout) override {
    target_->setGraphicsPipelineLayout(layout);
  }
  void setGraphicsPushConstants(uint32_t rangeIndex, const void* data, uint32_t offset, uint32_t size) override {
    target_->setGraphicsPushConstants(rangeIndex, data, offset, size);
  }
  void setGraphicsDescriptorSet(plume::RenderDescriptorSet* set, uint32_t setIndex) override {
    target_->setGraphicsDescriptorSet(set, setIndex);
  }
  void setGraphicsDescriptorSetDynamic(plume::RenderDescriptorSet* set, uint32_t setIndex,
                                       const uint32_t* dynamicOffsets, uint32_t dynamicOffsetCount) override {
    target_->setGraphicsDescriptorSetDynamic(set, setIndex, dynamicOffsets, dynamicOffsetCount);
  }
  void setGraphicsRootDescriptor(plume::RenderBufferReference bufferReference, uint32_t rootDescriptorIndex) override {
    target_->setGraphicsRootDescriptor(bufferReference, rootDescriptorIndex);
  }
  void setRaytracingPipelineLayout(const plume::RenderPipelineLayout* layout) override {
    target_->setRaytracingPipelineLayout(layout);
  }
  void setRaytracingPushConstants(uint32_t rangeIndex, const void* data, uint32_t offset, uint32_t size) override {
    target_->setRaytracingPushConstants(rangeIndex, data, offset, size);
  }
  void setRaytracingDescriptorSet(plume::RenderDescriptorSet* set, uint32_t setIndex) override {
    target_->setRaytracingDescriptorSet(set, setIndex);
  }
  void setIndexBuffer(const plume::RenderIndexBufferView* view) override { target_->setIndexBuffer(view); }
  void setVertexBuffers(uint32_t startSlot, const plume::RenderVertexBufferView* views, uint32_t viewCount,
                        const plume::RenderInputSlot* inputSlots) override {
    target_->setVertexBuffers(startSlot, views, viewCount, inputSlots);
  }
  void setViewports(const plume::RenderViewport* viewports, uint32_t count) override {
    target_->setViewports(viewports, count);
  }
  void setScissors(const plume::RenderRect* scissorRects, uint32_t count) override {
    target_->setScissors(scissorRects, count);
  }
  void setFramebuffer(const plume::RenderFramebuffer* framebuffer) override {
    target_->setFramebuffer(framebuffer);
  }
  void setDepthBias(float depthBias, float depthBiasClamp, float slopeScaledDepthBias) override {
    target_->setDepthBias(depthBias, depthBiasClamp, slopeScaledDepthBias);
  }
  void clearColor(uint32_t attachmentIndex, plume::RenderColor colorValue, const plume::RenderRect* clearRects,
                  uint32_t clearRectsCount) override {
    target_->clearColor(attachmentIndex, colorValue, clearRects, clearRectsCount);
  }
  void clearDepthStencil(bool clearDepth, bool clearStencil, float depthValue, uint32_t stencilValue,
                         const plume::RenderRect* clearRects, uint32_t clearRectsCount) override {
    target_->clearDepthStencil(clearDepth, clearStencil, depthValue, stencilValue, clearRects, clearRectsCount);
  }
  void copyBufferRegion(plume::RenderBufferReference dstBuffer, plume::RenderBufferReference srcBuffer,
                        uint64_t size) override {
    target_->copyBufferRegion(dstBuffer, srcBuffer, size);
  }
  void copyTextureRegion(const plume::RenderTextureCopyLocation& dstLocation,
                         const plume::RenderTextureCopyLocation& srcLocation, uint32_t dstX, uint32_t dstY,
                         uint32_t dstZ, const plume::RenderBox* srcBox) override {
    target_->copyTextureRegion(dstLocation, srcLocation, dstX, dstY, dstZ, srcBox);
  }
  void copyBuffer(const plume::RenderBuffer* dstBuffer, const plume::RenderBuffer* srcBuffer) override {
    target_->copyBuffer(dstBuffer, srcBuffer);
  }
  void copyTexture(const plume::RenderTexture* dstTexture, const plume::RenderTexture* srcTexture) override {
    target_->copyTexture(dstTexture, srcTexture);
  }
  void resolveTexture(const plume::RenderTexture* dstTexture, const plume::RenderTexture* srcTexture) override {
    target_->resolveTexture(dstTexture, srcTexture);
  }
  void resolveTextureRegion(const plume::RenderTexture* dstTexture, uint32_t dstX, uint32_t dstY,
                            const plume::RenderTexture* srcTexture, const plume::RenderRect* srcRect,
                            plume::RenderResolveMode resolveMode) override {
    target_->resolveTextureRegion(dstTexture, dstX, dstY, srcTexture, srcRect, resolveMode);
  }
  void buildBottomLevelAS(const plume::RenderAccelerationStructure* dstAS, plume::RenderBufferReference scratchBuffer,
                          const plume::RenderBottomLevelASBuildInfo& info) override {
    target_->buildBottomLevelAS(dstAS, scratchBuffer, info);
  }
  void buildTopLevelAS(const plume::RenderAccelerationStructure* dstAS, plume::RenderBufferReference scratchBuffer,
                       plume::RenderBufferReference instancesBuffer, const plume::RenderTopLevelASBuildInfo& info) override {
    target_->buildTopLevelAS(dstAS, scratchBuffer, instancesBuffer, info);
  }
  void discardTexture(const plume::RenderTexture* texture) override { target_->discardTexture(texture); }
  void resetQueryPool(const plume::RenderQueryPool* queryPool, uint32_t first, uint32_t count) override {
    target_->resetQueryPool(queryPool, first, count);
  }
  void writeTimestamp(const plume::RenderQueryPool* queryPool, uint32_t queryIndex) override {
    target_->writeTimestamp(queryPool, queryIndex);
  }
  void beginOcclusionQuery(const plume::RenderQueryPool* queryPool, uint32_t queryIndex) override {
    target_->beginOcclusionQuery(queryPool, queryIndex);
  }
  void endOcclusionQuery(const plume::RenderQueryPool* queryPool, uint32_t queryIndex) override {
    target_->endOcclusionQuery(queryPool, queryIndex);
  }
  void setFragmentShadingRate(uint32_t width, uint32_t height) override {
    target_->setFragmentShadingRate(width, height);
  }

 private:
  plume::RenderCommandList* target_ = nullptr;
};

class Renderer {
 public:
  // The command processor only fakes the GPU (--gtav_native=on): it finishes a frame long before
  // this renderer replays it, and the fences after its swap tell the game that frame's memory is
  // free, so the game streams new textures and vertex data over memory a queued frame still has
  // to read (wrong textures flashing, spiky meshes). The guest's swaps are queued in order; the
  // command processor's swap N waits until the renderer has recorded guest swap N.
  void NoteGuestSwap(uint64_t frame_index) {
    std::lock_guard lock(swap_mutex_);
    guest_swaps_.push_back(frame_index);
    last_noted_ = frame_index;
    if (guest_swaps_.size() > 64) guest_swaps_.pop_front();
  }

  void WaitForGuestSwap() {
    FenceFlush();  // the swap is where the real GPU would have caught up at the latest
    uint64_t index;
    {
      std::lock_guard lock(swap_mutex_);
      if (guest_swaps_.empty()) return;
      index = guest_swaps_.front();
      guest_swaps_.pop_front();
    }
    // Before the renderer is ready (device and swap chain creation take about a second on a cold
    // start) there is nothing to wait for: holding the guest for the 1 s bound let it start two
    // frames ahead, and when the renderer could not catch up that turned into 1 fps for the whole
    // run. Submit()'s kMaxQueuedFrames already bounds how far the guest can run.
    if (!ready_.load(std::memory_order_acquire)) return;
    auto start = std::chrono::steady_clock::now();
    bool waited = false, timed_out = false;
    {
      std::unique_lock lock(recorded_mutex_);
      if (recorded_through_ <= index) {
        waited = true;
        // Bounded: a renderer that stopped must not stall the guest's GPU for good.
        timed_out = !recorded_cv_.wait_for(lock, std::chrono::milliseconds(1000),
                                           [&] { return recorded_through_ > index; });
      }
    }
    auto& st = swap_wait_stats_;
    st.swaps++;
    if (waited) {
      st.waits++;
      double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
      st.ms_sum += ms;
      st.ms_max = std::max(st.ms_max, ms);
    }
    if (timed_out) {
      st.timeouts++;
      size_t queued;
      {
        std::lock_guard lock(mutex_);
        queued = queue_.size();
      }
      static uint32_t logged = 0;
      if (logged++ < 20)
        REXLOG_INFO("[native] swap wait timed out: waiting for guest frame {}, recorded through {}, last noted {}, "
                    "{} queued, renderer state {} on frame {}",
                    index, recorded_through_, last_noted_.load(), queued, render_state_.load(), render_frame_.load());
    }
    if (st.swaps == 600) {
      REXLOG_INFO("[native] command processor waited for the renderer at {} of 600 swaps (avg {:.2f} max {:.2f} ms, "
                  "{} timeouts), guest frame {}",
                  st.waits, st.waits ? st.ms_sum / st.waits : 0.0, st.ms_max, st.timeouts, index);
      st = {};
    }
  }

  void Submit(FramePacket&& packet) {
    if (!started_.exchange(true)) thread_ = std::thread([this] { ThreadMain(); });
    {
      std::unique_lock lock(mutex_);
      space_cv_.wait(lock, [this] { return queue_.size() < kMaxQueuedFrames || failed_; });
      if (failed_) {  // no renderer: nothing will drain the queue
        dropped_++;
        Recycle(std::move(packet));
        return;
      }
      queue_.push_back(std::move(packet));
    }
    cv_.notify_one();
  }

  FramePacket TakeSpare() {
    std::lock_guard lock(mutex_);
    if (spare_.empty()) return FramePacket{};
    FramePacket p = std::move(spare_.back());
    spare_.pop_back();
    return p;
  }

 private:
  void Recycle(FramePacket&& p) {  // caller holds mutex_
    if (spare_.size() >= kMaxQueuedFrames + 2) return;
    p.Clear();
    spare_.push_back(std::move(p));
  }

#ifdef _WIN32
  static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    // F9 (dump the next frame to logs/native_dump) and F10 (screenshot to logs/shots) are polled
    // by the window thread's timer, so they work from the SDK's window too (shadow mode).
    // Settings menu: Esc toggles it; mouse and navigation keys while it is open (menu.h).
    switch (msg) {
      case WM_MOUSEMOVE: menu::OnMouseMove(float(short(LOWORD(lp))), float(short(HIWORD(lp)))); break;
      case WM_LBUTTONDOWN: case WM_LBUTTONUP: menu::OnMouseButton(0, msg == WM_LBUTTONDOWN); break;
      case WM_RBUTTONDOWN: case WM_RBUTTONUP: menu::OnMouseButton(1, msg == WM_RBUTTONDOWN); break;
      case WM_MOUSEWHEEL: menu::OnMouseWheel(float(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA); break;
      case WM_KEYDOWN:
      case WM_KEYUP: {
        bool down = msg == WM_KEYDOWN;
        if (wp == VK_ESCAPE && down && !(lp & (1 << 30))) menu::OnEscape();
        if (wp == VK_UP) menu::OnKey(menu::Key::kUp, down);
        if (wp == VK_DOWN) menu::OnKey(menu::Key::kDown, down);
        if (wp == VK_LEFT) menu::OnKey(menu::Key::kLeft, down);
        if (wp == VK_RIGHT) menu::OnKey(menu::Key::kRight, down);
        if (wp == VK_RETURN) menu::OnKey(menu::Key::kEnter, down);
        if (wp == VK_SPACE) menu::OnKey(menu::Key::kSpace, down);
        if (wp == VK_TAB) menu::OnKey(menu::Key::kTab, down);
        break;
      }
    }
    if (msg == WM_CLOSE) {  // the native window is the game window: closing it quits
      REXLOG_INFO("[native] window closed, exiting");
      ExitProcess(0);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
  }

  // The SDK's windows (SDL class "SDL_app") belong to this process; hide every visible one
  // except ours. Repeated from the message thread because the SDK may show its window late.
  void HideSdkWindows() {
    struct Ctx { HWND self; } ctx{window_};
    EnumWindows(
        [](HWND hwnd, LPARAM lp) -> BOOL {
          auto* c = reinterpret_cast<Ctx*>(lp);
          DWORD pid = 0;
          GetWindowThreadProcessId(hwnd, &pid);
          if (pid != GetCurrentProcessId() || hwnd == c->self || !IsWindowVisible(hwnd)) return TRUE;
          wchar_t cls[64];
          // Async: ShowWindow on another thread's window waits for that thread (the SDK's main
          // thread, busy for seconds during a cold boot), and this thread must keep servicing the
          // native window while the renderer creates its swap chain.
          if (GetClassNameW(hwnd, cls, 64) && std::wstring(cls).rfind(L"SDL", 0) == 0)
            ShowWindowAsync(hwnd, SW_HIDE);
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
  }

  // Window + message pump on their own thread (a Win32 window is serviced by its creating thread).
  bool CreateNativeWindow() {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    window_thread_ = std::thread([&, this] {
      const bool on = REXCVAR_GET(gtav_native) == "on";
      WNDCLASSEXW wc{sizeof(wc)};
      wc.lpfnWndProc = WndProc;
      wc.hInstance = GetModuleHandleW(nullptr);
      wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
      wc.lpszClassName = L"GtavNative";
      RegisterClassExW(&wc);
      RECT rc{0, 0, 1280, 720};
      AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
      HWND hwnd = CreateWindowExW(0, wc.lpszClassName, on ? L"GTA V" : L"GTA V - native renderer (shadow)",
                                  WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left,
                                  rc.bottom - rc.top, nullptr, nullptr, wc.hInstance, nullptr);
      {
        std::lock_guard lock(m);
        window_ = hwnd;
        done = true;
        cv.notify_one();  // under the lock: the waiter's cv/mutex die once it returns
      }
      if (!hwnd) return;
      const bool hidden = REXCVAR_GET(gtav_native_hidden);
      if (!hidden) {
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
      }
      if (on || hidden) HideSdkWindows();
      SetTimer(hwnd, 1, 500, nullptr);  // hide the SDK window again if it reappears ("on")
      SetTimer(hwnd, 2, 50, nullptr);   // F9/F10 while either game window has focus
      MSG msg;
      bool f8_down = false, f9_down = false, f10_down = false, f11_down = false;
      while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_TIMER && msg.hwnd == hwnd) {
          if (msg.wParam == 1) {
            if (on || hidden) HideSdkWindows();
          } else {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            bool ours = pid == GetCurrentProcessId();
            bool f9 = ours && (GetAsyncKeyState(VK_F9) & 0x8000), f10 = ours && (GetAsyncKeyState(VK_F10) & 0x8000);
            bool f11 = ours && (GetAsyncKeyState(VK_F11) & 0x8000), f8 = ours && (GetAsyncKeyState(VK_F8) & 0x8000);
            if (f8 && !f8_down) key_replay_ = true;
            if (f9 && !f9_down) key_dump_ = true;
            if (f10 && !f10_down) key_shot_ = true;
            if (f11 && !f11_down) CycleDiagMode();
            f8_down = f8, f9_down = f9, f10_down = f10, f11_down = f11;
          }
          continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
      }
    });
    window_thread_.detach();
    std::unique_lock lock(m);
    cv.wait(lock, [&] { return done; });
    if (!window_) REXLOG_ERROR("[native] CreateWindowEx failed: {}", GetLastError());
    return window_ != nullptr;
  }
#endif

#ifndef _WIN32
  // Settings menu input (menu.h queues it while the menu is open): the native window's mouse and
  // the navigation keys.
  // Mouse (and touch-made mouse) events are in window points; the menu is laid out in swap chain
  // pixels (iPhone: 2.9 pixels a point).
  static float PixelDensity(SDL_WindowID id) {
#if defined(__APPLE__) && TARGET_OS_IPHONE
    if (SDL_Window* w = SDL_GetWindowFromID(id)) return SDL_GetWindowPixelDensity(w);
#else
    (void)id;
#endif
    return 1.0f;
  }

  static void MenuInput(const SDL_Event* e) {
    switch (e->type) {
      // Controller: RB + Back (View) opens or closes the menu (in either order); while it is
      // open the D-pad moves, A activates and B closes.
      case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
      case SDL_EVENT_GAMEPAD_BUTTON_UP: {
        static bool rb = false, back = false;
        const bool down = e->type == SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        const auto button = SDL_GamepadButton(e->gbutton.button);
        if (button == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER || button == SDL_GAMEPAD_BUTTON_BACK) {
          bool& held = button == SDL_GAMEPAD_BUTTON_BACK ? back : rb;
          if (down && !held && (button == SDL_GAMEPAD_BUTTON_BACK ? rb : back)) menu::OnEscape();
          held = down;
          break;
        }
        if (!menu::IsOpen()) break;
        if (button == SDL_GAMEPAD_BUTTON_EAST) {
          if (down) menu::OnEscape();
          break;
        }
        menu::Key key;
        switch (button) {
          case SDL_GAMEPAD_BUTTON_DPAD_UP: key = menu::Key::kUp; break;
          case SDL_GAMEPAD_BUTTON_DPAD_DOWN: key = menu::Key::kDown; break;
          case SDL_GAMEPAD_BUTTON_DPAD_LEFT: key = menu::Key::kLeft; break;
          case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: key = menu::Key::kRight; break;
          case SDL_GAMEPAD_BUTTON_SOUTH: key = menu::Key::kSpace; break;
          default: return;
        }
        menu::OnKey(key, down);
        break;
      }
      case SDL_EVENT_MOUSE_MOTION: {
        const float k = PixelDensity(e->motion.windowID);
        menu::OnMouseMove(e->motion.x * k, e->motion.y * k);
        break;
      }
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
      case SDL_EVENT_MOUSE_BUTTON_UP: {
        // A tap arrives as button down / up with no motion before it: move the pointer there first.
        const float k = PixelDensity(e->button.windowID);
        menu::OnMouseMove(e->button.x * k, e->button.y * k);
        int b = e->button.button == SDL_BUTTON_LEFT ? 0 : e->button.button == SDL_BUTTON_RIGHT ? 1 : 2;
        menu::OnMouseButton(b, e->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
        break;
      }
      case SDL_EVENT_MOUSE_WHEEL: menu::OnMouseWheel(e->wheel.y); break;
      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_KEY_UP: {
        bool down = e->type == SDL_EVENT_KEY_DOWN;
        switch (e->key.scancode) {
          case SDL_SCANCODE_UP: menu::OnKey(menu::Key::kUp, down); break;
          case SDL_SCANCODE_DOWN: menu::OnKey(menu::Key::kDown, down); break;
          case SDL_SCANCODE_LEFT: menu::OnKey(menu::Key::kLeft, down); break;
          case SDL_SCANCODE_RIGHT: menu::OnKey(menu::Key::kRight, down); break;
          case SDL_SCANCODE_RETURN: menu::OnKey(menu::Key::kEnter, down); break;
          case SDL_SCANCODE_SPACE: menu::OnKey(menu::Key::kSpace, down); break;
          case SDL_SCANCODE_TAB: menu::OnKey(menu::Key::kTab, down); break;
          default: break;
        }
        break;
      }
      default: break;
    }
  }
#endif

  bool Init() {
#ifdef __ANDROID__
    // Plume reports its Vulkan failures on stderr, which Android discards.
    std::freopen((ExeDir() / "logs" / "stderr.txt").string().c_str(), "w", stderr);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
#endif
#ifdef _WIN32
    if (!CreateNativeWindow()) return false;
#else
    SDL_RunOnMainThread(
        [](void* self) {
          auto* r = static_cast<Renderer*>(self);
          // --gtav_native=on: the emulated GPU presents nothing; the native renderer reuses that
          // window as the game window.
          bool on = REXCVAR_GET(gtav_native) == "on";
#ifdef __ANDROID__
          // Android has one window (SDLActivity's surface): reuse the SDK's if it made one.
          {
            int count = 0;
            if (SDL_Window** windows = SDL_GetWindows(&count)) {
              if (count > 0) r->window_ = windows[0];
              SDL_free(windows);
            }
          }
          if (!r->window_) {
            r->window_ = SDL_CreateWindow("GTA V", 0, 0, SDL_WINDOW_VULKAN | SDL_WINDOW_FULLSCREEN);
          }
          if (r->window_) {
            SDL_ShowWindow(r->window_);
            r->render_window_ = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
                SDL_GetWindowProperties(r->window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
          }
#elif defined(__APPLE__) && TARGET_OS_IPHONE
          // iOS has one window (fullscreen): draw into the SDK's own, with a Metal view of our own
          // on top of whatever the SDK attached to it.
          {
            int count = 0;
            if (SDL_Window** windows = SDL_GetWindows(&count)) {
              if (count > 0) {
                r->window_ = windows[0];
                SDL_ShowWindow(r->window_);
              }
              SDL_free(windows);
            }
          }
#else
          // Own window: SDL creates the wl_surface for a Vulkan window up front; reusing the SDK's
          // window gives plume no surface to present to.
          if (!r->window_) {
            r->window_ = SDL_CreateWindow(on ? "GTA V" : "GTA V - native renderer (shadow)", 640, 480,
                                          SDL_WINDOW_VULKAN |
                                              (REXCVAR_GET(gtav_native_hidden) ? SDL_WINDOW_HIDDEN : 0));
          }
          if (r->window_) {
            // --gtav_native_hidden: keep the window unmapped. The blob WSI loses the device on the
            // first visible present; hiding it lets the renderer record/submit frames (and write
            // the front resolve back) without any window on screen.
            if (!REXCVAR_GET(gtav_native_hidden)) {
              SDL_ShowWindow(r->window_);
              SDL_RaiseWindow(r->window_);
            }
            // Let SDL process the compositor's xdg_surface.configure (the window is otherwise never
            // mapped, even though the WSI layer commits buffers to its surface).
            for (int i = 0; i < 100; i++) {
              SDL_PumpEvents();
              SDL_Delay(10);
            }
            int ww = 0, wh = 0;
            SDL_GetWindowSize(r->window_, &ww, &wh);
            REXLOG_INFO("[native] window: {}x{} flags={:#x} sdl_driver={}", ww, wh, SDL_GetWindowFlags(r->window_),
                        SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
          } else {
            REXLOG_ERROR("[native] SDL_CreateWindow failed: {}", SDL_GetError());
          }
#endif
#ifdef __APPLE__
          // Plume's Vulkan backend (MoltenVK) on macOS takes the NSWindow and a CAMetalLayer.
          if (r->window_) {
            r->metal_view_ = SDL_Metal_CreateView(r->window_);
#if TARGET_OS_IPHONE
            r->render_window_.window = SDL_GetPointerProperty(SDL_GetWindowProperties(r->window_),
                                                              SDL_PROP_WINDOW_UIKIT_WINDOW_POINTER, nullptr);
#else
            r->render_window_.window = SDL_GetPointerProperty(SDL_GetWindowProperties(r->window_),
                                                              SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
#endif
            r->render_window_.view = r->metal_view_ ? SDL_Metal_GetLayer(r->metal_view_) : nullptr;
          }
#endif
          // F9 (dump the next frame) and F10 (screenshot; marks audio captures) from any of the
          // process's windows, like the Win32 timer poll. The watch runs where the SDK pumps events.
#if defined(__APPLE__) && TARGET_OS_IPHONE
          // Runs on the main thread inside the app delegate's callbacks: entering the background
          // returns only once the renderer stopped submitting (or after 1 s).
          SDL_AddEventWatch(
              [](void*, SDL_Event* e) {
                if (e->type == SDL_EVENT_WILL_ENTER_BACKGROUND) {
                  ios_drained_ = false;
                  ios_background_.store(true, std::memory_order_release);
                  for (int i = 0; i < 100 && !ios_drained_.load(std::memory_order_acquire); i++)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                } else if (e->type == SDL_EVENT_DID_ENTER_FOREGROUND) {
                  ios_background_.store(false, std::memory_order_release);
                }
                return true;
              },
              nullptr);
#endif
          SDL_AddEventWatch(
              [](void*, SDL_Event* e) {
                if (e->type == SDL_EVENT_KEY_DOWN && !e->key.repeat) {
                  if (e->key.scancode == SDL_SCANCODE_F8) key_replay_ = true;
                  if (e->key.scancode == SDL_SCANCODE_F9 || e->key.scancode == SDL_SCANCODE_N) key_dump_ = true;
                  // M as well: no fn key needed on Mac laptops, and no pad button uses it (mnk_mode).
                  if (e->key.scancode == SDL_SCANCODE_F10 || e->key.scancode == SDL_SCANCODE_M) key_shot_ = true;
                  if (e->key.scancode == SDL_SCANCODE_F11) CycleDiagMode();
                  // Android's Back button arrives as AC_BACK: it opens the settings menu too.
                  if (e->key.scancode == SDL_SCANCODE_ESCAPE || e->key.scancode == SDL_SCANCODE_AC_BACK) menu::OnEscape();
                }
                MenuInput(e);
                return true;
              },
              nullptr);
        },
        this, true);
    if (!window_) {
      REXLOG_ERROR("[native] SDL_CreateWindow failed: {}", SDL_GetError());
      return false;
    }
#endif
    interface_ = plume::CreateVulkanInterface();
    if (!interface_) {
      REXLOG_ERROR("[native] Plume Vulkan interface creation failed");
      return false;
    }
    std::string preferred;
    for (const auto& name : interface_->getDeviceNames()) {
      REXLOG_INFO("[native] Vulkan device: {}", name);
      if (preferred.empty() && name.find(REXCVAR_GET(gtav_native_device)) != std::string::npos)
        preferred = name;
    }
    LoadPipelineCache();
    if (const char* size = std::getenv("GTAV_NATIVE_SHOT_SIZE")) {
      const int s = std::atoi(size);
      if (s >= 16 && s <= 2048) shot_w_ = shot_h_ = uint32_t(s);
    }
    preferred_device_ = std::move(preferred);
    return CreateDeviceObjects();
  }

  // Every GPU object: the device, queues, swap chain, per-frame lists/fences and the backend. Both
  // Init() and RecreateDevice() (a lost Mali job) go through here, so a re-created device gets the
  // same setup as the first one.
  bool CreateDeviceObjects() {
    device_ = interface_->createDevice(preferred_device_);
    if (!device_) {
      REXLOG_ERROR("[native] Plume device creation failed");
      return false;
    }
    REXLOG_INFO("[native] using {}", device_->getDescription().name);
    {
      const auto& caps = device_->getCapabilities();
      REXLOG_INFO("[native] device caps: geometry shader {}, descriptor indexing {}, scalar layout {}, "
                  "buffer device address {}, present wait {}",
                  caps.geometryShader, caps.descriptorIndexing, caps.scalarBlockLayout,
                  caps.bufferDeviceAddress, caps.presentWait);
    }
    queue_cmd_ = device_->createCommandQueue(plume::RenderCommandListType::DIRECT);
    // The blob Wayland present blocks for about a second while the window is covered, and plume
    // holds the queue's mutex across vkQueuePresentKHR: on the submission queue that stalled every
    // frame's fence (Retire() waited ~1 s, the guest fell to 1 fps). The device offers two queues
    // in the graphics family; present on the second one, so its mutex is independent.
    present_queue_ = device_->createCommandQueue(plume::RenderCommandListType::DIRECT);
    // Give the compositor time to deliver the dma-buf format feedback for the new window before the
    // WSI layer needs it: an empty feedback list fails the first swapchain creation.
    SDL_Delay(500);
    // Init steps are logged: a cold first boot after a rebuild sometimes never got past here.
    REXLOG_INFO("[native] init: queue created, creating the swap chain");
    swapchain_ = present_queue_->createSwapChain(
        plume::RenderSwapChainDesc(
#if defined(__APPLE__) || defined(__ANDROID__)
            render_window_,
#else
            window_,
#endif
            kSwapchainFormat, kSwapchainBuffers));
    if (!swapchain_) {
      // Under memory pressure the WSI layer can fail to pick a surface format
      // ("No compatible surface formats were found", VK_ERROR_INITIALIZATION_FAILED) and Plume
      // returns a null swap chain. Dereferencing it crashed the render thread. Keep going: the
      // offscreen capture path needs no swap chain, and a windowed run retries on the next resize.
      REXLOG_ERROR("[native] init: swap chain creation failed (surface/formats unavailable)");
    }
    menu::LoadSettings();
    vsync_ = REXCVAR_GET(gtav_native_vsync);
    if (swapchain_) {
      swapchain_->setVsyncEnabled(vsync_);
      REXLOG_INFO("[native] init: swap chain created, resizing");
      swapchain_->resize();
      REXLOG_INFO("[native] init: swap chain {}x{}", swapchain_->getWidth(), swapchain_->getHeight());
    }
    for (uint32_t i = 0; i < Backend::kFramesInFlight; i++) {
      lists_[i] = queue_cmd_->createCommandList();
      present_lists_[i] = queue_cmd_->createCommandList();
      fences_[i] = device_->createCommandFence();
      acquires_[i] = device_->createCommandSemaphore();
      gpu_times_[i] = device_->createQueryPool(2);
      async_state_[i] = AsyncPairState{};
      async_state_[i].extra_list = queue_cmd_->createCommandList();
      async_state_[i].extra_fence = device_->createCommandFence();
    }
    ParseAsyncConfig();
    if (async_pair_enabled_)
      REXLOG_INFO("[gr52] async_pair=1 mask=0x{:X} start={} end={} trace={}", async_mask_, async_start_frame_,
                  async_end_frame_, async_trace_);
    CreateFramebuffers();
    REXLOG_INFO("[native] init: framebuffers created, backend init");
    backend_ok_ = backend_.Init(device_.get());
    backend_.SetAsyncWaitCallback([this](const char* reason) { AsyncWaitForPrevious(reason); });
    const bool boundary = std::getenv("GTAV_GR52_RESOLVE_BOUNDARY") != nullptr;
    boundary_mode_ = boundary;
    if (boundary || std::getenv("GTAV_FLUSH_NEW_FB")) {
      backend_.SetFlushCallback([this, boundary](plume::RenderCommandList* l, const Backend::SegmentInfo& seg) {
        const plume::RenderCommandList* expected =
            async_proxy_active_ ? static_cast<const plume::RenderCommandList*>(&active_list_) : lists_[slot_].get();
        if (boundary && l != expected) {
          REXLOG_ERROR("[gr52] resolve boundary requires direct recording");
          _exit(92);
        }
        if (flush_broken_) return;  // a segment already failed to finish: the device is suspect
        auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
        const auto t_flush_start = std::chrono::steady_clock::now();
        const double record_ms = segment_profile_ ? steady_ms(t_flush_start - segment_last_end_) : 0.0;
        plume::RenderCommandList* cur = async_proxy_active_ ? active_list_.target() : l;
        if (!cur) {
          REXLOG_ERROR("[gr52] flush callback with no active command list");
          _exit(92);
        }
        if (async_proxy_active_ && async_state_[slot_].recording_extra) {
          // Finish the async pair at the next resolve boundary: extra_list holds the segment that
          // was recorded while the previous GPU segment was running. Wait for the previous fence
          // (remaining wait), submit/wait extra_list synchronously, then switch back to main_list.
          AsyncFinishPair(seg, record_ms);
          segment_last_end_ = std::chrono::steady_clock::now();
          return;
        }
        if (async_proxy_active_ && async_pair_enabled_ && boundary && !inline_segment_submit_ && seg.id < 64 &&
            ((async_mask_ >> seg.id) & 1ull) && seg.guest >= async_start_frame_ && seg.guest <= async_end_frame_) {
          if (cur != lists_[slot_].get()) {
            static uint32_t list_skip_logs = 0;
            if (list_skip_logs++ < 8)
              REXLOG_WARN("[gr52-async] skip boundary {} guest={}: active list is not main", seg.id, seg.guest);
          } else if (!AsyncBoundarySignature(seg.id, seg)) {
            static uint32_t sig_skip_logs = 0;
            if (sig_skip_logs++ < 8)
              REXLOG_INFO("[gr52-async] skip boundary {} guest={}: signature mismatch src={} dst={} {}x{} draws={}",
                          seg.id, seg.guest, (seg.src_name && *seg.src_name) ? seg.src_name : "?",
                          (seg.dst_name && *seg.dst_name) ? seg.dst_name : "?", seg.width, seg.height, seg.draws);
          } else {
            AsyncStartPair(cur, seg, record_ms);
            segment_last_end_ = std::chrono::steady_clock::now();
            return;
          }
        }
        std::shared_ptr<SegmentTiming> timing;
        if (segment_profile_ && !inline_segment_submit_) {
          timing = std::make_shared<SegmentTiming>();
          timing->push_ns.store(NowNs(), std::memory_order_release);
        }
        cur->end();
        const plume::RenderCommandList* lists = cur;
        auto* fence = fences_[slot_].get();
        double inline_queue_ms = 0, inline_submit_ms = 0;
        if (inline_segment_submit_) {
          // Preserve the order of previously queued queue_cmd_ submissions: wait for the Submitter
          // worker to finish its jobs, then submit this segment directly on the render thread.
          const auto o0 = std::chrono::steady_clock::now();
          submitter_.Drain();
          inline_queue_ms = steady_ms(std::chrono::steady_clock::now() - o0);
          const plume::RenderCommandList* l2 = cur;
          const auto s0 = std::chrono::steady_clock::now();
          queue_cmd_->executeCommandLists(&l2, 1, nullptr, 0, nullptr, 0, fence);
          inline_submit_ms = steady_ms(std::chrono::steady_clock::now() - s0);
        } else {
          submitter_.Push([this, lists, fence, timing] {
            if (timing) timing->start_ns.store(NowNs(), std::memory_order_release);
            const plume::RenderCommandList* l = lists;
            queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, nullptr, 0, fence);
            if (timing) timing->end_ns.store(NowNs(), std::memory_order_release);
          });
        }
        // A Mali job that hit a GPU fault never signals its fence; waiting forever turned the
        // renderer into a zombie (swap waits timing out, the guest running ahead, then a crash).
        // Wait bounded, log and stop flushing this frame instead.
        const uint64_t timeout_s = boundary ? 15 : 2;
        const auto wait_start = std::chrono::steady_clock::now();
        const auto start = gr52_timing_ ? wait_start : std::chrono::steady_clock::time_point{};
        const bool done = queue_cmd_->waitForCommandFenceTimeout(fence, timeout_s * 1000000000ull);
        const auto wait_end = std::chrono::steady_clock::now();
        if (gr52_timing_) {
          gr52_wait_ms_ += steady_ms(wait_end - start);
          ++gr52_segments_;
        }
        if (done) {
          double queue_ms = inline_queue_ms, submit_ms = inline_submit_ms;
          if (segment_profile_ && !inline_segment_submit_ && timing) {
            const uint64_t push_ns = timing->push_ns.load(std::memory_order_acquire);
            const uint64_t start_ns = timing->start_ns.load(std::memory_order_acquire);
            const uint64_t end_ns = timing->end_ns.load(std::memory_order_acquire);
            queue_ms = start_ns > push_ns ? double(start_ns - push_ns) / 1e6 : 0.0;
            submit_ms = end_ns > start_ns ? double(end_ns - start_ns) / 1e6 : 0.0;
          }
          if (segment_profile_) {
            const double wait_ms = steady_ms(wait_end - wait_start);
            REXLOG_INFO("[gr52-segment] guest={} id={} draws={} src={} dst={} size={}x{} queue_ms={:.2f} "
                        "submit_ms={:.2f} wait_ms={:.2f} record_ms={:.2f} mode={}",
                        seg.guest, seg.id, seg.draws, (seg.src_name && *seg.src_name) ? seg.src_name : "?",
                        (seg.dst_name && *seg.dst_name) ? seg.dst_name : "?", seg.width, seg.height, queue_ms,
                        submit_ms, wait_ms, record_ms, inline_segment_submit_ ? "inline" : "async");
            frame_segments_++;
            frame_wait_ms_ += wait_ms;
            frame_queue_ms_ += queue_ms;
            frame_submit_ms_ += submit_ms;
            frame_record_ms_ += record_ms;
          }
          queue_cmd_->resetCommandFence(fence);
        }
        if (!done) {
          REXLOG_ERROR("[native] flush segment unfinished after {} s, device_lost={} last draw: {}",
                       timeout_s, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
          flush_broken_ = true;
          // GTAV_FLUSH_EXIT=1: stop right at the first faulted submit. The blob livelocks afterwards
          // (jobs keep faulting, the guest waits on a frame the renderer never finishes) and the
          // board sometimes hangs hard; exiting keeps the diagnosis and the console usable.
          if (boundary || std::getenv("GTAV_FLUSH_EXIT") != nullptr) {
            REXLOG_ERROR("[native] flush fault: exiting to keep the device alive");
            _exit(90);
          }
          return;
        }
        cur->begin();
        segment_last_end_ = std::chrono::steady_clock::now();
      });
    }
    if (segment_profile_ || inline_segment_submit_)
      REXLOG_INFO("[gr52] segment_profile={} inline_segment_submit={}",
                  segment_profile_, inline_segment_submit_);
    REXLOG_INFO("[native] init: done");
    if (!backend_ok_) REXLOG_ERROR("[native] backend init failed; showing clear color only");
    StartWatchdog();
    return true;
  }

  // VK_ERROR_DEVICE_LOST (a Mali job fault) cannot be recovered in place: the blob segfaults inside
  // vkQueueSubmit on the next submission and can hang the board. Drop every object of the lost
  // device and build a fresh one, so the guest keeps running and rendering resumes next frame.
  bool RecreateDevice(const char* why, bool abandon = false) {
    if (recreating_) return false;
    recreating_ = true;
    REXLOG_WARN("[native] device lost ({}): re-creating the Vulkan device{}", why,
                abandon ? " (a worker is stuck: leaking the old objects)" : "");
    // Destroy calls (vkDestroyTexture/Buffer/Pipeline) block on a lost Mali device just like
    // submits do — every re-creation that tried to free the old objects hung in the driver. Quarantine
    // instead: leak the old device and its objects (the OS reclaims them at exit) and build a fresh
    // one. Two leaked devices are the most a 1 GB board can hold, so stop after that.
    static uint32_t leaked = 0;
    if (++leaked > 2) {
      REXLOG_ERROR("[native] third device loss: not enough memory to quarantine another device; stopping");
      _exit(94);
    }
    abandon = true;
    if (!submitter_.DrainTimeout(3000) || !presenter_.DrainTimeout(3000)) abandon = true;
    for (uint32_t i = 0; i < Backend::kFramesInFlight; i++) in_flight_[i] = false;
    backend_ok_ = false;
    list_ = nullptr;
    swap_target_ = nullptr;
    swap_image_ = 0;
    async_proxy_active_ = false;
    active_list_.setTarget(nullptr);
    if (abandon) {
      if (deferred_) deferred_.release();  // ~DeferredCommandList joins its (stuck) replay thread
      backend_.Detach();
      for (auto& fb : framebuffers_) fb.release();
      framebuffers_.clear();
      for (auto& sem : release_) sem.release();
      release_.clear();
      for (auto& l : lists_) l.release();
      for (auto& l : present_lists_) l.release();
      for (auto& f : fences_) f.release();
      for (auto& s : acquires_) s.release();
      for (auto& q : gpu_times_) q.release();
      for (auto& a : async_state_) {
        a.extra_list.release();
        a.extra_fence.release();
        a.pending = false;
        a.recording_extra = false;
        a.pair_start_timing.reset();
      }
      swapchain_.release();
      present_queue_.release();
      queue_cmd_.release();
      (void)device_.release();
    } else {
      backend_.Shutdown();  // textures, buffers, pipelines, descriptors of the old device
      deferred_.reset();
      framebuffers_.clear();
      release_.clear();
      for (uint32_t i = 0; i < Backend::kFramesInFlight; i++) {
        lists_[i].reset();
        present_lists_[i].reset();
        fences_[i].reset();
        acquires_[i].reset();
        gpu_times_[i].reset();
        gpu_timed_[i] = false;
        async_state_[i].extra_list.reset();
        async_state_[i].extra_fence.reset();
        async_state_[i].pending = false;
        async_state_[i].recording_extra = false;
        async_state_[i].pair_start_timing.reset();
      }
      swapchain_.reset();
      present_queue_.reset();
      queue_cmd_.reset();
      device_.reset();
    }
    if (abandon) {
      flick_tex_.release();
      flick_fb_.release();
      for (auto& rb : flick_rb_) rb.release();
      readback_.release();
      shot_tex_.release();
      shot_fb_.release();
    } else {
      flick_tex_.reset();
      flick_fb_.reset();
      for (auto& rb : flick_rb_) rb.reset();
      readback_.reset();
      shot_tex_.reset();
      shot_fb_.reset();
    }
    const bool ok = CreateDeviceObjects();
    recreating_ = false;
    if (!ok) {
      REXLOG_ERROR("[native] device re-creation failed; stopping instead of submitting into a dead driver");
      _exit(92);
    }
    REXLOG_WARN("[native] device re-created, continuing with guest frame {}", render_frame_.load());
    return true;
  }

#ifdef __ANDROID__
  // Android destroys the window's surface whenever the game leaves the screen (another app, the
  // lock screen, a system dialog) and makes a new ANativeWindow on return: the swap chain then
  // fails with VK_ERROR_SURFACE_LOST_KHR (creating framebuffers from it crashed in the driver).
  // Nothing is presented until SDL reports a window again; then the swap chain (and its VkSurface)
  // is rebuilt on it. Frames recorded meanwhile are skipped like a minimized window's.
  bool SurfaceReady() {
    auto* now = static_cast<ANativeWindow*>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(window_), SDL_PROP_WINDOW_ANDROID_WINDOW_POINTER, nullptr));
    if (!surface_lost_ && now == render_window_) return true;
    if (!surface_lost_) REXLOG_INFO("[native] window surface changed: rebuilding the swap chain");
    surface_lost_ = true;
    if (!now) {
      surface_gone_ = true;
      return false;
    }
    auto t = std::chrono::steady_clock::now();
    if (surface_gone_) {
      surface_gone_ = false;
      surface_back_ = t;
      REXLOG_INFO("[native] window surface back");
    }
    if (now == render_window_ && t - surface_retry_ < std::chrono::seconds(1)) return false;
    surface_retry_ = t;
    surface_attempts_++;
    RetireAll();  // also drains the submit thread (it presents on the old swap chain)
    const double retire_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
    framebuffers_.clear();
    {
      std::lock_guard lock(present_mutex_);
      swapchain_.reset();  // destroys the old VkSurface before one is made on the window again
      render_window_ = now;
      swapchain_ = present_queue_->createSwapChain(plume::RenderSwapChainDesc(render_window_, kSwapchainFormat,
                                                                              kSwapchainBuffers));
      swapchain_->setVsyncEnabled(vsync_);
    }
    if (!swapchain_->resize()) {  // retried in a second
      REXLOG_INFO("[native] swap chain rebuild attempt {} failed (retire {:.0f} ms)", surface_attempts_, retire_ms);
      return false;
    }
    CreateFramebuffers();
    surface_lost_ = false;
    REXLOG_INFO("[native] swap chain rebuilt: {}x{} (attempt {}, retire {:.0f} ms, {:.0f} ms since the surface came back)",
                swapchain_->getWidth(), swapchain_->getHeight(), surface_attempts_, retire_ms,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - surface_back_).count());
    surface_attempts_ = 0;
    return true;
  }
  bool surface_lost_ = false, surface_gone_ = false;
  uint32_t surface_attempts_ = 0;
  std::chrono::steady_clock::time_point surface_retry_{}, surface_back_{};
#endif

  void CreateFramebuffers() {
    framebuffers_.clear();
    if (!swapchain_) return;  // creation failed (surface/formats unavailable): nothing to attach
    if (swapchain_->isEmpty()) return;  // no images (surface lost or zero size)
    for (uint32_t i = 0; i < swapchain_->getTextureCount(); i++) {
      const plume::RenderTexture* color = swapchain_->getTexture(i);
      plume::RenderFramebufferDesc desc;
      desc.colorAttachments = &color;
      desc.colorAttachmentsCount = 1;
      framebuffers_.push_back(device_->createFramebuffer(desc));
    }
    while (release_.size() < swapchain_->getTextureCount())
      release_.push_back(device_->createCommandSemaphore());
  }

  // Vulkan pipeline cache, persisted next to the exe so pipelines compiled once load in about a
  // millisecond on later runs. Saved periodically (the game exits without unwinding).
  std::filesystem::path PipelineCachePath() { return ExeDir() / "shader_cache" / "vk_pipelines.bin"; }

  void LoadPipelineCache() {
    std::vector<uint8_t> data;
    if (FILE* f = std::fopen(PipelineCachePath().string().c_str(), "rb")) {
      std::fseek(f, 0, SEEK_END);
      data.resize(size_t(std::max(0L, std::ftell(f))));
      std::fseek(f, 0, SEEK_SET);
      if (std::fread(data.data(), 1, data.size(), f) != data.size()) data.clear();
      std::fclose(f);
    }
    REXLOG_INFO("[native] pipeline cache: {} KB loaded", data.size() / 1024);
    plume::SetVulkanPipelineCacheData(std::move(data));
  }

  void MaybeSavePipelineCache(uint32_t new_pipelines) {
    pipelines_since_save_ += new_pipelines;
    auto now = std::chrono::steady_clock::now();
    if (!pipelines_since_save_ || now - last_cache_save_ < std::chrono::seconds(20)) return;
    last_cache_save_ = now;
    pipelines_since_save_ = 0;
    auto get_start = std::chrono::steady_clock::now();
    std::vector<uint8_t> data = plume::GetVulkanPipelineCacheData(device_.get());
    double get_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - get_start).count();
    if (data.empty()) return;
    // The file is written by a background thread: ~33 MB on the busy E: disk took ~2 s, a freeze
    // every 20 s while the renderer (and so the guest, through the swap wait) waited for it.
    if (cache_writing_.exchange(true)) return;  // the previous save is still being written
    std::thread([this, data = std::move(data), get_ms] {
      auto start = std::chrono::steady_clock::now();
      std::error_code ec;
      std::filesystem::create_directories(PipelineCachePath().parent_path(), ec);
      auto tmp = PipelineCachePath();
      tmp += ".tmp";
      if (FILE* f = std::fopen(tmp.string().c_str(), "wb")) {
        bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
        std::fclose(f);
        if (ok) std::filesystem::rename(tmp, PipelineCachePath(), ec);
      }
      REXLOG_INFO("[native] pipeline cache saved: {} KB (get {:.0f} ms, write {:.0f} ms)", data.size() / 1024, get_ms,
                  std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
      cache_writing_ = false;
    }).detach();
  }
  std::atomic<bool> cache_writing_{false};

  // Waits for the slot's previous frame and recycles what it left behind.
  void Retire(uint32_t slot) {
    if (!in_flight_[slot]) return;
    // Bounded, but generous: the world transition legitimately takes 20-40 s per frame on this
    // board (shader compilation), so a short timeout would destroy a healthy device. Only the
    // driver's own DEVICE_LOST latch is trusted as a loss; a slow-but-signalling frame just logs.
    if (!queue_cmd_->waitForCommandFenceTimeout(fences_[slot].get(), 120000000000ull)) {
      in_flight_[slot] = false;
      if (queue_cmd_->isDeviceLost()) {
        REXLOG_ERROR("[native] frame fence lost with DEVICE_LOST; last draw: {}", Backend::LastDrawInfo());
        device_lost_requested_.store(true, std::memory_order_release);
      } else {
        // An unsignalled fence after 120 s is a hung job, not a slow frame (the world transition
        // peaks at 20-40 s): continuing reused a fence that never signals and left the renderer
        // stuck on frame 0 until a reboot. Replace the device at the next Present instead.
        REXLOG_ERROR("[native] frame fence still unsignalled after 120 s: forcing device re-creation; last draw: {}",
                     Backend::LastDrawInfo());
        device_lost_requested_.store(true, std::memory_order_release);
      }
      return;
    }
    // The bounded wait does not reset the fence (the unbounded one does); a submit that re-signals
    // a signaled fence is an error the blob turns into DEVICE_LOST, so reset it here.
    queue_cmd_->resetCommandFence(fences_[slot].get());
    in_flight_[slot] = false;
    if (gpu_times_[slot] && gpu_timed_[slot]) {
      // GPU time of the slot's frame (first to last command of its main list) and the GPU idle
      // gap since the previous frame ended.
      gpu_times_[slot]->queryResults();
      const uint64_t* t = gpu_times_[slot]->getResults();
      if (t[1] > t[0] && t[1] - t[0] < 1000000000ull) {
        timing_.gpu_frame_sum += (t[1] - t[0]) / 1e6;
        if (last_gpu_end_ && t[0] > last_gpu_end_ && t[0] - last_gpu_end_ < 1000000000ull)
          timing_.gpu_gap_sum += (t[0] - last_gpu_end_) / 1e6;
        timing_.gpu_frames++;
        last_gpu_end_ = t[1];
        if (ab_slot_phase_[slot] >= 0) ab_[ab_slot_phase_[slot]].gpu += (t[1] - t[0]) / 1e6, ab_[ab_slot_phase_[slot]].gpu_n++;
      }
    }
    if (backend_ok_) backend_.FrameComplete(slot);
    FlickerAnalyze(slot);
  }

  // --gtav_native_flicker_catch: every presented frame is copied to a per-slot readback buffer;
  // once its fence passed, a 160x90 luminance grid is compared with the frames before and after.
  // Frame n-1 is a one-frame glitch where it differs strongly from both neighbours while n-2 and n
  // agree (a triangle or plane that exists for one frame; camera motion does not revert). Frames
  // n-2, n-1 and n go to logs/flicker as PPM.
  void FlickerCapture(uint32_t slot, uint64_t index, uint32_t front_descriptor, uint32_t w, uint32_t h) {
    if (!flick_tex_) {
      flick_tex_ = device_->createTexture(
          plume::RenderTextureDesc::ColorTarget(kShotW, kShotH, plume::RenderFormat::R8G8B8A8_UNORM));
      const plume::RenderTexture* color = flick_tex_.get();
      plume::RenderFramebufferDesc fb;
      fb.colorAttachments = &color;
      fb.colorAttachmentsCount = 1;
      flick_fb_ = device_->createFramebuffer(fb);
      for (auto& rb : flick_rb_)
        rb = device_->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(kShotW) * kShotH * 4));
    }
    list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(flick_tex_.get(), plume::RenderTextureLayout::COLOR_WRITE));
    list_->setFramebuffer(flick_fb_.get());
    list_->setViewports(plume::RenderViewport(0, 0, float(kShotW), float(kShotH)));
    list_->setScissors(plume::RenderRect(0, 0, int32_t(kShotW), int32_t(kShotH)));
    backend_.Blit(list_, front_descriptor, plume::RenderFormat::R8G8B8A8_UNORM);
    list_->barriers(plume::RenderBarrierStage::COPY,
                    plume::RenderTextureBarrier(flick_tex_.get(), plume::RenderTextureLayout::COPY_SOURCE));
    list_->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(
                                 flick_rb_[slot].get(), plume::RenderFormat::R8G8B8A8_UNORM, kShotW, kShotH, 1, kShotW),
                             plume::RenderTextureCopyLocation::Subresource(flick_tex_.get()));
    list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(swap_target_, plume::RenderTextureLayout::COLOR_WRITE));
    list_->setFramebuffer(framebuffers_[swap_image_].get());
    list_->setViewports(plume::RenderViewport(0, 0, float(w), float(h)));
    list_->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
    flick_index_[slot] = index;
    flick_pending_[slot] = true;
  }

  void FlickerAnalyze(uint32_t slot) {
    if (!flick_pending_[slot]) return;
    flick_pending_[slot] = false;
    constexpr uint32_t kGw = 160, kGh = 90, kStep = kShotW / kGw;
    const uint8_t* px = static_cast<const uint8_t*>(flick_rb_[slot]->map());
    std::vector<uint8_t> grid(kGw * kGh), rgb(size_t(kShotW) * kShotH * 3);
    for (uint32_t y = 0; y < kGh; y++)
      for (uint32_t x = 0; x < kGw; x++) {
        const uint8_t* p = px + 4 * ((y * kStep + kStep / 2) * kShotW + x * kStep + kStep / 2);
        grid[y * kGw + x] = uint8_t((p[0] * 3 + p[1] * 6 + p[2]) / 10);
      }
    for (uint32_t i = 0; i < kShotW * kShotH; i++) std::memcpy(&rgb[3 * i], px + 4 * i, 3);
    flick_rb_[slot]->unmap();
    uint64_t index = flick_index_[slot];
    // History of the last two frames (grid + image), consecutive guest frames only.
    if (REXCVAR_GET(gtav_native_flicker_catch) && flick_hist_n_ == 2 && index == flick_hist_index_[1] + 1 && flick_hist_index_[1] == flick_hist_index_[0] + 1) {
      const auto &g0 = flick_hist_grid_[0], &g1 = flick_hist_grid_[1];
      // Odd points: frame n-1 differs strongly from both neighbours, which agree. GTA's dither
      // and fades scatter single odd points every frame; a glitch fills whole 4x4-point (32 px)
      // blocks. At least 6 blocks at least half odd.
      constexpr uint32_t kBw = kGw / 4, kBh = (kGh + 3) / 4;
      uint32_t block_odd[kBw * kBh] = {};
      for (uint32_t y = 0; y < kGh; y++)
        for (uint32_t x = 0; x < kGw; x++) {
          uint32_t i = y * kGw + x;
          int a = g0[i], b = g1[i], c = grid[i];
          if (std::abs(b - a) > 40 && std::abs(b - c) > 40 && std::abs(a - c) < 16) block_odd[(y / 4) * kBw + x / 4]++;
        }
      uint32_t odd = 0, x0 = kGw, y0 = kGh, x1 = 0, y1 = 0;
      for (uint32_t by = 0; by < kBh; by++)
        for (uint32_t bx = 0; bx < kBw; bx++)
          if (block_odd[by * kBw + bx] >= 8) {
            odd++;
            x0 = std::min(x0, bx * 4), y0 = std::min(y0, by * 4), x1 = std::max(x1, bx * 4 + 3), y1 = std::max(y1, by * 4 + 3);
          }
      if (odd >= 6) {
        flick_count_++;
        const bool save = odd >= uint32_t(std::max(1, REXCVAR_GET(gtav_native_flicker_min_blocks))) && flick_saved_ < 40;
        if (save) flick_saved_++;
        REXLOG_INFO("[native] flicker #{}: guest frame {} differs from both neighbours in {} of {} 32-px "
                    "blocks (box {},{}-{},{} of 160x90){}",
                    flick_count_, flick_hist_index_[1], odd, kBw * kBh, x0, y0, x1, y1,
                    save ? "; frames saved to logs/flicker" : "");
        if (save) {
          std::error_code ec;
          std::string dir = LogPath("flicker");
          std::filesystem::create_directories(dir, ec);
          auto write = [&](const std::vector<uint8_t>& img, uint64_t at, const char* tag) {
            if (FILE* f = std::fopen(fmt::format("{}/flicker_{:06}_{}.ppm", dir, at, tag).c_str(), "wb")) {
              std::fprintf(f, "P6\n%u %u\n255\n", kShotW, kShotH);
              std::fwrite(img.data(), 1, img.size(), f);
              std::fclose(f);
            }
          };
          write(flick_hist_rgb_[0], flick_hist_index_[0], "a_before");
          write(flick_hist_rgb_[1], flick_hist_index_[1], "b_glitch");
          write(rgb, index, "c_after");
          auto notes = [&](const std::vector<Backend::DrawNote>& list, uint64_t at, const char* tag) {
            std::ofstream out(fmt::format("{}/flicker_{:06}_{}.txt", dir, at, tag));
            uint32_t k = 0;
            for (const auto& n : list)
              out << fmt::format("{:4} vs {:016X} ps {:016X} rt {:08X} ds {:08X} vb {:08X}+{:X}/{} ib {:08X} "
                                 "start {} count {} prim {} bv {} tex {:08X} {:08X} {:08X} {:08X}{}{}{}{}\n",
                                 k++, n.vs, n.ps, n.rt0, n.depth, n.vb, n.vb_size, n.stride, n.ib, n.start, n.count,
                                 n.prim, n.base_vertex, n.tex[0], n.tex[1], n.tex[2], n.tex[3],
                                 n.copied ? " COPY" : "", n.rewritten ? " REWRITTEN" : "", n.skipped ? " SKIPPED" : "",
                                 n.uploads ? fmt::format(" UPLOADS {}", n.uploads) : "")
                  << fmt::format("     vsc {:.6g}\n", fmt::join(n.vsc, " "));
          };
          notes(flick_hist_notes_[0], flick_hist_index_[0], "a_before");
          notes(flick_hist_notes_[1], flick_hist_index_[1], "b_glitch");
          notes(flick_notes_[slot], index, "c_after");
        }
      }
    }
    if (REXCVAR_GET(gtav_native_replay)) {
      if (replay_.size() >= kReplayFrames) replay_.pop_front();
      replay_.push_back({index, rgb, flick_stats_[slot]});
    }
    if (flick_hist_n_ < 2) flick_hist_n_++;
    else {
      std::swap(flick_hist_grid_[0], flick_hist_grid_[1]);
      std::swap(flick_hist_rgb_[0], flick_hist_rgb_[1]);
      std::swap(flick_hist_notes_[0], flick_hist_notes_[1]);
      flick_hist_index_[0] = flick_hist_index_[1];
    }
    flick_hist_grid_[flick_hist_n_ - 1] = std::move(grid);
    flick_hist_rgb_[flick_hist_n_ - 1] = std::move(rgb);
    flick_hist_index_[flick_hist_n_ - 1] = index;
    flick_hist_notes_[flick_hist_n_ - 1] = std::move(flick_notes_[slot]);
  }

  // F8 (--gtav_native_replay): the last kReplayFrames presented frames, written on a worker
  // thread to logs/replay/<frame>/ as PPM with each frame's counters in frames.txt.
  void WriteReplay(uint64_t now) {
    if (!REXCVAR_GET(gtav_native_replay)) {
      REXLOG_INFO("[native] F8: replay is off (--gtav_native_replay=true)");
      return;
    }
    std::string dir = fmt::format("{}/{:06}", LogPath("replay"), now);
    REXLOG_INFO("[native] F8: writing the last {} frames to {}", replay_.size(), dir);
    std::thread([frames = std::move(replay_), dir] {
      std::error_code ec;
      std::filesystem::create_directories(dir, ec);
      std::ofstream list(dir + "/frames.txt");
      for (const auto& r : frames) {
        list << fmt::format("frame_{:06}.ppm: {}\n", r.index, r.stats);
        if (FILE* f = std::fopen(fmt::format("{}/frame_{:06}.ppm", dir, r.index).c_str(), "wb")) {
          std::fprintf(f, "P6\n%u %u\n255\n", kShotW, kShotH);
          std::fwrite(r.rgb.data(), 1, r.rgb.size(), f);
          std::fclose(f);
        }
      }
    }).detach();
    replay_.clear();
  }

  // Queue submissions and presents on a thread of their own: MoltenVK encodes the whole Metal
  // command buffer inside vkQueueSubmit (~3.5 ms per 1,000 draws on the M1), which then overlaps
  // the recording of the next frame instead of following it. Jobs run in order; the swap chain's
  // acquire (render thread) and present (here) are serialized by present_mutex_.
  class Submitter {
   public:
    void Push(std::function<void()> job) {
      std::lock_guard lock(mutex_);
      if (!started_) {
        started_ = true;
        std::thread([this] { Run(); }).detach();
      }
      jobs_.push_back(std::move(job));
      cv_.notify_all();
    }
    void Drain() {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [this] { return jobs_.empty() && !busy_; });
    }
    // Bounded: a worker stuck inside a lost driver call must not block device re-creation forever.
    bool DrainTimeout(uint32_t ms) {
      std::unique_lock lock(mutex_);
      return cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return jobs_.empty() && !busy_; });
    }

    std::atomic<uint64_t> busy_us{0};  // time spent in jobs (MoltenVK encode + present), for the stats line

   private:
    void Run() {
      PinToBigCores();
#if defined(__APPLE__)
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);  // keep it on the performance cores
#endif
      for (;;) {
        std::function<void()> job;
        {
          std::unique_lock lock(mutex_);
          cv_.wait(lock, [this] { return !jobs_.empty(); });
          job = std::move(jobs_.front());
          jobs_.pop_front();
          busy_ = true;
        }
        auto t0 = std::chrono::steady_clock::now();
        job();
        busy_us += uint64_t(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count());
        {
          std::lock_guard lock(mutex_);
          busy_ = false;
        }
        cv_.notify_all();
      }
    }
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool started_ = false, busy_ = false;
  } submitter_;

  // Presents run on a thread of their own: with the window covered, the blob Wayland WSI blocks
  // vkQueuePresentKHR for about a second. On the submit thread that blocked every later frame's
  // fence too (the render thread then waited ~1 s in Retire()), so the whole game ran at 1 fps.
  // The GPU work and its fence are submitted first and do not depend on the present returning.
  class Presenter {
   public:
    void Push(std::function<void()> job) {
      std::lock_guard lock(mutex_);
      if (!started_) {
        started_ = true;
        std::thread([this] { Run(); }).detach();
      }
      jobs_.push_back(std::move(job));
      cv_.notify_all();
    }
    void Drain() {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [this] { return jobs_.empty() && !busy_; });
    }
    // Bounded: a worker stuck inside a lost driver call must not block device re-creation forever.
    bool DrainTimeout(uint32_t ms) {
      std::unique_lock lock(mutex_);
      return cv_.wait_for(lock, std::chrono::milliseconds(ms), [this] { return jobs_.empty() && !busy_; });
    }

   private:
    void Run() {
      for (;;) {
        std::function<void()> job;
        {
          std::unique_lock lock(mutex_);
          cv_.wait(lock, [this] { return !jobs_.empty(); });
          job = std::move(jobs_.front());
          jobs_.pop_front();
          busy_ = true;
        }
        job();
        {
          std::lock_guard lock(mutex_);
          busy_ = false;
        }
        cv_.notify_all();
      }
    }
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> jobs_;
    bool started_ = false, busy_ = false;
  } presenter_;

  // A present that has been running for this long is stuck on the compositor (the window is
  // covered): skip acquiring and presenting until it returns, but keep recording and submitting
  // the frames so the guest and the GPU fences are not paced by the WSI.
  static uint64_t NowNs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
  }

  // ---- EXP2: async segment pair (GTAV_GR52_ASYNC_PAIR) --------------------------------------
  void ParseAsyncConfig() {
    if (async_config_parsed_) return;
    async_config_parsed_ = true;
    auto env_u64 = [](const char* name, uint64_t def) -> uint64_t {
      const char* e = std::getenv(name);
      if (!e || !*e) return def;
      char* end = nullptr;
      const unsigned long long v = std::strtoull(e, &end, 0);
      return end == e ? def : uint64_t(v);
    };
    async_pair_enabled_ = std::getenv("GTAV_GR52_ASYNC_PAIR") != nullptr;
    const char* m = std::getenv("GTAV_GR52_ASYNC_MASK");
    async_mask_ = (m && *m) ? env_u64("GTAV_GR52_ASYNC_MASK", 0) : (async_pair_enabled_ ? (1ull << 16) : 0ull);
    async_start_frame_ = env_u64("GTAV_GR52_ASYNC_START_FRAME", 1750);
    async_end_frame_ = env_u64("GTAV_GR52_ASYNC_END_FRAME", 1950);
    async_trace_ = std::getenv("GTAV_GR52_ASYNC_TRACE") != nullptr;
  }

  bool AsyncBoundarySignature(uint32_t id, const Backend::SegmentInfo& seg) const {
    auto match = [&](const char* s, const char* d, uint32_t w, uint32_t h) {
      return seg.src_name && seg.dst_name && std::strcmp(seg.src_name, s) == 0 &&
             std::strcmp(seg.dst_name, d) == 0 && seg.width == w && seg.height == h;
    };
    switch (id) {
      case 0:
      case 2:
      case 4: return match("R8G8B8A8_UNORM", "R8G8B8A8_UNORM", 128, 128);
      case 6:
      case 8: return match("R8G8B8A8_UNORM", "R8G8B8A8_UNORM", 512, 256);
      case 11: return match("R16G16_SNORM", "R16_FLOAT", 256, 256);
      case 12:
      case 14: return match("R16G16_SNORM", "R16_FLOAT", 128, 128);
      case 15: return match("R8G8B8A8_UNORM", "R8_UNORM", 320, 180);
      case 16:
      case 18: return match("R16G16B16A16_FLOAT", "R16G16B16A16_UNORM", 640, 360);
      case 21: return match("R16G16B16A16_FLOAT", "R16G16B16A16_FLOAT", 320, 180);
      default: return false;
    }
  }

  // Called from the backend before mutating a descriptor heap that an in-flight async segment may
  // read. Wait for the main-list extra fence; continuing to record into extra_list is still fine.
  void AsyncWaitForPrevious(const char* reason) {
    auto& st = async_state_[slot_];
    if (!st.pending) return;
    auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    const auto t0 = std::chrono::steady_clock::now();
    const uint64_t timeout_ns = (boundary_mode_ ? 15ull : 2ull) * 1000000000ull;
    const bool done = queue_cmd_->waitForCommandFenceTimeout(st.extra_fence.get(), timeout_ns);
    const double waited = steady_ms(std::chrono::steady_clock::now() - t0);
    if (done) queue_cmd_->resetCommandFence(st.extra_fence.get());
    st.pending = false;
    st.pair_forced_waits++;
    st.pair_forced_wait_ms += waited;
    st.pair_hazard = reason ? reason : "unknown";
    async_budget_.forced_waits++;
    if (reason && std::strstr(reason, "descriptor")) async_budget_.descriptor_hazards++;
    else if (reason && std::strstr(reason, "buffer")) async_budget_.buffer_hazards++;
    else if (reason && std::strstr(reason, "readback")) async_budget_.readback_hazards++;
    if (!done) {
      REXLOG_ERROR("[gr52-async] hazard wait ({}) fence unfinished after {:.1f} ms, device_lost={} last draw: {}",
                   reason ? reason : "?", waited, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
      flush_broken_ = true;
      device_lost_requested_.store(true, std::memory_order_release);
    }
  }

  void AsyncStartPair(plume::RenderCommandList* cur, const Backend::SegmentInfo& seg, double record_ms) {
    auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    auto& st = async_state_[slot_];
    st.pair_guest = seg.guest;
    st.pair_segment = seg.id;
    st.pair_draws = seg.draws;
    st.pair_w = seg.width;
    st.pair_h = seg.height;
    st.pair_src_name = seg.src_name ? seg.src_name : "";
    st.pair_dst_name = seg.dst_name ? seg.dst_name : "";
    st.pair_record_i_ms = record_ms;
    st.pair_switch_ms = 0;
    st.pair_forced_wait_ms = 0;
    st.pair_remaining_wait_ms = 0;
    st.pair_forced_waits = 0;
    st.pair_hazard = "none";
    std::shared_ptr<SegmentTiming> timing;
    if (segment_profile_) {
      timing = std::make_shared<SegmentTiming>();
      timing->push_ns.store(NowNs(), std::memory_order_release);
    }
    st.pair_start_timing = timing;
    cur->end();
    auto* extra_fence = st.extra_fence.get();
    const plume::RenderCommandList* raw = cur;
    submitter_.Push([this, raw, extra_fence, timing] {
      if (timing) timing->start_ns.store(NowNs(), std::memory_order_release);
      const plume::RenderCommandList* l = raw;
      queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, nullptr, 0, extra_fence);
      if (timing) timing->end_ns.store(NowNs(), std::memory_order_release);
    });
    st.pending = true;
    const auto t_sw = std::chrono::steady_clock::now();
    st.extra_list->begin();
    active_list_.setTarget(st.extra_list.get());
    st.pair_switch_ms += steady_ms(std::chrono::steady_clock::now() - t_sw);
    st.recording_extra = true;
    async_budget_.pairs++;
  }

  void AsyncFinishPair(const Backend::SegmentInfo& seg, double record_ms) {
    auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    auto& st = async_state_[slot_];
    st.extra_list->end();
    double remaining_wait = 0;
    const uint64_t timeout_ns = (boundary_mode_ ? 15ull : 2ull) * 1000000000ull;
    if (st.pending) {
      const auto w0 = std::chrono::steady_clock::now();
      const bool done = queue_cmd_->waitForCommandFenceTimeout(st.extra_fence.get(), timeout_ns);
      const auto w1 = std::chrono::steady_clock::now();
      remaining_wait = steady_ms(w1 - w0);
      if (gr52_timing_) {
        gr52_wait_ms_ += remaining_wait;
        ++gr52_segments_;
      }
      if (!done) {
        REXLOG_ERROR("[gr52-async] extra fence unfinished after {:.1f} ms, device_lost={} last draw: {}",
                     remaining_wait, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
        flush_broken_ = true;
        st.pending = false;
        if (boundary_mode_ || std::getenv("GTAV_FLUSH_EXIT") != nullptr) {
          REXLOG_ERROR("[native] flush fault: exiting to keep the device alive");
          _exit(90);
        }
        return;
      }
      queue_cmd_->resetCommandFence(st.extra_fence.get());
      st.pending = false;
    }
    st.pair_remaining_wait_ms = remaining_wait;
    std::shared_ptr<SegmentTiming> timing2;
    if (segment_profile_) {
      timing2 = std::make_shared<SegmentTiming>();
      timing2->push_ns.store(NowNs(), std::memory_order_release);
    }
    auto* nfence = fences_[slot_].get();
    const plume::RenderCommandList* raw_extra = st.extra_list.get();
    submitter_.Push([this, raw_extra, nfence, timing2] {
      if (timing2) timing2->start_ns.store(NowNs(), std::memory_order_release);
      const plume::RenderCommandList* l = raw_extra;
      queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, nullptr, 0, nfence);
      if (timing2) timing2->end_ns.store(NowNs(), std::memory_order_release);
    });
    const auto w2 = std::chrono::steady_clock::now();
    const bool done2 = queue_cmd_->waitForCommandFenceTimeout(nfence, timeout_ns);
    const auto w3 = std::chrono::steady_clock::now();
    const double wait_next = steady_ms(w3 - w2);
    if (gr52_timing_) {
      gr52_wait_ms_ += wait_next;
      ++gr52_segments_;
    }
    if (!done2) {
      REXLOG_ERROR("[gr52-async] extra-list fence unfinished after {:.1f} ms, device_lost={} last draw: {}",
                   wait_next, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
      flush_broken_ = true;
      st.pending = false;
      if (boundary_mode_ || std::getenv("GTAV_FLUSH_EXIT") != nullptr) {
        REXLOG_ERROR("[native] flush fault: exiting to keep the device alive");
        _exit(90);
      }
      return;
    }
    queue_cmd_->resetCommandFence(nfence);
    const auto sw0 = std::chrono::steady_clock::now();
    active_list_.setTarget(lists_[slot_].get());
    lists_[slot_]->begin();
    st.pair_switch_ms += steady_ms(std::chrono::steady_clock::now() - sw0);
    st.recording_extra = false;
    if (segment_profile_) {
      double qi = 0, si = 0, qi2 = 0, si2 = 0;
      if (st.pair_start_timing) {
        const uint64_t p = st.pair_start_timing->push_ns.load(std::memory_order_acquire);
        const uint64_t a = st.pair_start_timing->start_ns.load(std::memory_order_acquire);
        const uint64_t b = st.pair_start_timing->end_ns.load(std::memory_order_acquire);
        qi = a > p ? double(a - p) / 1e6 : 0.0;
        si = b > a ? double(b - a) / 1e6 : 0.0;
      }
      if (timing2) {
        const uint64_t p = timing2->push_ns.load(std::memory_order_acquire);
        const uint64_t a = timing2->start_ns.load(std::memory_order_acquire);
        const uint64_t b = timing2->end_ns.load(std::memory_order_acquire);
        qi2 = a > p ? double(a - p) / 1e6 : 0.0;
        si2 = b > a ? double(b - a) / 1e6 : 0.0;
      }
      REXLOG_INFO("[gr52-segment] guest={} id={} draws={} src={} dst={} size={}x{} queue_ms={:.2f} "
                  "submit_ms={:.2f} wait_ms={:.2f} record_ms={:.2f} mode=async-pair",
                  st.pair_guest, st.pair_segment, st.pair_draws, st.pair_src_name.c_str(),
                  st.pair_dst_name.c_str(), st.pair_w, st.pair_h, qi, si, remaining_wait, st.pair_record_i_ms);
      REXLOG_INFO("[gr52-segment] guest={} id={} draws={} src={} dst={} size={}x{} queue_ms={:.2f} "
                  "submit_ms={:.2f} wait_ms={:.2f} record_ms={:.2f} mode=async-pair-next",
                  seg.guest, seg.id, seg.draws, (seg.src_name && *seg.src_name) ? seg.src_name : "?",
                  (seg.dst_name && *seg.dst_name) ? seg.dst_name : "?", seg.width, seg.height, qi2, si2,
                  wait_next, record_ms);
      frame_segments_ += 2;
      frame_wait_ms_ += remaining_wait + wait_next;
      frame_queue_ms_ += qi + qi2;
      frame_submit_ms_ += si + si2;
      frame_record_ms_ += st.pair_record_i_ms + record_ms;
    }
    async_budget_.completed++;
    async_budget_.remaining_wait_ms += remaining_wait;
    async_budget_.switch_ms += st.pair_switch_ms;
    if (async_trace_) {
      REXLOG_INFO("[gr52-async] guest={} segment={} pair={}->{} record_next_ms={:.2f} remaining_wait_ms={:.2f} "
                  "forced_waits={} hazard={} switch_ms={:.2f} drain_ms=0.00",
                  st.pair_guest, st.pair_segment, st.pair_segment, st.pair_segment + 1, record_ms, remaining_wait,
                  st.pair_forced_waits, st.pair_hazard.c_str(), st.pair_switch_ms);
    }
    st.pair_start_timing.reset();
  }

  // Finish any pair still open when the frame ends / readback / cleanup needs a clean synchronous
  // boundary. Returns false after a fence timeout (device lost path).
  bool DrainAsyncSegment(const char* why) {
    auto& st = async_state_[slot_];
    if (!st.recording_extra && !st.pending) return true;
    auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    const auto all0 = std::chrono::steady_clock::now();
    const uint64_t timeout_ns = (boundary_mode_ ? 15ull : 2ull) * 1000000000ull;
    double waited = 0;
    if (st.recording_extra) st.extra_list->end();
    if (st.pending) {
      const auto w0 = std::chrono::steady_clock::now();
      const bool done = queue_cmd_->waitForCommandFenceTimeout(st.extra_fence.get(), timeout_ns);
      waited += steady_ms(std::chrono::steady_clock::now() - w0);
      if (!done) {
        REXLOG_ERROR("[gr52-async] drain ({}) extra fence unfinished after {:.1f} ms, device_lost={} last draw: {}",
                     why, waited, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
        flush_broken_ = true;
        device_lost_requested_.store(true, std::memory_order_release);
        st.pending = false;
        return false;
      }
      queue_cmd_->resetCommandFence(st.extra_fence.get());
      st.pending = false;
    }
    if (st.recording_extra) {
      auto* nfence = fences_[slot_].get();
      const plume::RenderCommandList* raw = st.extra_list.get();
      submitter_.Push([this, raw, nfence] {
        const plume::RenderCommandList* l = raw;
        queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, nullptr, 0, nfence);
      });
      const auto w0 = std::chrono::steady_clock::now();
      const bool done = queue_cmd_->waitForCommandFenceTimeout(nfence, timeout_ns);
      waited += steady_ms(std::chrono::steady_clock::now() - w0);
      if (!done) {
        REXLOG_ERROR("[gr52-async] drain ({}) extra-list fence unfinished after {:.1f} ms, device_lost={} last draw: {}",
                     why, waited, queue_cmd_->isDeviceLost(), Backend::LastDrawInfo());
        flush_broken_ = true;
        device_lost_requested_.store(true, std::memory_order_release);
        return false;
      }
      queue_cmd_->resetCommandFence(nfence);
      const auto sw0 = std::chrono::steady_clock::now();
      active_list_.setTarget(lists_[slot_].get());
      lists_[slot_]->begin();
      st.pair_switch_ms += steady_ms(std::chrono::steady_clock::now() - sw0);
      st.recording_extra = false;
      if (segment_profile_) {
        double qi = 0, si = 0;
        if (st.pair_start_timing) {
          const uint64_t p = st.pair_start_timing->push_ns.load(std::memory_order_acquire);
          const uint64_t a = st.pair_start_timing->start_ns.load(std::memory_order_acquire);
          const uint64_t b = st.pair_start_timing->end_ns.load(std::memory_order_acquire);
          qi = a > p ? double(a - p) / 1e6 : 0.0;
          si = b > a ? double(b - a) / 1e6 : 0.0;
        }
        REXLOG_INFO("[gr52-segment] guest={} id={} draws={} src={} dst={} size={}x{} queue_ms={:.2f} "
                    "submit_ms={:.2f} wait_ms={:.2f} record_ms={:.2f} mode=async-drain",
                    st.pair_guest, st.pair_segment, st.pair_draws, st.pair_src_name.c_str(),
                    st.pair_dst_name.c_str(), st.pair_w, st.pair_h, qi, si, waited, st.pair_record_i_ms);
        frame_segments_++;
        frame_wait_ms_ += waited;
        frame_queue_ms_ += qi;
        frame_submit_ms_ += si;
        frame_record_ms_ += st.pair_record_i_ms;
      }
      if (async_trace_) {
        REXLOG_INFO("[gr52-async] guest={} segment={} pair={}->? record_next_ms=0.00 remaining_wait_ms={:.2f} "
                    "forced_waits={} hazard={} switch_ms={:.2f} drain_ms={:.2f} reason={}",
                    st.pair_guest, st.pair_segment, st.pair_segment, waited, st.pair_forced_waits,
                    st.pair_hazard.c_str(), st.pair_switch_ms, steady_ms(std::chrono::steady_clock::now() - all0), why);
      }
      st.pair_start_timing.reset();
    }
    gr52_drain_wait_ms_ += waited;
    async_budget_.drain_ms += waited;
    return true;
  }

  bool PresentStuck() const {
    if (!present_in_flight_.load(std::memory_order_acquire)) return false;
    const uint64_t start = present_start_ns_.load(std::memory_order_acquire);
    const uint64_t now = NowNs();
    return start != 0 && now > start && now - start > 100000000ull;  // 100 ms
  }

  std::timed_mutex present_mutex_;  // try_lock_for: a blocked present must not stall the frame
  std::atomic<bool> present_in_flight_{false}, present_failed_{false};
  // A flush segment's fence failed to signal within the bounded wait: stop flushing (submitting
  // more segments) for the rest of the frame, and clear at the next Present.
  // Same render thread as Execute. Includes submitter wakeup and queued GPU work.
  bool gr52_timing_ = std::getenv("GTAV_GR52_TIMING") != nullptr;
  double gr52_wait_ms_ = 0;
  unsigned gr52_segments_ = 0;
  // GTAV_GR52_SEGMENT_PROFILE=1: per-segment queue/submit/wait/record timings (logged per segment
  // and summed per frame). GTAV_GR52_INLINE_SEGMENT_SUBMIT=1: submit intermediate flush segments
  // directly on the render thread (after draining the Submitter to keep queue order).
  bool segment_profile_ = std::getenv("GTAV_GR52_SEGMENT_PROFILE") != nullptr;
  bool inline_segment_submit_ = std::getenv("GTAV_GR52_INLINE_SEGMENT_SUBMIT") != nullptr;
  std::chrono::steady_clock::time_point segment_last_end_{};
  uint32_t frame_segments_ = 0;
  double frame_record_ms_ = 0, frame_wait_ms_ = 0, frame_queue_ms_ = 0, frame_submit_ms_ = 0;
  // EXP2 async pair state (GTAV_GR52_ASYNC_PAIR): one pair at a time, only on selected resolve
  // boundaries. extra_list is an independent Plume command list (own command pool); extra_fence
  // tracks the main list submitted at the start of a pair.
  struct SegmentTiming {
    std::atomic<uint64_t> push_ns{0}, start_ns{0}, end_ns{0};
  };
  struct AsyncPairState {
    std::unique_ptr<plume::RenderCommandList> extra_list;
    std::unique_ptr<plume::RenderCommandFence> extra_fence;
    bool pending = false;          // main list submitted with extra_fence, not waited yet
    bool recording_extra = false;  // proxy currently targets extra_list
    uint64_t pair_guest = 0;
    uint32_t pair_segment = 0, pair_draws = 0, pair_w = 0, pair_h = 0;
    std::string pair_src_name, pair_dst_name;
    double pair_record_i_ms = 0;
    double pair_switch_ms = 0;
    double pair_forced_wait_ms = 0;
    double pair_remaining_wait_ms = 0;
    uint32_t pair_forced_waits = 0;
    std::string pair_hazard = "none";
    std::shared_ptr<SegmentTiming> pair_start_timing;
  };
  AsyncPairState async_state_[Backend::kFramesInFlight];
  bool async_pair_enabled_ = false, async_trace_ = false, async_config_parsed_ = false;
  uint64_t async_mask_ = 0, async_start_frame_ = 1750, async_end_frame_ = 1950;
  struct AsyncBudgetStats {
    uint32_t pairs = 0, completed = 0, forced_waits = 0, descriptor_hazards = 0, buffer_hazards = 0,
             readback_hazards = 0;
    double remaining_wait_ms = 0, switch_ms = 0, drain_ms = 0;
  } async_budget_;
  uint32_t async_budget_frames_ = 0;
  ActiveCommandList active_list_;
  bool async_proxy_active_ = false;
  bool boundary_mode_ = false;
  double gr52_drain_wait_ms_ = 0;
  struct FrameBudget {
    unsigned frames = 0, segments = 0;
    double total = 0, gap = 0, retire = 0, setup = 0, draw = 0, resolve = 0;
    double fence = 0, other = 0, acquire = 0, tail = 0;
  } budget_;
  std::atomic<bool> flush_broken_{false};
  std::atomic<uint64_t> present_start_ns_{0}, present_retry_ns_{0};

  void RetireAll() {
    submitter_.Drain();
    presenter_.Drain();  // a covered window can make this wait for the WSI's present timeout
    for (uint32_t i = 0; i < Backend::kFramesInFlight; i++) Retire((slot_ + i) % Backend::kFramesInFlight);
  }

  // A window the compositor has fully covered (the Arch-R launcher stays fullscreen on top after
  // it starts the game, or the handheld's screen is off) gets no frame callbacks. The blob Wayland
  // WSI then blocks vkAcquireNextImageKHR/vkQueuePresentKHR for about a second per frame, and the
  // guest's bounded swap wait turns that into 1 fps. Skip the swap chain while the window is
  // invisible: the frame is still recorded and submitted, so its GPU work, fences and writebacks
  // complete; only the copy into the window waits for the window to be visible again.
  bool WindowOccluded() const {
#if defined(__linux__) && !defined(__ANDROID__)
    return window_ != nullptr && (SDL_GetWindowFlags(window_) &
                                  (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED | SDL_WINDOW_OCCLUDED)) != 0;
#else
    return false;
#endif
  }

  // The frame's guest memory is fully read (copied) once it has been recorded: from here on the
  // guest may reuse it. Signalled before the swap chain, which can block for a second when the
  // window is covered (see WindowOccluded). Present() returns false when it did not record.
  void MarkRecorded(uint64_t index) {
    {
      std::lock_guard lock(recorded_mutex_);
      if (recorded_through_ <= index) recorded_through_ = index + 1;
      render_state_ = 2;
    }
    recorded_cv_.notify_all();
  }

  // Two frames in flight: frame N+1 is recorded while the GPU runs frame N, so a frame costs
  // max(record, GPU) instead of record + GPU. Shot and dump frames are waited for at once.
  // Returns false if the frame was not recorded (minimized/background).
  bool Present(const FramePacket& frame) {
    flush_broken_.store(false, std::memory_order_release);
    frame_progress_.fetch_add(1, std::memory_order_release);
    last_progress_ns_.store(NowNs(), std::memory_order_release);
    // A fence timed out or the driver latched VK_ERROR_DEVICE_LOST: replace the device before this
    // frame touches it (the blob segfaults inside vkQueueSubmit once the GPU is gone).
    if (device_lost_requested_.load(std::memory_order_acquire) ||
        (queue_cmd_ && queue_cmd_->isDeviceLost())) {
      device_lost_requested_.store(false, std::memory_order_release);
      RecreateDevice("lost job");
    }
    // GTAV_NATIVE_OFFSCREEN_CAPTURE=1: the front-buffer resolves and their CPU writeback need no
    // swap chain. Record and submit the frame as usual but never acquire/present. This is the
    // capture path on the G350, where the blob WSI intermittently refuses vkCreateSwapchainKHR
    // and an empty swap chain used to return before Backend::Execute (so no resolves, no PPM).
    static const bool offscreen_capture = std::getenv("GTAV_NATIVE_OFFSCREEN_CAPTURE") != nullptr;
    if (!offscreen_capture && vsync_ != REXCVAR_GET(gtav_native_vsync)) {  // switched from the menu
      vsync_ = REXCVAR_GET(gtav_native_vsync);
      submitter_.Drain();
      presenter_.Drain();
      std::lock_guard lock(present_mutex_);
      swapchain_->setVsyncEnabled(vsync_);
    }
#ifdef __ANDROID__
    if (!SurfaceReady()) return false;
#endif
#if defined(__APPLE__) && TARGET_OS_IPHONE
    // iOS stops an app that submits GPU work in the background: no frames until it is back, and
    // the GPU drained once (the app delegate's background callback waits for that, see Init).
    if (ios_background_.load(std::memory_order_acquire)) {
      if (!ios_drained_.load(std::memory_order_relaxed)) {
        RetireAll();
        ios_drained_.store(true, std::memory_order_release);
        REXLOG_INFO("[native] app in the background: rendering paused");
      }
      return false;
    }
#endif
    if (!offscreen_capture && present_failed_.exchange(false, std::memory_order_acq_rel)) {
      // A covered/suspended surface makes vkQueuePresentKHR fail without releasing its image, so
      // the swap chain runs out of images. Recreate it; while the window stays hidden this is
      // retried at most once a second (present_retry_ns_), and immediately once it is visible.
      REXLOG_INFO("[native] present failed: recreating the swap chain");
      RetireAll();
#if !defined(_WIN32)
      if (window_) { SDL_RaiseWindow(window_); SDL_ShowWindow(window_); }  // G350: unmapped window never gets a configure ack, swapchain creation keeps failing
#endif
      if (!swapchain_->resize()) framebuffers_.clear();
      CreateFramebuffers();
    }
    if (!offscreen_capture && swapchain_->needsResize()) {
      RetireAll();  // also drains the submit thread
#if !defined(_WIN32)
      if (window_) { SDL_RaiseWindow(window_); SDL_ShowWindow(window_); }
#endif
      if (!swapchain_->resize()) {
        framebuffers_.clear();
#ifdef __ANDROID__
        surface_lost_ = true;
        REXLOG_INFO("[native] swap chain lost (resize failed): waiting for a new window surface");
#endif
      }
      CreateFramebuffers();
    }
    if (swapchain_ && swapchain_->isEmpty() && !offscreen_capture) {
      // G350: swapchain creation at Init can lose the Wayland configure race (surface never
      // mapped, vkCreateSwapchainKHR -3 forever). needsResize() stays false after a failed
      // resize (size already recorded), so retry resize+raise here once a second.
      const uint64_t now_ns = NowNs();
      if (now_ns >= present_retry_ns_.load(std::memory_order_acquire)) {
        present_retry_ns_.store(now_ns + 1000000000ull, std::memory_order_release);
        RetireAll();
#if !defined(_WIN32)
        if (window_) { SDL_RaiseWindow(window_); SDL_ShowWindow(window_); }
#endif
        if (swapchain_->resize()) CreateFramebuffers();
      }
      return false;  // minimized
    }
    const bool covered = WindowOccluded();
    const bool stuck = PresentStuck();
    const uint64_t retry_ns = present_retry_ns_.load(std::memory_order_acquire);
    const bool retry_later = retry_ns != 0 && NowNs() < retry_ns;
    const bool occluded = covered || stuck || retry_later;
    static bool was_occluded = false;
    if (occluded != was_occluded) {
      was_occluded = occluded;
      REXLOG_INFO("[native] presenting {}: {}", occluded ? "paused" : "resumed",
                  occluded ? (covered ? "window covered" : stuck ? "present stalled" : "present retry")
                           : "window visible");
    }
    const uint32_t slot = slot_;
    auto wait_start = std::chrono::steady_clock::now();
    Retire(slot);
    auto wait_end = std::chrono::steady_clock::now();
    list_ = lists_[slot].get();
    list_->begin();
    plume::g_exactBarrierStages = REXCVAR_GET(gtav_native_exact_barriers);
    plume::g_clearLoadOps = REXCVAR_GET(gtav_native_load_clears);
    gpu_timed_[slot] = bool(gpu_times_[slot]);
    if (gpu_timed_[slot]) {
      list_->resetQueryPool(gpu_times_[slot].get(), 0, 2);
      list_->writeTimestamp(gpu_times_[slot].get(), 0);
    }
    if (backend_ok_) backend_.BeginFrame(slot);
    // logs/dump_request (any content): same as F9, for scripted captures without keyboard focus.
    // The control files are polled on a background thread: a metadata lookup on the game's disk
    // (a USB hard disk busy streaming the world) blocked this thread for 100-450 ms every 64 frames.
    static std::atomic<bool> control_files_pending{false};
    static const bool control_poller = [] {
      std::thread([] {
        const std::filesystem::path paths[] = {LogPath("dump_request"), LogPath("shot_request"),
                                               LogPath("menu_toggle"), LogPath("menu_set"),
                                               LogPath("diag_mode")};
        for (;;) {
          std::error_code ec;
          for (const auto& p : paths)
            if (std::filesystem::exists(p, ec)) control_files_pending = true;
          std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
      }).detach();
      return true;
    }();
    (void)control_poller;
    if (frame.index % 64 == 0 && control_files_pending.exchange(false)) {
      std::error_code ec;
      auto request = std::filesystem::path(LogPath("dump_request"));
      if (std::filesystem::exists(request, ec)) {
        std::filesystem::remove(request, ec);
        key_dump_ = true;
      }
      // logs/shot_request (any content): one front-buffer shot on the next frame (F10 without focus).
      auto shot_request = std::filesystem::path(LogPath("shot_request"));
      if (std::filesystem::exists(shot_request, ec)) {
        std::filesystem::remove(shot_request, ec);
        key_shot_ = true;
      }
      // logs/menu_toggle (any content): same as Esc, for testing the menu without a keyboard.
      auto toggle = std::filesystem::path(LogPath("menu_toggle"));
      if (std::filesystem::exists(toggle, ec)) {
        std::filesystem::remove(toggle, ec);
        menu::OnEscape();
      }
      // logs/menu_set ("name=value"): sets a menu setting the way its control does.
      auto set = std::filesystem::path(LogPath("menu_set"));
      if (std::filesystem::exists(set, ec)) {
        std::ifstream in(set);
        std::string line;
        std::getline(in, line);
        in.close();
        std::filesystem::remove(set, ec);
        if (auto eq = line.find('='); eq != std::string::npos) menu::TestSet(line.substr(0, eq), line.substr(eq + 1));
      }
      // logs/diag_mode (a mode number): sets the F11 tree diagnostic, then is removed.
      auto diag = std::filesystem::path(LogPath("diag_mode"));
      if (std::filesystem::exists(diag, ec)) {
        std::ifstream in(diag);
        uint32_t mode = 0;
        in >> mode;
        in.close();
        std::filesystem::remove(diag, ec);
        SetDiagMode(mode);
      }
    }
    if (backend_ok_ && key_dump_.exchange(false)) {
      if (REXCVAR_GET(gtav_native) == "shadow") {
        // The emulated renderer dumps a window of frames from now on (logs/emu_dump, SDK patch;
        // its resolves are only readable with readback on, switched on around the dump). The native
        // dump is taken a few frames later so that it falls inside that window: the tools then find
        // its twin by draw constants even while the camera moves.
        if (readback_restore_.empty()) readback_restore_ = rex::cvar::GetFlagByName("readback_resolve");
        rex::cvar::SetFlagByName("readback_resolve", "full");
        // 8 frames: twins have matched at window positions 0-3; every dumped frame is slow.
        rex::cvar::SetFlagByName("emu_draw_dump_window", "8");
        rex::cvar::SetFlagByName("emu_resolve_dump_frame", "-1");
        native_dump_at_ = frame.index + 6;
        readback_restore_at_ = frame.index + 16;  // the emulated frame count runs a few ahead
      } else {
        native_dump_at_ = frame.index;
      }
    }
    if (backend_ok_ && native_dump_at_ && frame.index >= native_dump_at_) {
      native_dump_at_ = 0;
      REXLOG_INFO("[native] F9: dumping guest frame {}", frame.index);
      backend_.RequestDump();
    }
    if (!readback_restore_.empty() && frame.index >= readback_restore_at_) {
      rex::cvar::SetFlagByName("readback_resolve", readback_restore_);
      readback_restore_.clear();
    }
    uint32_t front_descriptor = 0;
    gr52_wait_ms_ = 0;
    gr52_segments_ = 0;
    gr52_drain_wait_ms_ = 0;
    auto record_start = std::chrono::steady_clock::now();
    segment_last_end_ = record_start;
    frame_segments_ = 0;
    frame_record_ms_ = frame_wait_ms_ = frame_queue_ms_ = frame_submit_ms_ = 0;
    // GTAV_NATIVE_NO_BACKEND=1: present only a clear (bisects GPU hangs between the game's frame
    // and the swap chain path).
    static const bool no_backend = std::getenv("GTAV_NATIVE_NO_BACKEND") != nullptr;
    const bool deferred = REXCVAR_GET(gtav_native_record_thread);
    async_proxy_active_ = async_pair_enabled_ && !deferred;
    if (async_pair_enabled_ && deferred) {
      static bool warned_deferred = false;
      if (!warned_deferred) {
        warned_deferred = true;
        REXLOG_WARN("[gr52-async] async pairs disabled with --gtav_native_record_thread=true");
      }
    }
    plume::RenderCommandList* record_list = list_;
    if (deferred) {
      if (!deferred_) deferred_ = std::make_unique<DeferredCommandList>([] { PinToBigCores(); });
      deferred_->Begin(list_);
      record_list = deferred_.get();
    } else if (async_proxy_active_) {
      active_list_.setTarget(list_);
      record_list = &active_list_;
    }
    plume::RenderTexture* front =
        backend_ok_ && !no_backend ? backend_.Execute(frame, record_list, &front_descriptor) : nullptr;
    if (!deferred && async_proxy_active_) {
      if (!DrainAsyncSegment("frame-end")) return false;
    }
    if (deferred) {
      // The replay thread turns the recorded calls into Vulkan commands. A lost Mali job blocks it
      // inside the driver (vkCmdDraw/vkCmdCopy never return), so wait bounded: on a timeout the
      // frame is dropped, the replay thread is abandoned and the device is re-created.
      auto replay_start = std::chrono::steady_clock::now();
      const bool replayed = deferred_->FinishTimeout(30000);
      timing_.replay_wait_sum +=
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - replay_start).count();
      if (!replayed) {
        REXLOG_ERROR("[native] replay thread stuck in the driver for 30 s; last draw: {}; re-creating",
                     Backend::LastDrawInfo());
        RecreateDevice("stuck replay thread", true);
        return false;  // the frame's list was never completed: drop it and continue with the new device
      }
    }
    // The frame's rendering goes to the GPU now, in a command buffer of its own; only the copy
    // into the window waits for a drawable. As one submission, the whole frame waited for the
    // swap chain image (MoltenVK: ~4 ms of GPU idle per frame on the M1).
    auto record_end = std::chrono::steady_clock::now();
    if (segment_profile_ && frame_segments_) {
      auto steady_ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
      REXLOG_INFO("[gr52-segment-frame] guest={} segments={} record_total_ms={:.2f} record_between_ms={:.2f} "
                  "queue_ms={:.2f} submit_ms={:.2f} wait_ms={:.2f}",
                  frame.index, frame_segments_, steady_ms(record_end - record_start), frame_record_ms_,
                  frame_queue_ms_, frame_submit_ms_, frame_wait_ms_);
      frame_segments_ = 0;
      frame_record_ms_ = frame_wait_ms_ = frame_queue_ms_ = frame_submit_ms_ = 0;
    }
    if (gpu_timed_[slot]) list_->writeTimestamp(gpu_times_[slot].get(), 1);
    list_->end();
    // The frame is recorded: its guest memory may be reused now. Do this before the swap chain,
    // whose WSI can block for ~1 s while the window is covered.
    FenceCopiesRecorded(frame.index);
    MarkRecorded(frame.index);
    {
      const plume::RenderCommandList* main = list_;
      submitter_.Push([this, main] {
        if (queue_cmd_->isDeviceLost()) {  // never submit into a dead driver (blob segfaults)
          device_lost_requested_.store(true, std::memory_order_release);
          return;
        }
        const plume::RenderCommandList* lists = main;
        queue_cmd_->executeCommandLists(&lists, 1, nullptr, 0, nullptr, 0, nullptr);
      });
    }
    auto main_submit_end = std::chrono::steady_clock::now();
    uint32_t image = 0;
    list_ = present_lists_[slot].get();
    list_->begin();
    bool acquired = false;
    if (!occluded && !offscreen_capture) {
      // A covered window gets no compositor frame callbacks, and the blob WSI then blocks the
      // acquire (or a present still holding the mutex) for about a second. Give up quickly and
      // render this frame without presenting; the next frame retries (the window may have become
      // visible). 2 ms is well above a normal acquire and below a 30 fps frame.
      std::unique_lock lock(present_mutex_, std::defer_lock);
      if (lock.try_lock_for(std::chrono::milliseconds(2)))
        acquired = swapchain_->acquireTextureNoSemaphore(&image, 2000000ull);
    }
#ifdef __ANDROID__
    if (!acquired) surface_lost_ = true;  // (VK_ERROR_SURFACE_LOST_KHR): SurfaceReady rebuilds it
#endif
    if (!acquired) {
      // Offscreen capture (GTAV_NATIVE_OFFSCREEN_CAPTURE): no swap chain image, but the frame can
      // still be finished so a screenshot is possible. Without resolves there is no front buffer,
      // so the blit samples the last colour target the frame rendered into.
      bool offscreen_shot = WantShot(frame.index) ||
          (backend_ok_ && backend_.Dumping() && std::getenv("GTAV_GR52_STRIP"));
      uint32_t shot_desc = front_descriptor;
      if (offscreen_shot && !front) backend_.LastColorTarget(list_, &shot_desc);
      if (offscreen_shot)
        REXLOG_INFO("[native] offscreen shot frame {}: front {} desc {}", frame.index, front != nullptr,
                    shot_desc);
      if (offscreen_shot && shot_desc) {
        if (!shot_tex_) {
          shot_tex_ = device_->createTexture(
              plume::RenderTextureDesc::ColorTarget(kShotW, kShotH, plume::RenderFormat::R8G8B8A8_UNORM));
          const plume::RenderTexture* color = shot_tex_.get();
          plume::RenderFramebufferDesc fb;
          fb.colorAttachments = &color;
          fb.colorAttachmentsCount = 1;
          shot_fb_ = device_->createFramebuffer(fb);
          readback_ = device_->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(kShotW) * kShotH * 4));
        }
        list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                        plume::RenderTextureBarrier(shot_tex_.get(), plume::RenderTextureLayout::COLOR_WRITE));
        list_->setFramebuffer(shot_fb_.get());
        list_->setViewports(plume::RenderViewport(0, 0, float(kShotW), float(kShotH)));
        list_->setScissors(plume::RenderRect(0, 0, int32_t(kShotW), int32_t(kShotH)));
        backend_.Blit(list_, shot_desc, plume::RenderFormat::R8G8B8A8_UNORM);
        list_->barriers(plume::RenderBarrierStage::COPY,
                        plume::RenderTextureBarrier(shot_tex_.get(), plume::RenderTextureLayout::COPY_SOURCE));
        list_->copyTextureRegion(
            plume::RenderTextureCopyLocation::PlacedFootprint(readback_.get(), plume::RenderFormat::R8G8B8A8_UNORM,
                                                              kShotW, kShotH, 1, kShotW),
            plume::RenderTextureCopyLocation::Subresource(shot_tex_.get()));
      }
      list_->end();
      if (backend_ok_) backend_.EndFrame(slot);
      const plume::RenderCommandList* lists = list_;
      plume::RenderCommandFence* fence = fences_[slot].get();
      submitter_.Push([this, lists, fence] {
        if (queue_cmd_->isDeviceLost()) {
          device_lost_requested_.store(true, std::memory_order_release);
          return;
        }
        const plume::RenderCommandList* l = lists;
        queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, nullptr, 0, fence);
      });
      in_flight_[slot] = true;
      // A resolve strip and its screenshot share one submission. Wait only
      // once and never map readback memory after a failed fence wait.
      const bool dump = backend_ok_ && backend_.Dumping();
      if (dump || (offscreen_shot && shot_desc)) {
        if (queue_cmd_->waitForCommandFenceTimeout(fences_[slot].get(), 5000000000ull)) {
          queue_cmd_->resetCommandFence(fences_[slot].get());
          in_flight_[slot] = false;
          if (dump) backend_.WriteDump();
          if (offscreen_shot && shot_desc) WriteShot(frame.index, ab_slot_phase_[slot]);
        } else {
          REXLOG_ERROR("[native] offscreen readback fence timed out, skipping capture");
          device_lost_requested_.store(true, std::memory_order_release);
        }
      }
      slot_ = (slot + 1) % Backend::kFramesInFlight;
      return true;
    }
    auto acquire_end = std::chrono::steady_clock::now();
    plume::RenderTexture* target = swapchain_->getTexture(image);
    swap_target_ = target;
    swap_image_ = image;
    list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                    plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COLOR_WRITE));
    list_->setFramebuffer(framebuffers_[image].get());
    uint32_t w = swapchain_->getWidth(), h = swapchain_->getHeight();
    list_->setViewports(plume::RenderViewport(0, 0, float(w), float(h)));
    list_->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
    bool shot = front && WantShot(frame.index);
    if (shot) {
      // Blit the front buffer (whatever its format) into an RGBA8 capture target, read it back
      // and write it as PPM once the fence passed.
      if (!shot_tex_) {
        shot_tex_ = device_->createTexture(
            plume::RenderTextureDesc::ColorTarget(shot_w_, shot_h_, plume::RenderFormat::R8G8B8A8_UNORM));
        const plume::RenderTexture* color = shot_tex_.get();
        plume::RenderFramebufferDesc fb;
        fb.colorAttachments = &color;
        fb.colorAttachmentsCount = 1;
        shot_fb_ = device_->createFramebuffer(fb);
        readback_ = device_->createBuffer(plume::RenderBufferDesc::ReadbackBuffer(uint64_t(shot_w_) * shot_h_ * 4));
      }
      list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(shot_tex_.get(), plume::RenderTextureLayout::COLOR_WRITE));
      list_->setFramebuffer(shot_fb_.get());
      list_->setViewports(plume::RenderViewport(0, 0, float(shot_w_), float(shot_h_)));
      list_->setScissors(plume::RenderRect(0, 0, int32_t(shot_w_), int32_t(shot_h_)));
      backend_.Blit(list_, front_descriptor, plume::RenderFormat::R8G8B8A8_UNORM);
      list_->barriers(plume::RenderBarrierStage::COPY,
                      plume::RenderTextureBarrier(shot_tex_.get(), plume::RenderTextureLayout::COPY_SOURCE));
      list_->copyTextureRegion(plume::RenderTextureCopyLocation::PlacedFootprint(
                                   readback_.get(), plume::RenderFormat::R8G8B8A8_UNORM, shot_w_, shot_h_, 1, shot_w_),
                               plume::RenderTextureCopyLocation::Subresource(shot_tex_.get()));
      list_->barriers(plume::RenderBarrierStage::GRAPHICS,
                      plume::RenderTextureBarrier(target, plume::RenderTextureLayout::COLOR_WRITE));
      list_->setFramebuffer(framebuffers_[image].get());
      list_->setViewports(plume::RenderViewport(0, 0, float(w), float(h)));
      list_->setScissors(plume::RenderRect(0, 0, int32_t(w), int32_t(h)));
    }
    if (front && (REXCVAR_GET(gtav_native_flicker_catch) || REXCVAR_GET(gtav_native_replay))) {
      if (backend_ok_) {
        auto st = backend_.LastStats();
        flick_stats_[slot] = fmt::format("{} draws, {} skipped, {} read after a rewrite, {} new pipelines, "
                                         "{} texture uploads",
                                         st.draws, st.skipped, st.rewritten, st.pipelines_created, st.textures);
      }
      if (backend_ok_ && REXCVAR_GET(gtav_native_flicker_catch)) flick_notes_[slot] = backend_.LastNotes();
      FlickerCapture(slot, frame.index, front_descriptor, w, h);
    }
    if (key_replay_.exchange(false)) WriteReplay(frame.index);
    plume::RenderTexture* shown = front;
    uint32_t shown_desc = front_descriptor;
    if (!shown && backend_ok_) {
      // Resolves are off (they hang this driver), so there is no front buffer: show the last colour
      // target the frame rendered into instead of a bare clear.
      shown = backend_.LastColorTarget(list_, &shown_desc);
    }
    if (shown && shown_desc) {
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
      // Phone screens are wider than 16:9: keep the game's aspect ratio with black bars.
      {
        float fw = float(w), fh = float(h), vw = fw, vh = fh;
        if (fw * 9.0f > fh * 16.0f) vw = fh * 16.0f / 9.0f; else vh = fw * 9.0f / 16.0f;
        list_->clearColor(0, plume::RenderColor(0.0f, 0.0f, 0.0f, 1.0f));
        list_->setViewports(plume::RenderViewport((fw - vw) * 0.5f, (fh - vh) * 0.5f, vw, vh));
      }
#endif
      backend_.Blit(list_, shown_desc, kSwapchainFormat);
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
      list_->setViewports(plume::RenderViewport(0, 0, float(w), float(h)));
#endif
    } else {
      list_->clearColor(0, plume::RenderColor(0.12f, 0.0f, 0.12f, 1.0f));
    }
    // Frames presented over the last second, drawn in the top-left corner (--gtav_native_fps).
    auto now = std::chrono::steady_clock::now();
    fps_frames_++;
    double fps_elapsed = std::chrono::duration<double>(now - fps_since_).count();
    if (fps_elapsed >= 1.0) {
      fps_value_ = uint32_t(fps_frames_ / fps_elapsed + 0.5);
      fps_frames_ = 0;
      fps_since_ = now;
    }
    if (backend_ok_ && REXCVAR_GET(gtav_native_fps))
      backend_.DrawCounter(list_, fps_value_, 8, 8, std::max(1u, h / 720), kSwapchainFormat);
    if (backend_ok_) {
      double frame_ms = fps_value_ ? 1000.0 / fps_value_ : 0.0;
      if (ImDrawData* menu_data = menu::Frame(w, h, fps_value_, frame_ms))
        backend_.DrawMenu(list_, menu_data, kSwapchainFormat);
    }
    list_->barriers(plume::RenderBarrierStage::NONE,
                    plume::RenderTextureBarrier(target, plume::RenderTextureLayout::PRESENT));
    list_->end();
    if (backend_ok_) backend_.EndFrame(slot);
    const plume::RenderCommandList* lists = list_;
    plume::RenderCommandSemaphore* signal = release_[image].get();
    plume::RenderCommandFence* fence = fences_[slot].get();
    // No wait on the acquire semaphore: the image was acquired synchronously above, and the blob
    // Wayland WSI signals that semaphore only on a compositor frame callback (~1 s while the
    // window is covered). Waiting on it held the frame's fence, so Retire() stalled the renderer.
    submitter_.Push([this, lists, signal, fence, image] {
      plume::RenderCommandSemaphore* sg = signal;
      const plume::RenderCommandList* l = lists;
      queue_cmd_->executeCommandLists(&l, 1, nullptr, 0, &sg, 1, fence);
      // The fence above is signalled by the GPU work; the present may block on the compositor
      // for a second when the window is covered, so it must not hold up the submit queue.
      presenter_.Push([this, image, sg] {
        std::lock_guard lock(present_mutex_);
        present_start_ns_.store(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count()),
                                std::memory_order_release);
        present_in_flight_.store(true, std::memory_order_release);
        plume::RenderCommandSemaphore* sem = sg;
        bool presented = swapchain_->present(image, &sem, 1);
        present_in_flight_.store(false, std::memory_order_release);
        if (!presented) {
          present_failed_.store(true, std::memory_order_release);
          present_retry_ns_.store(NowNs() + 1000000000ull, std::memory_order_release);
        } else {
          present_retry_ns_.store(0, std::memory_order_release);
        }
        static std::atomic<uint32_t> present_log{0};
        uint32_t n = present_log.fetch_add(1, std::memory_order_relaxed);
        if (n < 12 || (!presented && n < 64)) {
          REXLOG_INFO("[native] present image {} result {} (#{})", image, presented, n);
        }
      });
    });
    auto submit_end = std::chrono::steady_clock::now();
    auto present_end = submit_end;
    in_flight_[slot] = true;
    slot_ = (slot + 1) % Backend::kFramesInFlight;
    auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    timing_.Add(ms(record_end - record_start), ms(wait_end - wait_start));
    last_record_ms_ = ms(record_end - record_start);
    ab_slot_phase_[slot] = ab_phase_;
    // Hitch log: a present more than 25 ms after the previous one (50 ms on phones, where 30 fps
    // frames are 33 ms: every frame was a "hitch" and the log grew by megabytes a minute), with what
    // this frame cost.
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    constexpr double kHitchMs = 50.0;
#else
    constexpr double kHitchMs = 25.0;
#endif
    double interval = last_present_.time_since_epoch().count() ? ms(present_end - last_present_) : 0;
    // Direct recording only. Partition the submission interval once. In
    // direct/direct-fast the segment fence waits are nested in Resolve.
    if (gr52_timing_ && !deferred && backend_ok_ && !no_backend && interval > 0) {
      auto st = backend_.LastStats();
      auto& b = budget_;
      const double async_draw = st.draw_async_wait_ms;
      const double async_resolve = st.resolve_async_wait_ms;
      b.total += interval;
      b.gap += ms(wait_start - last_present_);
      b.retire += ms(wait_end - wait_start);
      b.setup += ms(record_start - wait_end);
      b.draw += st.draw_ms - async_draw;
      b.resolve += st.resolve_ms - gr52_wait_ms_ - async_resolve;
      b.fence += gr52_wait_ms_ + async_draw + async_resolve + gr52_drain_wait_ms_;
      b.segments += gr52_segments_;
      b.other += ms(record_end - record_start) - st.draw_ms - st.resolve_ms - gr52_drain_wait_ms_;
      b.acquire += ms(acquire_end - main_submit_end);
      b.tail += ms(main_submit_end - record_end) + ms(submit_end - acquire_end);
      if (++b.frames == 30) {
        const double n = b.frames;
        REXLOG_INFO("[gr52-time] guest={} frames=30 splits/frame={:.1f} fence_ms/frame={:.2f}",
                    frame.index, b.segments / n, b.fence / n);
        REXLOG_INFO("[gr52-budget] guest={} ms/frame total={:.2f} gap={:.2f} retire={:.2f} setup={:.2f} "
                    "draw={:.2f} resolve_no_fence={:.2f} fence={:.2f} other_record={:.2f} acquire={:.2f} tail={:.2f}",
                    frame.index, b.total / n, b.gap / n, b.retire / n, b.setup / n, b.draw / n,
                    b.resolve / n, b.fence / n, b.other / n, b.acquire / n, b.tail / n);
        b = {};
      }
    }
    if (async_pair_enabled_) {
      async_budget_frames_++;
      if (async_budget_frames_ >= 30) {
        const double n = async_budget_frames_;
        const double comp = async_budget_.completed ? double(async_budget_.completed) : 1.0;
        REXLOG_INFO("[gr52-async-budget] guest={} pairs={} completed={} forced_waits={} descriptor_hazards={} "
                    "buffer_hazards={} readback_hazards={} remaining_wait_ms={:.2f} switch_ms={:.2f} drain_ms={:.2f}",
                    frame.index, async_budget_.pairs, async_budget_.completed, async_budget_.forced_waits,
                    async_budget_.descriptor_hazards, async_budget_.buffer_hazards, async_budget_.readback_hazards,
                    async_budget_.remaining_wait_ms / comp, async_budget_.switch_ms / comp,
                    async_budget_.drain_ms / n);
        async_budget_ = {};
        async_budget_frames_ = 0;
      }
    }
    last_present_ = present_end;
    if (backend_ok_) MaybeSavePipelineCache(backend_.LastStats().pipelines_created);
    if (interval > kHitchMs && backend_ok_) {
      auto st = backend_.LastStats();
      REXLOG_INFO("[native] hitch {:.1f} ms at guest frame {}: record {:.1f} ms, wait {:.1f} ms, {} new pipelines, "
                  "{} textures, {} draws (misses: shaders {:.1f} pipelines {:.1f} textures {:.1f} ms; resolves {:.1f} ms)",
                  interval, frame.index, ms(record_end - record_start), ms(wait_end - wait_start),
                  st.pipelines_created, st.textures, st.draws, st.shader_ms, st.pipeline_ms, st.texture_ms,
                  st.resolve_ms);
    }
    timing_.acquire_sum += ms(acquire_end - main_submit_end);
    timing_.submit_sum += ms(submit_end - record_end);
    timing_.present_sum += ms(present_end - submit_end);
    if (shot || (backend_ok_ && backend_.Dumping())) {
      // Plume's waitForCommandFence also resets the fence: wait exactly once per submit.
      queue_cmd_->waitForCommandFence(fences_[slot].get());
      in_flight_[slot] = false;
      if (backend_ok_) {
        backend_.WriteDump();
        backend_.FrameComplete(slot);
      }
      if (shot) WriteShot(frame.index, ab_slot_phase_[slot]);
    }
    return true;
  }

  // GTAV_NATIVE_SHOT_DIR (+ GTAV_SHOT_SECS, default 10): periodic PPM captures of the native
  // front buffer, comparable with the emulated renderer's GTAV_SHOT_DIR captures.
  std::string ShotDir() {
    if (std::getenv("GTAV_GR52_STRIP")) {
      const char* out = std::getenv("GTAV_GR52_STRIP_SHOT_DIR");
      if (out && *out) return out;
    }
    const char* dir = std::getenv("GTAV_NATIVE_SHOT_DIR");
    return dir && *dir ? dir : LogPath("shots");
  }

  bool WantShot(uint64_t index) {
    if (key_shot_.exchange(false)) {
      std::error_code ec;
      std::filesystem::create_directories(ShotDir(), ec);
      REXLOG_INFO("[native] F10: screenshot of guest frame {} to {}", index, ShotDir());
      return true;
    }
    const char* dir = std::getenv("GTAV_NATIVE_SHOT_DIR");
    if (!dir || !*dir) return false;
    const char* secs = std::getenv("GTAV_SHOT_SECS");
    uint64_t every = uint64_t(std::max(1, secs ? std::atoi(secs) : 10)) * 30;
    const bool want = index % every == 0;
    static uint32_t logged = 0;
    if (logged < 4) {
      logged++;
      REXLOG_INFO("[native] WantShot({}): every {} -> {}", index, every, want);
    }
    return want;
  }

  // ab_phase: the --gtav_native_ab side this frame was drawn with (-1: none), kept in the name so
  // captures can be compared per side (tools/android/walk_squares.sh).
  void WriteShot(uint64_t index, int ab_phase = -1) {
    std::string path = ab_phase >= 0 ? fmt::format("{}/native_{:06}_ab{}.ppm", ShotDir(), index, ab_phase)
                                     : fmt::format("{}/native_{:06}.ppm", ShotDir(), index);
    std::error_code ec;
    std::filesystem::create_directories(ShotDir(), ec);  // periodic shots do not create it elsewhere
    const uint8_t* px = static_cast<const uint8_t*>(readback_->map());
    if (FILE* f = std::fopen(path.c_str(), "wb")) {
      std::fprintf(f, "P6\n%u %u\n255\n", shot_w_, shot_h_);
      for (uint32_t i = 0; i < shot_w_ * shot_h_; i++) std::fwrite(px + 4 * i, 1, 3, f);
      std::fclose(f);
    }
    readback_->unmap();
  }

  std::string SpirvDir() {
    std::string dir = REXCVAR_GET(gtav_native_spirv_dir);
    if (dir.empty()) dir = DefaultSpirvDir();
    return dir;
  }

  bool HaveShader(bool pixel, uint64_t hash) {
    auto key = hash ^ (pixel ? 1ull << 63 : 0);
    if (have_shader_generation_ != CompileGeneration()) {
      have_shader_generation_ = CompileGeneration();
      std::erase_if(have_shader_, [](const auto& kv) { return !kv.second; });
    }
    auto it = have_shader_.find(key);
    if (it != have_shader_.end()) return it->second;
    // Diagnostic only: answered from memory (a lookup on the busy game disk stalled this thread).
    std::string name = fmt::format("{}_{:016X}", pixel ? "ps" : "vs", hash);
    bool ok = hash && (Backend::SpirvListed(name + ".spv") || ShaderOnDisk(name));
    have_shader_[key] = ok;
    return ok;
  }

  // Bring-up check of the recorded frame: are its shaders, buffers and targets usable?
  void Validate(const FramePacket& f) {
    if (f.index - last_validated_ < 150) return;
    last_validated_ = f.index;
    uint32_t missing_vs = 0, missing_ps = 0, no_decl = 0, bad_ib16 = 0;
    std::set<uint32_t> rts;
    uint32_t prims[16] = {};
    for (const auto& d : f.draws) {
      prims[d.primitive & 15]++;
      missing_vs += !HaveShader(false, d.vs_hash);
      if (!HaveShader(true, d.ps_hash)) {
        missing_ps++;
        if (logged_missing_.insert(d.ps_hash).second && logged_missing_.size() <= 40)
          REXLOG_INFO("[native]   no SPIR-V for ps {:016X}", d.ps_hash);
      }
      no_decl += d.element_count == 0;
      // Inline (BeginIndexedVertices) indices carry their own size; index_size is 0 for them.
      if (d.indexed && !d.index32 && !d.inline_index_size && uint64_t(d.start + d.count) * 2 > d.index_size) {
        bad_ib16++;
        if (logged_bad_ib_++ < 12)
          REXLOG_INFO("[native]   ib16 out of range: start {} count {} base {} ib {:08X} size {} prim {} vs {:016X}",
                      d.start, d.count, d.base_vertex, d.index_address, d.index_size, d.primitive, d.vs_hash);
      }
      rts.insert(d.render_targets[0]);
    }
    REXLOG_INFO("[native] frame {}: {} draws ({} vs / {} ps without SPIR-V, {} without decl, {} ib16 out of "
                "range), {} clears, {} resolves, {} render targets, front {:08X}",
                f.index, f.draws.size(), missing_vs, missing_ps, no_decl, bad_ib16, f.clears.size(),
                f.resolves.size(), rts.size(), f.front_buffer);
    std::string ph;
    for (int i = 0; i < 16; i++)
      if (prims[i]) ph += fmt::format(" {}:{}", i, prims[i]);
    REXLOG_INFO("[native]   primitives{}", ph);
    if (logged_layouts_ < 3 && !f.resolves.empty()) {
      logged_layouts_++;
      const auto& r = f.resolves.back();
      std::string w;
      for (uint32_t x : r.dest_words) w += fmt::format("{:08X} ", x);
      REXLOG_INFO("[native]   resolve flags {:08X} rect {} ({},{})-({},{}) dest {:08X}: {}", r.flags, r.has_rect,
                  r.source_rect[0], r.source_rect[1], r.source_rect[2], r.source_rect[3], r.dest_texture, w);
    }
  }

  void ThreadMain() {
    PinToBigCores();
#if defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);  // keep it on the performance cores
#endif
    if (!Init()) {
      {
        std::lock_guard lock(mutex_);
        failed_ = true;
      }
      space_cv_.notify_all();
      return;
    }
    ready_.store(true, std::memory_order_release);
    uint64_t presented = 0;
    for (;;) {
      FramePacket frame;
      {
        std::unique_lock lock(mutex_);
        auto idle_start = std::chrono::steady_clock::now();
        render_state_ = 0;  // waiting for a frame
        cv_.wait(lock, [this] { return !queue_.empty(); });
        timing_.idle_sum += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - idle_start).count();
        frame = std::move(queue_.front());
        queue_.pop_front();
      }
      space_cv_.notify_one();
      render_frame_ = frame.index;
      render_state_ = 1;  // recording + presenting
      ApplyFenceCopies(frame);
      Validate(frame);
      AbStep(presented);
      // The Mali blob segfaults inside vkCmdDraw for some resolve/draw states (the offsets
      // +0x19e40f8/+0x199fb1c/+0x3020ec, always at the heavy streaming phases). The runtime's SEH
      // handler turns the signal into a SehException; without a catch here the exception escapes
      // the thread and std::terminate kills the whole game. Drop the frame and keep the game up.
      try {
        if (!Present(frame)) {
          // Not recorded (minimized/background): clear the capture state and release the swap wait.
          FenceCopiesRecorded(frame.index);
          MarkRecorded(frame.index);
        }
      } catch (const rex::SehException& e) {
        static uint32_t seh_drops = 0;
        if (seh_drops++ < 40)
          REXLOG_ERROR("[native] render thread dropped frame {} on SEH fault (code {} at {:#x})", frame.index,
                       uint32_t(e.code()), e.address());
        FenceCopiesRecorded(frame.index);
        MarkRecorded(frame.index);
        // The recording state is unknown after a mid-frame unwind: force a clean slate.
        list_->begin();
      }
      AbRecord(presented);
      {
        std::lock_guard lock(mutex_);
        Recycle(std::move(frame));
      }
      if (++presented % 300 == 0) {
        REXLOG_INFO("[native] presented {} frames (guest frame {}, dropped {}): record avg {:.2f} max {:.2f} ms, "
                    "wait for slot avg {:.2f} max {:.2f} ms",
                    presented, frame.index, dropped_.load(), timing_.record_sum / timing_.n, timing_.record_max,
                    timing_.gpu_sum / timing_.n, timing_.gpu_max);
        if (deferred_)
          REXLOG_INFO("[native]   record thread: replay busy {:.2f} ms per frame, render thread waited {:.2f} ms for it",
                      deferred_->TakeBusyMs() / timing_.n, timing_.replay_wait_sum / timing_.n);
        REXLOG_INFO("[native]   avg acquire {:.2f} submit {:.2f} present {:.2f} idle {:.2f} ms; per frame {:.0f} "
                    "render passes ({:.0f} load clears; not: {:.0f} in a pass, {:.0f} partial), {:.0f} barriers; submit thread busy {:.2f} ms; GPU frame {:.2f} ms, idle before {:.2f} ms",
                    timing_.acquire_sum / timing_.n, timing_.submit_sum / timing_.n,
                    timing_.present_sum / timing_.n, timing_.idle_sum / timing_.n,
                    double(plume::g_statRenderPasses) / timing_.n, double(plume::g_statLoadClears) / timing_.n,
                    double(plume::g_statClearsInPass) / timing_.n, double(plume::g_statClearsPartial) / timing_.n,
                    double(plume::g_statBarriers) / timing_.n,
                    submitter_.busy_us.exchange(0) / 1000.0 / timing_.n,
                    timing_.gpu_frames ? timing_.gpu_frame_sum / timing_.gpu_frames : 0.0,
                    timing_.gpu_frames ? timing_.gpu_gap_sum / timing_.gpu_frames : 0.0);
        plume::g_statRenderPasses = plume::g_statBarriers = plume::g_statLoadClears = 0;
        plume::g_statClearsInPass = plume::g_statClearsPartial = 0;
        timing_ = {};
      }
    }
  }

  // --gtav_native_ab=name=a|b: flips cvar `name` between a and b every 60 presented frames and
  // logs per-setting averages every 1200 frames (both settings see the same scenes; the first 8
  // frames after a flip are not counted).
  struct AbStats {
    double interval = 0, record = 0, gpu = 0;
    uint32_t n = 0, gpu_n = 0;
  };
  AbStats ab_[2];
  int ab_phase_ = -1;  // -1: off or warming up
  int ab_slot_phase_[Backend::kFramesInFlight] = {-1};  // FIF=1 on G350: only {-1} (size-agnostic fill would need both)
  std::string ab_spec_, ab_name_, ab_values_[2];
  std::chrono::steady_clock::time_point ab_last_;
  uint64_t ab_frames_ = 0;
  double last_record_ms_ = 0;
  void AbStep(uint64_t presented) {
    std::string spec = REXCVAR_GET(gtav_native_ab);
    if (spec != ab_spec_) {
      if (!ab_name_.empty()) rex::cvar::SetFlagByName(ab_name_, ab_values_[0]);
      ab_spec_ = spec;
      ab_name_.clear();
      ab_[0] = ab_[1] = {};
      ab_frames_ = 0;
      auto eq = spec.find('='), bar = spec.find('|');
      if (eq != std::string::npos && bar != std::string::npos && bar > eq) {
        ab_name_ = spec.substr(0, eq);
        ab_values_[0] = spec.substr(eq + 1, bar - eq - 1);
        ab_values_[1] = spec.substr(bar + 1);
        REXLOG_INFO("[native] A/B {}: {} | {}", ab_name_, ab_values_[0], ab_values_[1]);
      }
    }
    ab_phase_ = -1;
    if (ab_name_.empty()) return;
    uint64_t k = ab_frames_++;
    int phase = int((k / 60) & 1);
    if (k % 60 == 0) rex::cvar::SetFlagByName(ab_name_, ab_values_[phase]);
    if (k % 60 >= 8) ab_phase_ = phase;
  }
  void AbRecord(uint64_t presented) {
    auto now = std::chrono::steady_clock::now();
    if (ab_phase_ >= 0) {
      auto& a = ab_[ab_phase_];
      a.interval += std::chrono::duration<double, std::milli>(now - ab_last_).count();
      a.record += last_record_ms_;
      a.n++;
    }
    ab_last_ = now;
    if (!ab_name_.empty() && ab_frames_ % 1200 == 0 && ab_[0].n && ab_[1].n) {
      auto line = [](const AbStats& a) {
        return fmt::format("{:.1f} fps (frame {:.2f} ms, record {:.2f}, GPU {:.2f})", 1000.0 * a.n / a.interval,
                           a.interval / a.n, a.record / a.n, a.gpu_n ? a.gpu / a.gpu_n : 0.0);
      };
      REXLOG_INFO("[native] A/B {} = {}: {} | = {}: {}", ab_name_, ab_values_[0], line(ab_[0]), ab_values_[1],
                  line(ab_[1]));
      ab_[0] = ab_[1] = {};
    }
  }

  static inline std::atomic<bool> key_dump_{false}, key_shot_{false};  // F9 / F10 (window thread)
  static inline std::atomic<bool> key_replay_{false};                   // F8
  std::string readback_restore_;  // readback_resolve to restore after a shadow-mode F9 dump
  uint64_t readback_restore_at_ = 0;
  uint64_t native_dump_at_ = 0;  // guest frame to dump (F9; delayed in shadow mode)
  std::chrono::steady_clock::time_point last_present_{}, last_cache_save_{};
  uint32_t pipelines_since_save_ = 0;
  std::mutex mutex_;
  std::condition_variable cv_, space_cv_;  // frame queued / queue has room
  std::deque<FramePacket> queue_;
  std::vector<FramePacket> spare_;  // presented/dropped packets, emptied, for TakeSpare
  std::atomic<bool> started_{false}, failed_{false}, ready_{false};
  std::atomic<uint64_t> last_noted_{0}, render_frame_{0};
  std::atomic<int> render_state_{0};
  std::mutex swap_mutex_, recorded_mutex_;
  std::condition_variable recorded_cv_;
  std::deque<uint64_t> guest_swaps_;
  uint64_t recorded_through_ = 0;  // guest frames below this have been recorded
  struct SwapWaitStats {
    uint32_t swaps = 0, waits = 0, timeouts = 0;
    double ms_sum = 0, ms_max = 0;
  } swap_wait_stats_;  // command processor thread only
  std::atomic<uint64_t> dropped_{0};
  std::chrono::steady_clock::time_point fps_since_ = std::chrono::steady_clock::now();
  uint32_t fps_frames_ = 0, fps_value_ = 0;
  bool vsync_ = true;  // the swap chain's current setting (the menu changes the cvar)
  struct Timing {  // render thread, per 300 presented frames
    double record_sum = 0, record_max = 0, gpu_sum = 0, gpu_max = 0;
    double gpu_frame_sum = 0, gpu_gap_sum = 0;
    uint32_t gpu_frames = 0;
    double acquire_sum = 0, submit_sum = 0, present_sum = 0, idle_sum = 0;
    double replay_wait_sum = 0;  // --gtav_native_record_thread: the render thread waited for the replay
    uint32_t n = 0;
    void Add(double record, double gpu) {
      record_sum += record, gpu_sum += gpu, n++;
      record_max = std::max(record_max, record), gpu_max = std::max(gpu_max, gpu);
    }
  } timing_;
  std::thread thread_;

#ifdef _WIN32
  HWND window_ = nullptr;
  std::thread window_thread_;
#else
  SDL_Window* window_ = nullptr;
#ifdef __APPLE__
  SDL_MetalView metal_view_ = nullptr;
  plume::RenderWindow render_window_ = {};
  static inline std::atomic<bool> ios_background_{false}, ios_drained_{false};
#elif defined(__ANDROID__)
  plume::RenderWindow render_window_ = nullptr;  // ANativeWindow* of SDLActivity's surface
#endif
#endif
  std::unique_ptr<plume::RenderInterface> interface_;
  std::unique_ptr<plume::RenderDevice> device_;
  std::unique_ptr<plume::RenderCommandQueue> queue_cmd_, present_queue_;
  std::unique_ptr<plume::RenderSwapChain> swapchain_;
  std::unique_ptr<plume::RenderCommandList> lists_[Backend::kFramesInFlight];
  std::unique_ptr<DeferredCommandList> deferred_;  // --gtav_native_record_thread
  std::unique_ptr<plume::RenderCommandList> present_lists_[Backend::kFramesInFlight];  // window copy
  std::unique_ptr<plume::RenderCommandFence> fences_[Backend::kFramesInFlight];
  std::unique_ptr<plume::RenderQueryPool> gpu_times_[Backend::kFramesInFlight];  // main list start / end
  bool gpu_timed_[Backend::kFramesInFlight] = {};
  uint64_t last_gpu_end_ = 0;
  std::unique_ptr<plume::RenderCommandSemaphore> acquires_[Backend::kFramesInFlight];
  bool in_flight_[Backend::kFramesInFlight] = {};
  uint32_t slot_ = 0;
  plume::RenderCommandList* list_ = nullptr;  // the slot being recorded
  std::vector<std::unique_ptr<plume::RenderCommandSemaphore>> release_;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> framebuffers_;

  Backend backend_;
  // Screenshot size. 1280x720 crashes the Mali blob: one 1280x720 copyTextureRegion returns
  // DEVICE_LOST on this driver (the same defect that forces tiled writebacks). GTAV_NATIVE_SHOT_SIZE
  // (e.g. 128) picks a small capture; a tiled copy would be the full-resolution fix.
  uint32_t shot_w_ = 1280, shot_h_ = 720;
  std::string preferred_device_;   // device name match used by createDevice (also on re-creation)
  bool recreating_ = false;        // a lost device is being replaced
  std::atomic<bool> device_lost_requested_{false};  // a submit worker saw the loss latch
  std::atomic<uint64_t> frame_progress_{0};         // watchdog: frames started
  std::atomic<uint64_t> last_progress_ns_{0};       // watchdog: when the last frame started

  // A render thread blocked inside a lost Mali driver call cannot recover and the board then hangs
  // hard (power cycle needed). A thread that only reads two atomics can at least end the process:
  // the launcher sees it exit, the console stays alive, and the log says why.
  void StartWatchdog() {
    static bool started = false;
    if (started) return;  // once per process (a re-created device must not start another thread)
    started = true;
    const char* e = std::getenv("GTAV_NATIVE_WATCHDOG_SECS");
    const uint64_t limit = uint64_t(e ? std::max(30, std::atoi(e)) : 300) * 1000000000ull;
    std::thread([this, limit] {
      PinToBigCores();
      uint64_t seen = 0;
      for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        const uint64_t now = frame_progress_.load(std::memory_order_acquire);
        if (now != seen) {
          seen = now;
          continue;
        }
        const uint64_t stamp = last_progress_ns_.load(std::memory_order_acquire);
        if (stamp == 0) continue;
        const uint64_t idle = NowNs() - stamp;
        if (idle <= limit) continue;
        REXLOG_ERROR("[native] watchdog: no frame for {} s (render thread stuck in the driver); "
                     "stopping instead of hanging the console",
                     idle / 1000000000ull);
        std::fflush(nullptr);
        _exit(95);
      }
    }).detach();
  }
  static constexpr uint32_t kShotW = 1280, kShotH = 720;
  // Flicker catcher (--gtav_native_flicker_catch).
  std::unique_ptr<plume::RenderTexture> flick_tex_;
  std::unique_ptr<plume::RenderFramebuffer> flick_fb_;
  std::unique_ptr<plume::RenderBuffer> flick_rb_[Backend::kFramesInFlight];
  uint64_t flick_index_[Backend::kFramesInFlight] = {};
  bool flick_pending_[Backend::kFramesInFlight] = {};
  std::vector<uint8_t> flick_hist_grid_[2], flick_hist_rgb_[2];
  uint64_t flick_hist_index_[2] = {};
  uint32_t flick_hist_n_ = 0, flick_count_ = 0, flick_saved_ = 0;
  std::string flick_stats_[Backend::kFramesInFlight];
  std::vector<Backend::DrawNote> flick_notes_[Backend::kFramesInFlight], flick_hist_notes_[2];
  struct ReplayFrame {
    uint64_t index;
    std::vector<uint8_t> rgb;
    std::string stats;
  };
  static constexpr size_t kReplayFrames = 90;
  std::deque<ReplayFrame> replay_;
  plume::RenderTexture* swap_target_ = nullptr;
  uint32_t swap_image_ = 0;
  std::unique_ptr<plume::RenderBuffer> readback_;
  std::unique_ptr<plume::RenderTexture> shot_tex_;
  std::unique_ptr<plume::RenderFramebuffer> shot_fb_;
  bool backend_ok_ = false;
  std::unordered_map<uint64_t, bool> have_shader_;
  uint64_t have_shader_generation_ = 0;
  std::set<uint64_t> logged_missing_;
  uint32_t logged_bad_ib_ = 0;
  uint64_t last_validated_ = 0;
  int logged_layouts_ = 0;
};

Renderer g_renderer;


}  // namespace

bool Active() { return REXCVAR_GET(gtav_native) != "off"; }

void Submit(FramePacket&& frame) { g_renderer.Submit(std::move(frame)); }

void NoteGuestSwap(uint64_t frame_index) { g_renderer.NoteGuestSwap(frame_index); }

FramePacket TakeSpare() { return g_renderer.TakeSpare(); }

}  // namespace gtav::native

// Looked up by the SDK's D3D12 and Vulkan command processors (gpu_skip_rendering) and called at
// every swap they execute; see Renderer::NoteGuestSwap.
#ifdef _WIN32
#define GTAV_EXPORT __declspec(dllexport)
#else
#define GTAV_EXPORT __attribute__((visibility("default")))  // exported by the link options
#endif
extern "C" GTAV_EXPORT void rex_skip_rendering_swap(uint64_t swap_index) {
  static uint64_t entries = 0;
  if (entries < 8) REXLOG_INFO("[native] rex_skip_rendering_swap enter {}", swap_index);
  gtav::native::g_renderer.WaitForGuestSwap();
  if (entries++ < 8) REXLOG_INFO("[native] rex_skip_rendering_swap return {}", swap_index);
}
