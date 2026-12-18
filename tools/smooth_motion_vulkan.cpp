// Real Win32 Vulkan swapchain; final native presents validate live Off/On.
#include "smooth_motion/runtime.hpp"
#include "testing/smooth_motion_frames.hpp"
#include "testing/check.hpp"
#include <vulkan/vulkan.h>
#include "smooth_motion_vk_load.hpp"
#include <MinHook.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <thread>
#include <vector>
using nexus::smooth_motion::Api;
using nexus::smooth_motion::Mode;
namespace {
std::atomic<unsigned> outputs{0};
std::atomic<unsigned> validation_errors{0};
VkBool32 VKAPI_CALL Debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
                         const VkDebugUtilsMessengerCallbackDataEXT* data, void*) {
  if(severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ++validation_errors;
  std::fprintf(stderr,"%s\n",data->pMessage);
  return VK_FALSE;
}
PFN_vkQueuePresentKHR original = nullptr;
VkResult VKAPI_CALL CountPresent(VkQueue queue, const VkPresentInfoKHR* info) {
  const auto result = original(queue, info);
  if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR) outputs += info->swapchainCount;
  return result;
}
using nexus::testing::Check;
void Vk(VkResult result) { if(result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) throw std::runtime_error("VkResult " + std::to_string(result)); }
template<class T> T Read(void* object, size_t offset) {
  T value{}; SIZE_T got=0;
  Check(ReadProcessMemory(GetCurrentProcess(),static_cast<unsigned char*>(object)+offset,&value,sizeof(value),&got) && got==sizeof(value),"unreadable driver field");
  return value;
}
bool running=true;
LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  if(msg==WM_CLOSE) { running=false; return 0; }
  return DefWindowProcW(hwnd,msg,wp,lp);
}
}
int wmain(int argc, wchar_t** argv) {
  bool passthrough=false, validation=false, uncapped=false, gpu_acquire=false;
  unsigned work=0,cpu_us=0,pipeline=1;
  for(int i=1;i<argc;++i) { std::wstring arg=argv[i];
    if(arg==L"--baseline" || arg==L"--passthrough") passthrough=true;
    else if(arg==L"--validation") validation=true;
    else if(arg==L"--uncapped") uncapped=true;
    else if(arg==L"--gpu-acquire") gpu_acquire=true;
    else if(arg.starts_with(L"--work=")) work=std::stoul(arg.substr(7));
    else if(arg.starts_with(L"--cpu=")) cpu_us=std::stoul(arg.substr(6));
    else if(arg.starts_with(L"--pipeline=")) pipeline=std::stoul(arg.substr(11));
    else return 2;
  }
  Check(pipeline>=1 && pipeline<=8,"pipeline range");
  std::string stem="smooth-motion-vulkan";
  if(passthrough) stem+="-passthrough";
  if(validation) stem+="-validation";
  std::ofstream log(stem+".log");
  auto report=[&](const std::string& s) { std::puts(s.c_str()); std::fflush(stdout); log<<s<<std::endl; };
  try {
    HMODULE loader=LoadLibraryW(L"vulkan-1.dll"); Check(loader!=nullptr,"Vulkan loader unavailable");
    const auto gi=reinterpret_cast<PFN_vkGetInstanceProcAddr>(GetProcAddress(loader,"vkGetInstanceProcAddr")); Check(gi!=nullptr,"gipa missing");
    auto app=GetModuleHandleW(nullptr);
    WNDCLASSW wc{}; wc.lpfnWndProc=Proc; wc.hInstance=app; wc.lpszClassName=L"NexusSmoothMotionVulkan"; RegisterClassW(&wc);
    HWND hwnd=CreateWindowW(wc.lpszClassName,L"Nexus Vulkan Smooth Motion: Off/On/Off/On",WS_OVERLAPPEDWINDOW,80,80,1000,740,nullptr,nullptr,app,nullptr);
    Check(hwnd!=nullptr,"create window"); ShowWindow(hwnd,SW_SHOW);
    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO}; ai.pApplicationName="Nexus Smooth Motion Vulkan"; ai.apiVersion=VK_API_VERSION_1_3;
    const char* extensions[]={VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_WIN32_SURFACE_EXTENSION_NAME,VK_EXT_DEBUG_UTILS_EXTENSION_NAME,VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME};
    const char* layers[]={"VK_LAYER_KHRONOS_validation"};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; ici.pApplicationInfo=&ai; ici.enabledExtensionCount=validation?4:2; ici.ppEnabledExtensionNames=extensions;
    const VkValidationFeatureDisableEXT disable=VK_VALIDATION_FEATURE_DISABLE_UNIQUE_HANDLES_EXT;
    VkValidationFeaturesEXT features{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT}; features.disabledValidationFeatureCount=1; features.pDisabledValidationFeatures=&disable;
    const VkValidationFeatureEnableEXT sync_validation=VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT;
    features.enabledValidationFeatureCount=1; features.pEnabledValidationFeatures=&sync_validation;
    if(validation) ici.pNext=&features;
    ici.enabledLayerCount=validation?1:0; ici.ppEnabledLayerNames=validation?layers:nullptr;
    VkInstance instance=nullptr;
    Vk(reinterpret_cast<PFN_vkCreateInstance>(gi(nullptr,"vkCreateInstance"))(&ici,nullptr,&instance));
#define I(name) const auto name=reinterpret_cast<PFN_##name>(gi(instance,#name)); Check(name!=nullptr,#name)
    I(vkEnumeratePhysicalDevices); I(vkGetPhysicalDeviceProperties); I(vkGetPhysicalDeviceQueueFamilyProperties); I(vkGetPhysicalDeviceSurfaceSupportKHR);
    I(vkCreateWin32SurfaceKHR); I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR); I(vkGetPhysicalDeviceSurfaceFormatsKHR); I(vkCreateDevice); I(vkGetDeviceProcAddr);
    I(vkDestroyInstance); I(vkDestroySurfaceKHR); I(vkGetPhysicalDeviceMemoryProperties); I(vkGetPhysicalDeviceSurfacePresentModesKHR);
    VkDebugUtilsMessengerEXT messenger=nullptr;
    if(validation) {
      VkDebugUtilsMessengerCreateInfoEXT debug{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
      debug.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT;
      debug.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
      debug.pfnUserCallback=&Debug;
      Vk(reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(gi(instance,"vkCreateDebugUtilsMessengerEXT"))(instance,&debug,nullptr,&messenger));
    }
    VkWin32SurfaceCreateInfoKHR sci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR}; sci.hinstance=app; sci.hwnd=hwnd;
    VkSurfaceKHR surface=nullptr; Vk(vkCreateWin32SurfaceKHR(instance,&sci,nullptr,&surface));
    uint32_t count=0; Vk(vkEnumeratePhysicalDevices(instance,&count,nullptr)); std::vector<VkPhysicalDevice> physicals(count); Vk(vkEnumeratePhysicalDevices(instance,&count,physicals.data()));
    VkPhysicalDevice physical=nullptr;
    for(auto p:physicals) { VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(p,&props); if(props.vendorID==0x10de) { physical=p; report(props.deviceName); break; } }
    Check(physical!=nullptr,"NVIDIA adapter missing");
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&count,nullptr); std::vector<VkQueueFamilyProperties> families(count); vkGetPhysicalDeviceQueueFamilyProperties(physical,&count,families.data());
    uint32_t family=UINT32_MAX;
    for(uint32_t i=0;i<count;++i) { VkBool32 support=0; Vk(vkGetPhysicalDeviceSurfaceSupportKHR(physical,i,surface,&support)); if(support && (families[i].queueFlags&VK_QUEUE_GRAPHICS_BIT)) { family=i; break; } }
    Check(family!=UINT32_MAX,"graphics/present queue missing");
    float priority=1;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; qci.queueFamilyIndex=family; qci.queueCount=1; qci.pQueuePriorities=&priority;
    const char* dev_extensions[]={VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; dci.queueCreateInfoCount=1; dci.pQueueCreateInfos=&qci; dci.enabledExtensionCount=1; dci.ppEnabledExtensionNames=dev_extensions;
    VkDevice device=nullptr; Vk(vkCreateDevice(physical,&dci,nullptr,&device));
#define D(name) const auto name=reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device,#name)); Check(name!=nullptr,#name)
    D(vkGetDeviceQueue); D(vkCreateSwapchainKHR); D(vkGetSwapchainImagesKHR); D(vkAcquireNextImageKHR); D(vkQueuePresentKHR);
    D(vkCreateCommandPool); D(vkAllocateCommandBuffers); D(vkResetCommandBuffer); D(vkBeginCommandBuffer); D(vkEndCommandBuffer);
    D(vkCreateFence); D(vkWaitForFences); D(vkResetFences); D(vkCreateSemaphore); D(vkQueueSubmit); D(vkDeviceWaitIdle);
    D(vkCreateImageView); D(vkCreateRenderPass); D(vkCreateFramebuffer); D(vkCmdBeginRenderPass); D(vkCmdEndRenderPass); D(vkCmdClearAttachments);
    D(vkDestroyFramebuffer); D(vkDestroyRenderPass); D(vkDestroyImageView); D(vkDestroySwapchainKHR); D(vkDestroyCommandPool); D(vkDestroyFence); D(vkDestroySemaphore); D(vkDestroyDevice);
    VkQueue queue=nullptr; vkGetDeviceQueue(device,family,0,&queue);
    VkSurfaceCapabilitiesKHR caps{}; Vk(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&caps));
    Vk(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,nullptr)); std::vector<VkSurfaceFormatKHR> formats(count); Vk(vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&count,formats.data()));
    auto format=formats.front(); for(auto f:formats) if(f.format==VK_FORMAT_B8G8R8A8_UNORM) format=f;
    VkSwapchainCreateInfoKHR swci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR}; swci.surface=surface; swci.minImageCount=caps.minImageCount>2?caps.minImageCount:2;
    if(caps.maxImageCount && swci.minImageCount>caps.maxImageCount) swci.minImageCount=caps.maxImageCount;
    swci.imageFormat=format.format; swci.imageColorSpace=format.colorSpace; swci.imageExtent=caps.currentExtent;
    if(swci.imageExtent.width==UINT32_MAX) swci.imageExtent={960,640};
    swci.imageArrayLayers=1; swci.imageUsage=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT; swci.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE;
    swci.preTransform=caps.currentTransform; swci.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; swci.presentMode=VK_PRESENT_MODE_FIFO_KHR; swci.clipped=VK_TRUE;
    if(uncapped) { uint32_t modes_count=0; Vk(vkGetPhysicalDeviceSurfacePresentModesKHR(physical,surface,&modes_count,nullptr));
      std::vector<VkPresentModeKHR> modes(modes_count); Vk(vkGetPhysicalDeviceSurfacePresentModesKHR(physical,surface,&modes_count,modes.data()));
      for(auto mode:modes) if(mode==VK_PRESENT_MODE_IMMEDIATE_KHR) swci.presentMode=mode;
    }
    VkSwapchainKHR swap=nullptr; Vk(vkCreateSwapchainKHR(device,&swci,nullptr,&swap));
    nexus::smooth_motion::Runtime runtime;
    if(!passthrough) {
      if (!GetModuleHandleW(L"NvPresent64.dll")) {
        report("SKIP: NvPresent64.dll is not loaded. Enable Smooth Motion for this executable in the NVIDIA app and restart.");
        return 77;
      }
      if(!runtime.Apply(reinterpret_cast<void*>(swap),Mode::OFF,Api::VULKAN)) throw std::runtime_error(runtime.Status());
      report(runtime.Status());
      void* driver_device=Read<void*>(runtime.Wrapper(reinterpret_cast<void*>(swap)),0x48);
      auto target=Read<void*>(driver_device,0x3c0);
      HMODULE owner=nullptr; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,reinterpret_cast<LPCWSTR>(target),&owner);
      wchar_t path[32768]{}; GetModuleFileNameW(owner,path,32768); report("Native present owner="+std::filesystem::path(path).string());
      Check(owner && owner!=GetModuleHandleW(L"NvPresent64.dll"),"present counter must be below NvPresent");
      auto counter_result=MH_CreateHook(target,reinterpret_cast<void*>(&CountPresent),reinterpret_cast<void**>(&original));
      Check(counter_result==MH_OK && MH_EnableHook(target)==MH_OK,"native present counter hook");
      Vk(vkDeviceWaitIdle(device));
      Check(runtime.Apply(reinterpret_cast<void*>(swap),Mode::DRIVER,Api::VULKAN),"restore driver mode");
      Check(!runtime.Wrapper(reinterpret_cast<void*>(swap)),"driver mode must remove cached override");
      swci.oldSwapchain=swap;
      Vk(vkCreateSwapchainKHR(device,&swci,nullptr,&swap));
      vkDestroySwapchainKHR(device,swci.oldSwapchain,nullptr);
      if(!runtime.Apply(reinterpret_cast<void*>(swap),Mode::OFF,Api::VULKAN)) throw std::runtime_error(runtime.Status());
      report("PASS swapchain replacement and driver-mode cache removal");
    } else Check(!GetModuleHandleW(L"NvPresent64.dll"),"baseline loaded NvPresent");
    Vk(vkGetSwapchainImagesKHR(device,swap,&count,nullptr)); std::vector<VkImage> images(count); Vk(vkGetSwapchainImagesKHR(device,swap,&count,images.data()));
    report("swapchain_images="+std::to_string(count)+" pipeline="+std::to_string(pipeline)+" gpu_acquire="+std::to_string(gpu_acquire));
    std::vector<VkImageView> views(count); std::vector<VkFramebuffer> frames(count); std::vector<VkSemaphore> done(count);
    VkAttachmentDescription attachment{}; attachment.format=format.format; attachment.samples=VK_SAMPLE_COUNT_1_BIT; attachment.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR; attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE; attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE; attachment.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED; attachment.finalLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL}; VkSubpassDescription sub{}; sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS; sub.colorAttachmentCount=1; sub.pColorAttachments=&ref;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO}; rpci.attachmentCount=1; rpci.pAttachments=&attachment; rpci.subpassCount=1; rpci.pSubpasses=&sub;
    VkRenderPass pass=nullptr; Vk(vkCreateRenderPass(device,&rpci,nullptr,&pass));
    VkSemaphoreCreateInfo semci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for(uint32_t i=0;i<count;++i) {
      VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO}; vi.image=images[i]; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=format.format; vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1}; Vk(vkCreateImageView(device,&vi,nullptr,&views[i]));
      VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO}; fi.renderPass=pass; fi.attachmentCount=1; fi.pAttachments=&views[i]; fi.width=swci.imageExtent.width; fi.height=swci.imageExtent.height; fi.layers=1; Vk(vkCreateFramebuffer(device,&fi,nullptr,&frames[i]));
      Vk(vkCreateSemaphore(device,&semci,nullptr,&done[i]));
    }
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}; pci.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT; pci.queueFamilyIndex=family;
    VkCommandPool pool=nullptr; Vk(vkCreateCommandPool(device,&pci,nullptr,&pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO}; cai.commandPool=pool; cai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VkFence acquired=nullptr;
    if(!gpu_acquire) Vk(vkCreateFence(device,&fci,nullptr,&acquired));
    std::vector<VkCommandBuffer> commands(pipeline); std::vector<VkFence> fences(pipeline);
    cai.commandBufferCount=pipeline; Vk(vkAllocateCommandBuffers(device,&cai,commands.data()));
    fci.flags=VK_FENCE_CREATE_SIGNALED_BIT; for(auto& fence:fences) Vk(vkCreateFence(device,&fci,nullptr,&fence));
    SmoothMotionVkLoad load; if(work) load.Initialize(device,physical,vkGetDeviceProcAddr,vkGetPhysicalDeviceMemoryProperties);
    std::vector<VkSemaphore> acquire_ready(pipeline);
    if(gpu_acquire) for(auto& semaphore:acquire_ready) Vk(vkCreateSemaphore(device,&semci,nullptr,&semaphore));
    using Clock=std::chrono::steady_clock; auto start=Clock::now(),next=start,last=start;
    unsigned presents=0; uint64_t frame_number=0; bool passed[5]{}; double present_ms=0;
    std::ofstream csv(stem+".csv"); csv<<"seconds,stage,presents,outputs,status\n";
    report(passthrough?"READY Vulkan passthrough":"READY Vulkan Off/On/Off/On");
    while(running) {
      MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
      double seconds=std::chrono::duration<double>(Clock::now()-start).count(); unsigned stage=static_cast<unsigned>(seconds/5);
      if(seconds >= (passthrough && !work ?2:25)) break;
      if(!passthrough && !runtime.Apply(reinterpret_cast<void*>(swap),stage==4?Mode::DRIVER:stage%2?Mode::ON:Mode::OFF,Api::VULKAN)) throw std::runtime_error(runtime.Status());
      const auto slot=frame_number++%pipeline; const auto command=commands[slot];
      Vk(vkWaitForFences(device,1,&fences[slot],VK_TRUE,10000000000ull)); Vk(vkResetFences(device,1,&fences[slot]));
      auto cpu_start=Clock::now(); while(Clock::now()-cpu_start<std::chrono::microseconds(cpu_us)) YieldProcessor();
      uint32_t index=0;
      auto acquire_result=vkAcquireNextImageKHR(device,swap,10000000000ull,gpu_acquire?acquire_ready[slot]:VK_NULL_HANDLE,gpu_acquire?VK_NULL_HANDLE:acquired,&index);
      if(acquire_result!=VK_SUCCESS && acquire_result!=VK_SUBOPTIMAL_KHR) throw std::runtime_error("acquire frame="+std::to_string(frame_number)+" result="+std::to_string(acquire_result));
      if(!gpu_acquire) {
        auto acquired_result=vkWaitForFences(device,1,&acquired,VK_TRUE,10000000000ull);
        if(acquired_result!=VK_SUCCESS) throw std::runtime_error("acquire fence frame="+std::to_string(frame_number)+" result="+std::to_string(acquired_result));
        Vk(vkResetFences(device,1,&acquired));
      }
      Vk(vkResetCommandBuffer(command,0)); VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}; Vk(vkBeginCommandBuffer(command,&bi));
      if(work) load.Record(command,work);
      VkClearValue bg{}; bg.color={{.03f,.05f,.09f,1}};
      VkRenderPassBeginInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; ri.renderPass=pass; ri.framebuffer=frames[index]; ri.renderArea.extent=swci.imageExtent; ri.clearValueCount=1; ri.pClearValues=&bg;
      vkCmdBeginRenderPass(command,&ri,VK_SUBPASS_CONTENTS_INLINE);
      VkClearAttachment ca{}; ca.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT; ca.colorAttachment=0; ca.clearValue.color={{.2f,.6f,.9f,1}};
      for(int x=-1;x<14;++x) {
        int left=x*96+static_cast<int>(seconds*160)%96; int right=left+40; if(left<0)left=0; if(right>static_cast<int>(swci.imageExtent.width))right=swci.imageExtent.width;
        if(right>left) { VkClearRect r{}; r.rect.offset={left,40}; r.rect.extent={static_cast<uint32_t>(right-left),swci.imageExtent.height-80}; r.layerCount=1; vkCmdClearAttachments(command,1,&ca,1,&r); }
      }
      vkCmdEndRenderPass(command);
      Vk(vkEndCommandBuffer(command));
      VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO}; submit.commandBufferCount=1; submit.pCommandBuffers=&command; submit.signalSemaphoreCount=1; submit.pSignalSemaphores=&done[index];
      const VkPipelineStageFlags acquired_stage=VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
      if(gpu_acquire) { submit.waitSemaphoreCount=1; submit.pWaitSemaphores=&acquire_ready[slot]; submit.pWaitDstStageMask=&acquired_stage; }
      Vk(vkQueueSubmit(queue,1,&submit,fences[slot]));
      const auto before_present=Clock::now();
      VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR}; pi.waitSemaphoreCount=1; pi.pWaitSemaphores=&done[index]; pi.swapchainCount=1; pi.pSwapchains=&swap; pi.pImageIndices=&index; Vk(vkQueuePresentKHR(queue,&pi));
      present_ms+=std::chrono::duration<double,std::milli>(Clock::now()-before_present).count(); ++presents;
      auto now=Clock::now(); if(now-last>=std::chrono::seconds(1)) {
        const auto count_out=outputs.exchange(0);
        report("stage="+std::to_string(stage)+" presents="+std::to_string(presents)+" outputs="+(passthrough?"n/a":std::to_string(count_out))+" "+runtime.Status());
        report("app_fps="+std::to_string(presents/std::chrono::duration<double>(now-last).count())+" present_ms="+std::to_string(present_ms/presents)+" baseline="+std::to_string(passthrough));
        csv<<seconds<<','<<stage<<','<<presents<<','<<(passthrough?"":std::to_string(count_out))<<','<<runtime.Status()<<std::endl;
        if(!passthrough && nexus::testing::SmoothMotionSample(seconds,stage,presents,count_out,stage%2 || stage==4))
          passed[stage]=true;
        presents=0; present_ms=0; last=now;
      }
      if(!uncapped) { next+=std::chrono::microseconds(33333); std::this_thread::sleep_until(next); } if(Clock::now()-next>std::chrono::milliseconds(100)) next=Clock::now();
    }
    Vk(vkDeviceWaitIdle(device)); if(!passthrough) runtime.Forget(reinterpret_cast<void*>(swap));
    if(work) load.Destroy(); for(auto fence:fences) vkDestroyFence(device,fence,nullptr);
    if(gpu_acquire) for(auto semaphore:acquire_ready) vkDestroySemaphore(device,semaphore,nullptr);
    for(uint32_t i=0;i<count;++i) { vkDestroyFramebuffer(device,frames[i],nullptr); vkDestroyImageView(device,views[i],nullptr); }
    if(acquired) vkDestroyFence(device,acquired,nullptr);
    vkDestroyCommandPool(device,pool,nullptr); vkDestroyRenderPass(device,pass,nullptr);
    vkDestroySwapchainKHR(device,swap,nullptr); Vk(vkDeviceWaitIdle(device));
    for(auto semaphore:done) vkDestroySemaphore(device,semaphore,nullptr);
    vkDestroyDevice(device,nullptr); vkDestroySurfaceKHR(instance,surface,nullptr);
    if(messenger) reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(gi(instance,"vkDestroyDebugUtilsMessengerEXT"))(instance,messenger,nullptr);
    vkDestroyInstance(instance,nullptr); DestroyWindow(hwnd);
    const bool ok=(passthrough ? frame_number>0 && !GetModuleHandleW(L"NvPresent64.dll") : passed[0]&&passed[1]&&passed[2]&&passed[3]&&passed[4]) && validation_errors==0;
    report(validation?"validation errors="+std::to_string(validation_errors.load()):"validation disabled");
    report(passthrough?"RESULT baseline="+std::to_string(ok):"RESULT off="+std::to_string(passed[0])+" on="+std::to_string(passed[1])+" off_again="+std::to_string(passed[2])+" reenable="+std::to_string(passed[3])+" driver="+std::to_string(passed[4]));
    ExitProcess(ok?0:10);
  } catch(const std::exception& e) { report(e.what()); ExitProcess(11); }
}
