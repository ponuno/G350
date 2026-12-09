// Can userspace clean the CPU data cache (dc cvac) so a Mali GPU reading an imported host buffer
// sees fresh CPU writes? Rounds alternate with and without an explicit clean to show the effect.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static void clean_dcache(void* p, size_t len) {
  uintptr_t start = (uintptr_t)p & ~(uintptr_t)63;
  uintptr_t end = ((uintptr_t)p + len + 63) & ~(uintptr_t)63;
  for (uintptr_t a = start; a < end; a += 64) {
    __asm__ __volatile__("dc cvac, %0" ::"r"(a) : "memory");
  }
  __asm__ __volatile__("dsb sy" ::: "memory");
}

int main(void) {
  void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
  PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  const char* iexts[] = {"VK_KHR_get_physical_device_properties2"};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = 1;
  ici.ppEnabledExtensionNames = iexts;
  VkInstance inst;
  if (create(&ici, NULL, &inst) != VK_SUCCESS) { printf("instance failed\n"); return 1; }
#define G(n) PFN_##n n = (PFN_##n)gipa(inst, #n)
  G(vkEnumeratePhysicalDevices); G(vkCreateDevice); G(vkGetDeviceProcAddr);
  G(vkCreateBuffer); G(vkGetBufferMemoryRequirements); G(vkGetPhysicalDeviceMemoryProperties);
  G(vkAllocateMemory); G(vkBindBufferMemory); G(vkGetMemoryHostPointerPropertiesEXT);
  G(vkCreateCommandPool); G(vkAllocateCommandBuffers); G(vkBeginCommandBuffer);
  G(vkEndCommandBuffer); G(vkGetDeviceQueue); G(vkQueueSubmit); G(vkCreateFence);
  G(vkWaitForFences); G(vkMapMemory); G(vkResetFences);
  uint32_t n = 1;
  VkPhysicalDevice dev;
  vkEnumeratePhysicalDevices(inst, &n, &dev);
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  const char* dexts[] = {"VK_EXT_external_memory_host"};
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 1;
  dci.ppEnabledExtensionNames = dexts;
  VkDevice vdev;
  if (vkCreateDevice(dev, &dci, NULL, &vdev) != VK_SUCCESS) { printf("device failed\n"); return 1; }
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(dev, &mp);

  size_t size = 8u << 20;
  void* mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  VkBuffer src;
  vkCreateBuffer(vdev, &bci, NULL, &src);
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(vdev, src, &req);
  VkMemoryHostPointerPropertiesEXT mhp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  vkGetMemoryHostPointerPropertiesEXT(vdev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                      mem, &mhp);
  uint32_t itype = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((req.memoryTypeBits & (1u << i)) && (mhp.memoryTypeBits & (1u << i))) { itype = i; break; }
  VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  imp.pHostPointer = mem;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.pNext = &imp;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = itype;
  VkDeviceMemory sdm;
  if (vkAllocateMemory(vdev, &mai, NULL, &sdm) != VK_SUCCESS) { printf("import failed\n"); return 3; }
  vkBindBufferMemory(vdev, src, sdm, 0);

  size_t chunk = 256u << 10;
  VkBufferCreateInfo dci2 = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  dci2.size = chunk;
  dci2.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer dst;
  vkCreateBuffer(vdev, &dci2, NULL, &dst);
  VkMemoryRequirements dreq;
  vkGetBufferMemoryRequirements(vdev, dst, &dreq);
  uint32_t dtype = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((dreq.memoryTypeBits & (1u << i)) &&
        (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
      dtype = i;
      break;
    }
  VkMemoryAllocateInfo dmai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  dmai.allocationSize = dreq.size;
  dmai.memoryTypeIndex = dtype;
  VkDeviceMemory ddm;
  vkAllocateMemory(vdev, &dmai, NULL, &ddm);
  vkBindBufferMemory(vdev, dst, ddm, 0);

  VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  VkCommandPool pool;
  vkCreateCommandPool(vdev, &cpci, NULL, &pool);
  VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(vdev, &cbai, &cb);
  PFN_vkCmdCopyBuffer cmdCopy = (PFN_vkCmdCopyBuffer)vkGetDeviceProcAddr(vdev, "vkCmdCopyBuffer");
  VkQueue q;
  vkGetDeviceQueue(vdev, 0, 0, &q);
  VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  vkCreateFence(vdev, &fci, NULL, &fence);
  void* mapped = NULL;
  vkMapMemory(vdev, ddm, 0, chunk, 0, &mapped);

  // Warm the destination so the first round is not a page-fault artifact.
  memset((char*)mem + 4096, 0x77, 4096);

  for (int round = 0; round < 8; round++) {
    int do_clean = round & 1;
    size_t off = 4096;
    unsigned char val = (unsigned char)(0x41 + round * 0x13);
    memset((char*)mem + off, val, 4096);
    if (do_clean) clean_dcache((char*)mem + off, 4096);
    VkCommandBufferBeginInfo cbbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vkBeginCommandBuffer(cb, &cbbi);
    VkBufferCopy region = {off, 0, 4096};
    cmdCopy(cb, src, dst, 1, &region);
    vkEndCommandBuffer(cb);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    vkQueueSubmit(q, 1, &si, fence);
    vkWaitForFences(vdev, 1, &fence, VK_TRUE, 10000000000ull);
    vkResetFences(vdev, 1, &fence);
    size_t bad = 0;
    for (int b = 0; b < 4096; b++) bad += (((unsigned char*)mapped)[b] != val);
    printf("round %d %s: %zu of 4096 differ\n", round, do_clean ? "dc cvac" : "no clean", bad);
  }
  return 0;
}
