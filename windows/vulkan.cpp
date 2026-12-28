// Loads the Vulkan driver library only when DAN uses the GPU, so a copy of DAN
// with GPU support still starts on a computer without vulkan-1.dll.
#include <windows.h>
#include <vulkan/vulkan.h>

namespace {

HMODULE loader() {
  static HMODULE h = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  return h;
}

template <class F>
F entry(const char *name) {
  HMODULE h = loader();
  return h ? (F)(void *)GetProcAddress(h, name) : nullptr;
}

}  // namespace

extern "C" {

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name) {
  static auto f = entry<PFN_vkGetInstanceProcAddr>("vkGetInstanceProcAddr");
  return f ? f(instance, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetDeviceProcAddr(VkDevice device, const char *name) {
  static auto f = entry<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
  return f ? f(device, name) : nullptr;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2 *features) {
  static auto f = entry<PFN_vkGetPhysicalDeviceFeatures2>("vkGetPhysicalDeviceFeatures2");
  if (f) f(device, features);
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBuffer(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy *r) {
  static auto f = entry<PFN_vkCmdCopyBuffer>("vkCmdCopyBuffer");
  if (f) f(cmd, src, dst, n, r);
}

VKAPI_ATTR void VKAPI_CALL vkCmdFillBuffer(VkCommandBuffer cmd, VkBuffer dst, VkDeviceSize off, VkDeviceSize size, uint32_t data) {
  static auto f = entry<PFN_vkCmdFillBuffer>("vkCmdFillBuffer");
  if (f) f(cmd, dst, off, size, data);
}

}  // extern "C"
