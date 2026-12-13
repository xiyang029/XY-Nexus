// Exercise the real adapter without loading or patching a driver DLL.
#include "smooth_motion/drs.hpp"
#include "addon/smooth_motion_profile.hpp"
#include "testing/check.hpp"
#include <iostream>
#include <vector>
#include <cstring>
namespace {
using uplift::smooth_motion::Mode;
using uplift::testing::Check;

struct BackupStore final : uplift::ui::ConfigStore {
  std::string saved;
  unsigned writes = 0;
  std::optional<std::string> Get(std::string_view) const override { return saved; }
  void Set(std::string_view, std::string_view value) override { saved = value; ++writes; }
};

void TestProfileSync(const std::filesystem::path& game) {
  using namespace std::chrono_literals;
  static std::promise<void> started, resume;
  static std::vector<Mode> calls;
  BackupStore config;
  uplift::addon::SmoothMotionProfile profile([](const std::filesystem::path&, Mode mode, std::string& backup) {
    calls.push_back(mode);
    if (mode == Mode::ON) {
      started.set_value();
      if (resume.get_future().wait_for(5s) != std::future_status::ready) return -2;
      backup = "0:3";
    } else if (mode == Mode::DRIVER) {
      if (backup != "0:3") return -3;
      backup.clear();
    } else if (calls.size() == 3) {
      backup = "discard";
      return -4;
    } else {
      backup = "1:7";
    }
    return 0;
  });
  profile.Request(game, Mode::DRIVER, config);
  Check(!profile.Pending(), "unmanaged Driver launched a worker");
  profile.Request(game, Mode::ON, config);
  Check(started.get_future().wait_for(5s) == std::future_status::ready, "DRS worker never ran");
  Check(!profile.Poll(game, config), "unfinished DRS job reported completion");
  profile.Request(game, Mode::OFF, config);
  profile.Request(game, Mode::DRIVER, config);
  Check(profile.Pending() && config.writes == 0, "pending save blocked or modified config prematurely");
  resume.set_value();
  profile.Drain(game, config);
  Check(!profile.Error() && calls == std::vector{Mode::ON, Mode::DRIVER} && config.writes == 2 && config.saved.empty(),
        "rapid toggles lost the original backup or applied a stale mode");
  profile.Request(game, Mode::OFF, config);
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (profile.Pending() && std::chrono::steady_clock::now() < deadline) {
    profile.Poll(game, config);
    Sleep(1);
  }
  Check(!profile.Pending() && profile.Error() == -4 && config.writes == 2, "failed save lost its error or changed backup");
  Check(!profile.Poll(game, config), "idle polling repeated a completed DRS job");
  profile.Request(game, Mode::OFF, config);
  profile.Drain(game, config);
  profile.Request(game, Mode::OFF, config);
  Check(!profile.Pending() && !profile.Error() && calls.size() == 4 && config.saved == "1:7", "retry or deduplication failed");
}

unsigned memory_reads = 0;
BOOL WINAPI CountRead(HANDLE process, LPCVOID address, LPVOID buffer, SIZE_T size, SIZE_T* read) {
  ++memory_reads;
  return ReadProcessMemory(process, address, buffer, size, read);
}
unsigned copy_wait_calls = 0, present_loop_calls = 0;
bool skip_seen = false;
bool CopyWait(void*) { ++copy_wait_calls; return true; }
unsigned queue_wait_calls = 0;
void* queue_wait_source = nullptr;
void* queue_wait_queue = nullptr;
bool queue_wait_future = true, queue_wait_result = true;
bool QueueWait(void* source, void* queue, bool future) {
  ++queue_wait_calls; queue_wait_source=source; queue_wait_queue=queue; queue_wait_future=future;
  return queue_wait_result;
}
}
#define ReadProcessMemory CountRead
#include "smooth_motion/runtime.cpp"
#undef ReadProcessMemory
namespace uplift::smooth_motion {
struct RuntimeTestAccess {
  static void Bind(Runtime& runtime, void* memory) { runtime.module_ = static_cast<HMODULE>(memory); }
  static void* Find(const Runtime& runtime, void* chain, Api api) { return runtime.FindWrapper(chain, api); }
  static void Expire(Runtime& runtime, void* chain) { runtime.retries_.at(chain).after = {}; }
  static void Track(Runtime& runtime, void* chain, void* wrapper, void* feature) {
    runtime.chains_.emplace(chain, Runtime::Chain{wrapper, feature});
  }
};
}
int main() {
  using namespace uplift::smooth_motion;
  try {
    std::string snapshot;
    Check(SyncProfile({}, Mode::DRIVER, snapshot) == 0, "unmanaged Driver should skip NVAPI");
    const std::filesystem::path game = L"C:/Games/Example.exe";
    TestProfileSync(game);
    Check(BackupKey(game) == BackupKey(L"c:/games/example.exe"), "case changed backup key");
    Check(BackupKey(game) != BackupKey(L"C:/Games/Other.exe"), "shared backup key");
    snapshot = "broken";
    Check(SyncProfile(game, Mode::DRIVER, snapshot) != 0 && snapshot == "broken",
          "malformed backup accepted or lost");
    {
      std::array<uintptr_t, 2> pacer{};
      std::array<unsigned char, 96> frames{};
      std::vector<unsigned char> wrapper(0x16f0);
      unsigned count = 1;
      std::memcpy(frames.data(), &count, sizeof(count));
      pacer[0] = reinterpret_cast<uintptr_t>(frames.data());
      pacer[1] = pacer[0] + frames.size();
      void* queue = pacer.data();
      std::memcpy(wrapper.data()+0x16e8, &queue, sizeof(queue));
      Check(!QueuedOffApi(pacer.data(), false, wrapper.data(), 0, queue), "uncontrolled wrapper bypassed copy wait");
      disabled_wrappers.emplace(wrapper.data(), Api::DX12);
      Check(QueuedOffApi(pacer.data(), false, wrapper.data(), 0, queue) == Api::DX12, "controlled DX12 Off did not allow queued presentation");
      Check(!QueuedOffApi(pacer.data(), true, wrapper.data(), 0, queue), "async worker bypassed copy wait");
      Check(!QueuedOffApi(pacer.data(), false, wrapper.data(), 0, nullptr), "different queue bypassed copy wait");
      Check(!QueuedOffApi(pacer.data(), false, wrapper.data(), 2, queue), "invalid frame index bypassed copy wait");
      ++pacer[1];
      Check(!QueuedOffApi(pacer.data(), false, wrapper.data(), 0, queue), "malformed frame array bypassed copy wait");
      --pacer[1];
      count = 2; std::memcpy(frames.data(), &count, sizeof(count));
      Check(!QueuedOffApi(pacer.data(), false, wrapper.data(), 0, queue), "generated frames bypassed copy wait");
      count = 1; std::memcpy(frames.data(), &count, sizeof(count));
      original_copy_fence_wait = &CopyWait;
      original_present_loop = +[](void*, bool, void*, void*, unsigned, unsigned, void*, unsigned) {
        ++present_loop_calls; skip_seen = off_present.skip_copy_cpu_wait;
        CopyFenceWaitHook(nullptr); // A different caller must retain its resource-reuse wait.
      };
      PresentLoopHook(pacer.data(), false, wrapper.data(), nullptr, 0, 0, queue, 0);
      Check(skip_seen && !off_present.skip_copy_cpu_wait && present_loop_calls == 1, "copy wait scope escaped its Off presentation");
      Check(copy_wait_calls == 1, "resource reuse fence wait was removed");
      Runtime tracked;
      RuntimeTestAccess::Track(tracked, pacer.data(), wrapper.data(), frames.data());
      disabled_features.insert(frames.data());
      tracked.Apply(pacer.data(), Mode::DRIVER, Api::DX12);
      Check(!disabled_features.contains(frames.data()) && !disabled_wrappers.contains(wrapper.data()),
            "driver mode retained controlled Off synchronization");
      skip_seen = true;
      PresentLoopHook(pacer.data(), false, wrapper.data(), nullptr, 0, 0, queue, 0);
      Check(!skip_seen && copy_wait_calls == 2, "On/driver presentation inherited Off bypass");
      std::vector<unsigned char> context(0xd0), vk_wrapper(0x2f00);
      void* context_ptr=context.data();
      std::memcpy(context.data()+0xc8,&queue,sizeof(queue));
      std::memcpy(wrapper.data()+0x1620,&context_ptr,sizeof(context_ptr));
      disabled_wrappers.insert_or_assign(wrapper.data(),Api::DX11);
      Check(QueuedOffApi(pacer.data(),false,wrapper.data(),0,queue) == Api::DX11,"DX11 present context rejected");
      Check(!QueuedOffApi(pacer.data(),false,wrapper.data(),0,wrapper.data()),"DX11 different context accepted");
      disabled_wrappers.erase(wrapper.data());
      std::memcpy(vk_wrapper.data()+0x2988,&queue,sizeof(queue));
      disabled_wrappers.emplace(vk_wrapper.data(),Api::VULKAN);
      Check(QueuedOffApi(pacer.data(),false,vk_wrapper.data(),0,queue) == Api::VULKAN,"Vulkan present queue rejected");
      auto* fence=vk_wrapper.data()+0x28c0; unsigned image=2; void* semaphore=queue;
      std::memcpy(vk_wrapper.data()+0x28b8,&image,sizeof(image));
      Check(!HasVulkanPresentSemaphore(vk_wrapper.data(),fence),"missing Vulkan binary semaphore accepted");
      std::memcpy(vk_wrapper.data()+0x28e0+8*image,&semaphore,sizeof(semaphore));
      Check(HasVulkanPresentSemaphore(vk_wrapper.data(),fence),"Vulkan copy/present binary semaphore rejected");
      Check(!HasVulkanPresentSemaphore(vk_wrapper.data(),vk_wrapper.data()),"unrelated Vulkan fence accepted");
      void* render_queue=context.data();
      std::memcpy(vk_wrapper.data()+0x1fd8,&render_queue,sizeof(render_queue));
      std::array<void*,3> source_table{}; source_table[2]=reinterpret_cast<void*>(&QueueWait);
      void* source=source_table.data();
      Check(!QueueVulkanOffCompletion(vk_wrapper.data(),fence,&source),"unbound native queue wait accepted");
      vulkan_fence_queue_wait=&QueueWait;
      Check(!QueueVulkanOffCompletion(vk_wrapper.data(),fence,nullptr),"missing Vulkan source accepted");
      Check(QueueVulkanOffCompletion(vk_wrapper.data(),fence,&source),"Vulkan native completion wait rejected");
      Check(queue_wait_calls==1 && queue_wait_source==&source && queue_wait_queue==render_queue && !queue_wait_future,
            "Vulkan wait must order current source completion on render queue");
      source_table[2]=nullptr;
      Check(!QueueVulkanOffCompletion(vk_wrapper.data(),fence,&source) && queue_wait_calls==1,"unrecognized source interface accepted");
      source_table[2]=reinterpret_cast<void*>(&QueueWait); queue_wait_result=false;
      Check(!QueueVulkanOffCompletion(vk_wrapper.data(),fence,&source),"failed native wait bypassed CPU fallback");
      queue_wait_result=true;
      original_present_loop=+[](void*,bool,void* wrapper,void* source,unsigned,unsigned,void*,unsigned) {
        Check(off_present.skip_copy_cpu_wait && off_present.vulkan_wrapper==wrapper && off_present.vulkan_source==source,
              "Vulkan native source scope missing");
      };
      PresentLoopHook(pacer.data(),false,vk_wrapper.data(),&source,0,0,queue,0);
      Check(!off_present.skip_copy_cpu_wait && !off_present.vulkan_wrapper && !off_present.vulkan_source,"Vulkan source scope escaped presentation");
      original_present_loop=+[](void*,bool,void*,void*,unsigned,unsigned,void*,unsigned) {
        Check(!off_present.skip_copy_cpu_wait && !off_present.vulkan_wrapper && !off_present.vulkan_source,
              "uncontrolled nested presentation inherited Vulkan Off state");
      };
      off_present={true,vk_wrapper.data(),&source};
      PresentLoopHook(pacer.data(),false,wrapper.data(),nullptr,0,0,queue,0);
      Check(off_present.skip_copy_cpu_wait && off_present.vulkan_wrapper==vk_wrapper.data() && off_present.vulkan_source==&source,
            "nested presentation did not restore outer Vulkan Off state");
      off_present={};
      image=8; std::memcpy(vk_wrapper.data()+0x28b8,&image,sizeof(image));
      Check(!HasVulkanPresentSemaphore(vk_wrapper.data(),fence),"invalid Vulkan image accepted");
      Check(!QueueVulkanOffCompletion(vk_wrapper.data(),fence,&source) && queue_wait_calls==2,"invalid native image queued a wait");
      vulkan_fence_queue_wait=nullptr;
      disabled_wrappers.erase(vk_wrapper.data());
      original_copy_fence_wait = nullptr; original_present_loop = nullptr;
    }
    std::vector<unsigned char> module(0x7667d0 + 0x12c0);
    {
      Runtime runtime; RuntimeTestAccess::Bind(runtime, module.data());
      uintptr_t native[64]{}, wrapper[64]{}, sentinel[6]{}, node[6]{};
      const auto address = [](const void* p) { return reinterpret_cast<uintptr_t>(p); };
      wrapper[0] = address(module.data()) + 0x1f2800;
      sentinel[1] = address(node);
      node[0] = node[2] = address(sentinel);
      node[4] = address(native); node[5] = address(wrapper);
      const auto head = address(sentinel);
      std::memcpy(module.data() + 0x7667d0 + 0x12b0, &head, sizeof(head));
      Check(RuntimeTestAccess::Find(runtime, native, Api::DX12) == wrapper,
            "native DXGI swapchain could not resolve its separately owned wrapper");
      Check(!RuntimeTestAccess::Find(runtime, native, Api::DX11), "map accepted the wrong API vtable");
      uintptr_t proxy[64]{}; proxy[1] = address(wrapper);
      Check(RuntimeTestAccess::Find(runtime, proxy, Api::DX12) == wrapper, "COM proxy fallback lost its wrapper");
      uintptr_t inner[64]{};
      proxy[1] = address(inner); inner[0x1e0 / sizeof(uintptr_t)] = address(native);
      Check(RuntimeTestAccess::Find(runtime, proxy, Api::DX12) == wrapper,
            "nested DXGI proxy did not resolve its native map key");
      std::vector<std::array<uintptr_t, 64>> noise(320);
      for (size_t i = 0; i < 63; ++i) {
        proxy[i + 1] = address(noise[i].data());
        for (size_t j = 0; j < 63; ++j)
          noise[i][j + 1] = address(noise[63 + (i * 63 + j) % 257].data());
      }
      uintptr_t middle[64]{};
      noise.back()[63] = address(middle); middle[43] = address(native);
      Check(RuntimeTestAccess::Find(runtime, proxy, Api::DX12) == wrapper,
            "deep proxy graph exhausted lookup before reaching its native key");
      node[4] = 0x12345; wrapper[0] = address(module.data()) + 0x1f2b30;
      Check(RuntimeTestAccess::Find(runtime, reinterpret_cast<void*>(0x12345), Api::VULKAN) == wrapper,
            "Vulkan map lookup regressed");
      std::memset(module.data() + 0x7667d0 + 0x12b0, 0, sizeof(head));
    }
    for (auto api : {Api::DX11, Api::DX12, Api::VULKAN}) {
      Runtime unloaded;
      Check(unloaded.Apply(nullptr, Mode::OFF, api), "Off needs no driver runtime");
      Check(!unloaded.Apply(nullptr, Mode::ON, api), "On needs a driver-loaded runtime");
      Check(!GetModuleHandleW(L"NvPresent64.dll"), "Apply loaded NvPresent");
      Check(unloaded.Apply(nullptr, Mode::DRIVER, api), "Driver failed to release control");
    }
    Runtime missing; RuntimeTestAccess::Bind(missing, module.data());
    uintptr_t no_wrapper[64]{};
    missing.Apply(no_wrapper, Mode::OFF, Api::DX12);
    const auto initial_reads = memory_reads;
    for (int i = 0; i < 100; ++i) missing.Apply(no_wrapper, Mode::OFF, Api::DX12);
    Check(memory_reads == initial_reads, "missing wrapper was searched again during retry delay");
    RuntimeTestAccess::Expire(missing, no_wrapper);
    missing.Apply(no_wrapper, Mode::OFF, Api::DX12);
    Check(memory_reads > initial_reads, "expired retry did not search again");
    const auto after_retry = memory_reads;
    missing.Forget(no_wrapper);
    missing.Apply(no_wrapper, Mode::OFF, Api::DX12);
    Check(memory_reads > after_retry, "swapchain destruction retained retry delay");
    std::cout << "PASS async DRS sync, DX11/DX12/Vulkan Off wait isolation, Vulkan native queue dependency and driver-only loading\n";
  } catch (const std::exception& e) { std::cerr << e.what() << std::endl; return 1; }
}
