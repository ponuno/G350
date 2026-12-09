// Verify that a Vulkan buffer imported from a host mmap (VK_EXT_external_memory_host) reads back
// the CPU-written bytes through a GPU copy. If this passes, the port can sample guest memory
// zero-copy instead of copying it into a separate 512 MB buffer.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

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
  G(vkEnumeratePhysicalDevices); G(vkEnumerateDeviceExtensionProperties); G(vkCreateDevice);
  G(vkGetDeviceProcAddr); G(vkCreateBuffer); G(vkGetBufferMemoryRequirements);
  G(vkGetPhysicalDeviceExternalBufferProperties); G(vkGetPhysicalDeviceMemoryProperties);
  G(vkAllocateMemory); G(vkBindBufferMemory); G(vkGetMemoryHostPointerPropertiesEXT);
  G(vkCreateCommandPool); G(vkAllocateCommandBuffers); G(vkBeginCommandBuffer);
  G(vkEndCommandBuffer); G(vkGetDeviceQueue); G(vkQueueSubmit); G(vkCreateFence);
  G(vkWaitForFences); G(vkMapMemory); G(vkUnmapMemory); G(vkResetFences);
  uint32_t n = 1;
  VkPhysicalDevice dev;
  epd_retry:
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

  size_t size = 1u << 20;  // 1 MB
  void* mem = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  for (size_t i = 0; i < size; i++) ((unsigned char*)mem)[i] = (unsigned char)(i * 7 + 3);

  // Imported source buffer over the host mmap.
  VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  VkBuffer src;
  vkCreateBuffer(vdev, &bci, NULL, &src);
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(vdev, src, &req);
  VkMemoryHostPointerPropertiesEXT mhp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  vkGetMemoryHostPointerPropertiesEXT(vdev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, mem, &mhp);
  uint32_t itype = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((req.memoryTypeBits & (1u << i)) && (mhp.memoryTypeBits & (1u << i))) { itype = i; break; }
  if (itype == ~0u) { printf("no import type\n"); return 2; }
  VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  imp.pHostPointer = mem;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.pNext = &imp;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = itype;
  VkDeviceMemory sdm;
  VkResult r = vkAllocateMemory(vdev, &mai, NULL, &sdm);
  if (r != VK_SUCCESS) { printf("src alloc failed %d\n", r); return 3; }
  r = vkBindBufferMemory(vdev, src, sdm, 0);
  if (r != VK_SUCCESS) { printf("src bind failed %d\n", r); return 4; }

  // Destination: regular host-visible buffer.
  VkBufferCreateInfo dci2 = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  dci2.size = size;
  dci2.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  VkBuffer dst;
  vkCreateBuffer(vdev, &dci2, NULL, &dst);
  VkMemoryRequirements dreq;
  vkGetBufferMemoryRequirements(vdev, dst, &dreq);
  uint32_t dtype = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((dreq.memoryTypeBits & (1u << i)) &&
        (mp.memoryTypes[i].propertyFlags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { dtype = i; break; }
  VkMemoryAllocateInfo dmai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  dmai.allocationSize = dreq.size;
  dmai.memoryTypeIndex = dtype;
  VkDeviceMemory ddm;
  r = vkAllocateMemory(vdev, &dmai, NULL, &ddm);
  if (r != VK_SUCCESS) { printf("dst alloc failed %d\n", r); return 5; }
  vkBindBufferMemory(vdev, dst, ddm, 0);

  VkCommandPoolCreateInfo cpci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
  VkCommandPool pool;
  vkCreateCommandPool(vdev, &cpci, NULL, &pool);
  VkCommandBufferAllocateInfo cbai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbai.commandPool = pool;
  cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cbai.commandBufferCount = 1;
  VkCommandBuffer cb;
  vkAllocateCommandBuffers(vdev, &cbai, &cb);
  VkCommandBufferBeginInfo cbbi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cb, &cbbi);
  VkBufferCopy region = {0, 0, size};
  PFN_vkCmdCopyBuffer cmdCopy = (PFN_vkCmdCopyBuffer)vkGetDeviceProcAddr(vdev, "vkCmdCopyBuffer");
  cmdCopy(cb, src, dst, 1, &region);
  vkEndCommandBuffer(cb);
  VkQueue q;
  vkGetDeviceQueue(vdev, 0, 0, &q);
  VkFenceCreateInfo fci = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  VkFence fence;
  vkCreateFence(vdev, &fci, NULL, &fence);
  VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cb;
  vkQueueSubmit(q, 1, &si, fence);
  vkWaitForFences(vdev, 1, &fence, VK_TRUE, 10000000000ull);
  void* mapped = NULL;
  vkMapMemory(vdev, ddm, 0, size, 0, &mapped);
  size_t bad = 0, first = 0;
  for (size_t i = 0; i < size; i++) {
    if (((unsigned char*)mapped)[i] != (unsigned char)(i * 7 + 3)) {
      if (!bad) first = i;
      bad++;
    }
  }
  printf("copy of imported host memory: %zu of %zu bytes differ (first at %zu)\n", bad, size, first);
  printf("first bytes: cpu %02X %02X %02X, gpu %02X %02X %02X\n", ((unsigned char*)mem)[0],
         ((unsigned char*)mem)[1], ((unsigned char*)mem)[2], ((unsigned char*)mapped)[0],
         ((unsigned char*)mapped)[1], ((unsigned char*)mapped)[2]);
  return bad == 0 ? 0 : 6;
}
