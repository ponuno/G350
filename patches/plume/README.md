# G350: patched Plume sources

`thirdparty/` is git-ignored, and this port needs a patched Plume. These files are the
versions the tree was built with (2026-12-13); copy them over the vendored copy:

    cp patches/plume/plume_render_interface.h thirdparty/plume/
    cp patches/plume/plume_vulkan.h          thirdparty/plume/
    cp patches/plume/plume_vulkan.cpp        thirdparty/plume/

What is patched (search for "G350"):

* `RenderCommandQueue::isDeviceLost()` (new virtual, false by default) and the Vulkan override of
  it; `VulkanCommandQueue::device_lost_` latches `VK_ERROR_DEVICE_LOST` so the renderer can drop and
  re-create the device instead of submitting into a dead driver (the Mali blob segfaults there).
* `waitForCommandFenceTimeout()` — bounded fence wait (a faulted Mali job never signals its fence).
* `VulkanBuffer::getSize()` (`RenderBuffer::getSize`) — lets the backend verify vertex/index ranges
  against the allocation.
* Vulkan version fallback 1.2 -> 1.1 -> 1.0 when the driver rejects the requested one (Mesa PanVK).
* Descriptor-slot nulling on free (`descriptorSet` writes) — a freed view in a slot segfaults the
  Mali blob inside `vkCmdDraw`.
