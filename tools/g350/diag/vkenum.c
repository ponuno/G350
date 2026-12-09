// Enumerate the Mali device's supported Vulkan extensions, features and memory heaps.
// Built with VK_NO_PROTOTYPES and dlopen so it runs without link-time Vulkan stubs.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void) {
  void* lib = dlopen("libvulkan.so.1", RTLD_NOW);
  if (!lib) { printf("dlopen failed: %s\n", dlerror()); return 1; }
  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
  if (!gipa) { printf("no vkGetInstanceProcAddr\n"); return 1; }

  PFN_vkCreateInstance create = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
  PFN_vkEnumerateInstanceExtensionProperties iext =
      (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
  VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_1;
  const char* iexts[1] = {"VK_KHR_external_memory_capabilities"};
  VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  ici.enabledExtensionCount = 1;
  ici.ppEnabledExtensionNames = iexts;
  VkInstance inst = VK_NULL_HANDLE;
  if (create(&ici, NULL, &inst) != VK_SUCCESS) {
    ici.enabledExtensionCount = 0;
    if (create(&ici, NULL, &inst) != VK_SUCCESS) { printf("instance failed\n"); return 1; }
  }
  PFN_vkEnumeratePhysicalDevices epd = (PFN_vkEnumeratePhysicalDevices)gipa(inst, "vkEnumeratePhysicalDevices");
  PFN_vkGetPhysicalDeviceProperties gpp =
      (PFN_vkGetPhysicalDeviceProperties)gipa(inst, "vkGetPhysicalDeviceProperties");
  PFN_vkEnumerateDeviceExtensionProperties edep =
      (PFN_vkEnumerateDeviceExtensionProperties)gipa(inst, "vkEnumerateDeviceExtensionProperties");
  PFN_vkGetPhysicalDeviceFeatures2 gpf2 =
      (PFN_vkGetPhysicalDeviceFeatures2)gipa(inst, "vkGetPhysicalDeviceFeatures2");
  PFN_vkGetPhysicalDeviceMemoryProperties gpmp =
      (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(inst, "vkGetPhysicalDeviceMemoryProperties");

  uint32_t n = 0;
  epd(inst, &n, NULL);
  VkPhysicalDevice devs[4];
  if (n > 4) n = 4;
  epd(inst, &n, devs);
  for (uint32_t i = 0; i < n; i++) {
    VkPhysicalDeviceProperties p;
    gpp(devs[i], &p);
    printf("device %u: %s (driver %s, api %u.%u.%u)\n", i, p.deviceName, p.driverVersion ? "vendor" : "?",
           VK_VERSION_MAJOR(p.apiVersion), VK_VERSION_MINOR(p.apiVersion), VK_VERSION_PATCH(p.apiVersion));
    printf("  limits: maxImage2D %u, maxStorageBufferRange %u, minStorageBufferOffsetAlignment %llu\n",
           p.limits.maxImageDimension2D, p.limits.maxStorageBufferRange,
           (unsigned long long)p.limits.minStorageBufferOffsetAlignment);
    uint32_t en = 0;
    edep(devs[i], NULL, &en, NULL);
    VkExtensionProperties* ex = malloc(sizeof(VkExtensionProperties) * (en ? en : 1));
    if (en) edep(devs[i], NULL, &en, ex);
    printf("  device extensions (%u):\n", en);
    for (uint32_t e = 0; e < en; e++) printf("    %s\n", ex[e].extensionName);
    free(ex);
    VkPhysicalDeviceFeatures2 f2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceBufferDeviceAddressFeatures bda = {
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES};
    VkPhysicalDeviceVulkan12Features v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f2.pNext = &bda;
    bda.pNext = &v12;
    if (gpf2) gpf2(devs[i], &f2);
    printf("  features: sparseBinding=%d sparseResidencyBuffer=%d bufferDeviceAddress=%d\n",
           f2.features.sparseBinding, f2.features.sparseResidencyBuffer, bda.bufferDeviceAddress);
    VkPhysicalDeviceMemoryProperties mp;
    gpmp(devs[i], &mp);
    for (uint32_t h = 0; h < mp.memoryHeapCount; h++)
      printf("  heap %u: %.0f MB flags %X\n", h, mp.memoryHeaps[h].size / 1048576.0, mp.memoryHeaps[h].flags);
    for (uint32_t t = 0; t < mp.memoryTypeCount; t++)
      printf("  type %u: flags %X heap %u\n", t, mp.memoryTypes[t].propertyFlags, mp.memoryTypes[t].heapIndex);
  }
  return 0;
}
