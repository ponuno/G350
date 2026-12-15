// gtav - native renderer backend: replays a recorded guest frame through Plume.
//
// Render-thread only. Owns the bindless descriptor heaps, the pipeline layout the XenosRecomp
// shaders expect (texture heaps in sets 0-2, samplers in set 3, three buffer addresses as push
// constants), and the caches keyed by guest state: shaders, pipelines, render targets (by EDRAM
// base/format/pitch), resolve targets (by guest address), textures, samplers and vertex/index
// buffers.

#pragma once

#include <plume_render_interface.h>

#include <cstdint>
#include <functional>
#include <vector>
#include <memory>
#include <string>

struct ImDrawData;

namespace gtav::native {

struct FramePacket;

// Tree-orb diagnostic (backend.cpp DiagFor): F11 cycles the mode, logs/diag_mode sets it.
void CycleDiagMode();
void SetDiagMode(uint32_t mode);

class Backend {
 public:
  Backend();
  ~Backend();
  bool Init(plume::RenderDevice* device);
  // Drops every GPU object (device recreation). Init() re-creates them for the new device.
  void Shutdown();
  // Leaks the GPU objects without a driver call (a worker thread is stuck inside the lost driver).
  void Detach();
  // Colour target the last draw wrote (most recent `written` serial) and its descriptor index,
  // transitioned to SHADER_READ for a blit: the screenshot path uses it when the frame has no front
  // buffer because resolves are disabled.
  plume::RenderTexture* LastColorTarget(plume::RenderCommandList* list, uint32_t* descriptor);
  // Metadata about the resolve segment a flush callback is about to submit (GTAV_GR52_SEGMENT_PROFILE).
  struct SegmentInfo {
    uint64_t guest = 0;
    uint32_t id = 0;
    uint32_t draws = 0;
    uint32_t src_format = 0;
    uint32_t dst_format = 0;
    uint32_t width = 0;   // host (scaled) width of the resolve destination
    uint32_t height = 0;
    const char* src_name = "";
    const char* dst_name = "";
    const char* reason = "";
    bool depth = false;
  };
  // Optional: end+submit+wait+begin the list being recorded (G350/Mali flush between segments).
  void SetFlushCallback(std::function<void(plume::RenderCommandList*, const SegmentInfo&)> cb);
  // <name> (e.g. "ps_<HASH>.spv") was in the SPIR-V folder read at start-up (no disk access).
  static bool SpirvListed(const std::string& name);
  // One-line description of the last draw issued (for the device-lost log).
  static const std::string& LastDrawInfo();

  // Records the frame into `list`. Returns the texture holding the guest front buffer (in
  // SHADER_READ layout) and its descriptor index, or nullptr when the frame has none yet.
  plume::RenderTexture* Execute(const FramePacket& frame, plume::RenderCommandList* list,
                                uint32_t* front_descriptor);

  // Frames in flight: the renderer records frame N+1 while the GPU runs frame N. Everything a
  // frame leaves for after its fence (uploads, deferred frees, resolve writebacks) is kept per
  // slot: BeginFrame(slot) before Execute, EndFrame(slot) once the command list is recorded, and
  // FrameComplete(slot) after that slot's fence passed (and before its next BeginFrame).
  static constexpr uint32_t kFramesInFlight = 1;  // G350/Mali: recording N+1 while N executes crashes libmali at vkCmdDraw (descriptor mutation race)
  void BeginFrame(uint32_t slot);
  void EndFrame(uint32_t slot);
  void FrameComplete(uint32_t slot);

  // A frame dump is being recorded (the renderer waits for that frame synchronously).
  bool Dumping() const;
  // Dump the next executed frame (F9 in the native window), like --gtav_native_dump_frame.
  void RequestDump();

  // Counters of the last executed frame, for the hitch log.
  struct FrameStats {
    uint32_t draws, skipped, pipelines_created, textures;
    uint32_t rewritten;  // draws whose guest data changed since the D3D call, drawn without a copy
    double shader_ms, pipeline_ms, texture_ms, resolve_ms;  // time in cache misses / resolves
    double draw_ms;  // inclusive guest Draw wall time when GR52 timing is enabled
    double draw_async_wait_ms, resolve_async_wait_ms;  // forced async hazard waits inside Draw / Resolve
  };
  // Async segment support: backend calls this before mutating a resource that an in-flight GPU
  // segment may still read (the renderer waits for the previous segment's fence when needed).
  void SetAsyncWaitCallback(std::function<void(const char*)> cb);
  FrameStats LastStats() const;

  // One line per draw of the last executed frame, for the glitch inspector (--gtav_native_flicker_catch).
  struct DrawNote {
    uint64_t vs, ps;
    uint32_t rt0, depth, vb, vb_size, stride, ib, start, count, prim;
    int32_t base_vertex;
    uint32_t tex[4];  // base addresses of the first four bound textures
    uint8_t copied, rewritten, skipped, uploads;  // data from a copy / changed since the D3D call / texture uploads
    float vsc[48];  // vertex shader constants c0-c11 (only those the shader reads are captured)
  };
  const std::vector<DrawNote>& LastNotes() const;

  // Frame dump (--gtav_native_dump_frame=N): every resolve of guest frame N is captured right
  // after it executes; WriteDump saves them as PNGs once the frame's fence passed.
  void WriteDump();

  // Draws `descriptor` (a 2D texture in the heap) over the bound framebuffer.
  void Blit(plume::RenderCommandList* list, uint32_t descriptor, plume::RenderFormat target_format);

  // Draws `value` as an on-screen counter with its top-left corner at (x, y).
  void DrawCounter(plume::RenderCommandList* list, uint32_t value, int32_t x, int32_t y, uint32_t scale,
                   plume::RenderFormat target_format);

  // The settings menu's ImGui draw lists over the bound framebuffer (menu.cpp).
  void DrawMenu(plume::RenderCommandList* list, const ImDrawData* data, plume::RenderFormat target_format);

  struct Impl;

 private:
  std::unique_ptr<Impl> impl_;
};

}  // namespace gtav::native
