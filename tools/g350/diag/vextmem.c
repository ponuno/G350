// Can Mali import a host mmap (the guest memory file) as a Vulkan buffer? That would let the GPU
// read the guest's pages directly instead of a 512 MB copied buffer.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define GET(name) PFN_##name name = (PFN_##name)gipa(inst, #name)

int main(void) {
  void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
  if (!lib) { printf("dlopen: %s\n", dlerror()); return 1; }
  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");

  PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  const char* iexts[] = {"VK_KHR_get_physical_device_properties2"};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = 1;
  ici.ppEnabledExtensionNames = iexts;
  VkInstance inst = VK_NULL_HANDLE;
  if (create(&ici, NULL, &inst) != VK_SUCCESS) { printf("instance failed\n"); return 1; }

  PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
  uint32_t n = 1;
  VkPhysicalDevice dev;
  epd(inst, &n, &dev);
  GET(vkGetPhysicalDeviceFeatures2KHR);
  GET(vkGetPhysicalDeviceProperties2);
  GET(vkEnumerateDeviceExtensionProperties);
  GET(vkCreateDevice);
  GET(vkGetDeviceProcAddr);
  GET(vkCreateBuffer);
  GET(vkGetBufferMemoryRequirements);
  GET(vkGetPhysicalDeviceExternalBufferProperties);
  GET(vkGetPhysicalDeviceMemoryProperties);
  GET(vkAllocateMemory);
  GET(vkBindBufferMemory);
  GET(vkGetMemoryHostPointerPropertiesEXT);

  VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp = {
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
  VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  p2.pNext = &hp;
  vkGetPhysicalDeviceProperties2(dev, &p2);
  printf("minImportedHostPointerAlignment = %llu\n", (unsigned long long)hp.minImportedHostPointerAlignment);

  float prio = 1.0f;
  VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueCount = 1;
  qci.pQueuePriorities = &prio;
  const char* dexts[] = {"VK_EXT_external_memory_host", "VK_KHR_get_memory_requirements2"};
  VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = 2;
  dci.ppEnabledExtensionNames = dexts;
  VkDevice vdev;
  if (vkCreateDevice(dev, &dci, NULL, &vdev) != VK_SUCCESS) { printf("device failed\n"); return 1; }

  size_t align = (size_t)(hp.minImportedHostPointerAlignment ? hp.minImportedHostPointerAlignment : 4096);
  size_t size = 4u << 20;
  void* mem = mmap(NULL, size + align, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) { printf("mmap failed\n"); return 1; }
  memset(mem, 0x5A, size);
  void* ptr = (void*)(((uintptr_t)mem + align - 1) & ~(uintptr_t)(align - 1));

  VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bci.size = size;
  bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  VkBuffer buf;
  if (vkCreateBuffer(vdev, &bci, NULL, &buf) != VK_SUCCESS) { printf("buffer failed\n"); return 1; }
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(vdev, buf, &req);

  VkPhysicalDeviceExternalBufferInfo ebi = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO};
  ebi.usage = bci.usage;
  ebi.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  VkExternalBufferProperties ebp = {VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
  vkGetPhysicalDeviceExternalBufferProperties(dev, &ebi, &ebp);
  printf("external buffer features = %08X (HOST_ALLOCATION importable=%d)\n",
         ebp.externalMemoryProperties.externalMemoryFeatures,
         !!(ebp.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT));

  VkMemoryHostPointerPropertiesEXT mhp = {VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
  VkResult r = vkGetMemoryHostPointerPropertiesEXT(vdev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                  ptr, &mhp);
  printf("vkGetMemoryHostPointerPropertiesEXT = %d, memoryTypeBits = %08X (req %08X)\n", r,
         mhp.memoryTypeBits, req.memoryTypeBits);

  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(dev, &mp);
  uint32_t type = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
    if ((req.memoryTypeBits & (1u << i)) && (mhp.memoryTypeBits & (1u << i))) { type = i; break; }
  printf("selected memory type = %d\n", type);
  if (type == ~0u) { printf("NO compatible memory type -> import impossible\n"); return 2; }

  VkImportMemoryHostPointerInfoEXT imp = {VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT};
  imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
  imp.pHostPointer = ptr;
  VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  mai.pNext = &imp;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = type;
  VkDeviceMemory dm;
  r = vkAllocateMemory(vdev, &mai, NULL, &dm);
  printf("vkAllocateMemory(import) = %d (%s)\n", r, r == VK_SUCCESS ? "OK" : "FAILED");
  if (r != VK_SUCCESS) return 3;
  r = vkBindBufferMemory(vdev, buf, dm, 0);
  printf("vkBindBufferMemory = %d (%s)\n", r, r == VK_SUCCESS ? "OK" : "FAILED");
  return r == VK_SUCCESS ? 0 : 4;
}
