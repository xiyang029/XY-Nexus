// Offline XeFG evaluation using the production generator and a deterministic translating scene.
// This measures generator GPU work; there is no presentation or input-to-display latency here.
#include "native_nr_test_gpu.hpp"
#include "nr/log.hpp"
#ifdef UPLIFT_XMX_BASELINE_HEADER
#include UPLIFT_XMX_BASELINE_HEADER
#else
#include "xmx/generator.hpp"
#endif
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>

using namespace uplift;
using namespace uplift::native_nr_test;
namespace generator = uplift::xmx::generator;
namespace {
uint32_t Pixel(double x, double y, double time, unsigned width, unsigned height) {
  const double sx = x - time * 2.0;
  unsigned r = 24 + unsigned(std::clamp(y / height, 0.0, 1.0) * 80);
  unsigned g = 32 + unsigned(std::clamp(x / width, 0.0, 1.0) * 80), b = 48;
  if (sx >= width * .2 && sx < width * .65 && y >= height * .2 && y < height * .8) {
    const bool check = (int(sx / 16) + int(y / 16)) & 1;
    r = check ? 220 : 48; g = check ? 170 : 210; b = check ? 50 : 160;
  }
  return r | (g << 8) | (b << 16) | 0xff000000u;
}
void Save(const std::filesystem::path& path, const Gpu::Read& image, unsigned width, unsigned height) {
  std::ofstream file(path, std::ios::binary);
  file << "P6\n" << width << ' ' << height << "\n255\n";
  void* mapped{}; Hr(image.buffer->Map(0, nullptr, &mapped));
  for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x)
    file.write(static_cast<const char*>(mapped) + y * image.pitch + x * 4, 3);
  image.buffer->Unmap(0, nullptr);
}
// Reuse the game's textures. Record uploads before each timed interval; keep their backing
// buffers alive until the whole command list completes so GPU work can run without CPU gaps.
void Upload(Gpu& gpu, ID3D12Resource* image, const void* pixels, unsigned pixelBytes, D3D12_RESOURCE_STATES state) {
  const auto desc = image->GetDesc();
  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{}; uint64_t bytes{};
  gpu.device->GetCopyableFootprints(&desc, 0, 1, 0, &footprint, nullptr, nullptr, &bytes);
  auto upload = gpu.Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD);
  void* mapped{}; Hr(upload->Map(0, nullptr, &mapped));
  for (unsigned y = 0; y < desc.Height; ++y)
    std::memcpy(static_cast<char*>(mapped) + y * footprint.Footprint.RowPitch,
                static_cast<const char*>(pixels) + size_t(y) * desc.Width * pixelBytes, size_t(desc.Width) * pixelBytes);
  upload->Unmap(0, nullptr);
  Barrier(gpu.list.Get(), image, state, D3D12_RESOURCE_STATE_COPY_DEST);
  D3D12_TEXTURE_COPY_LOCATION from{}; from.pResource = upload.Get();
  from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; from.PlacedFootprint = footprint;
  const D3D12_TEXTURE_COPY_LOCATION to{image, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {0}};
  gpu.list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
  Barrier(gpu.list.Get(), image, D3D12_RESOURCE_STATE_COPY_DEST, state);
  gpu.uploads.push_back(std::move(upload));
}
void ContextResizeSmoke(Gpu& gpu) {
  // Run actual factory/Init/Execute calls after returning to a previously used shape, not only
  // fake handles. Submit each pair so failure attribution does not depend on queue backlog.
  const auto initialContexts = generator::Get().contexts;
  uint32_t contextsAfterFirstCycle = 0;
  unsigned generated = 0;
  for (unsigned segment = 0; segment < 8; ++segment) {
    const unsigned width = segment % 2 ? 640u : 800u, height = segment % 2 ? 360u : 450u;
    std::vector<uint32_t> colors(size_t(width) * height);
    std::vector<float> depths(size_t(width) * height, .5f), motion(size_t(width) * height * 2u, 0.f);
    auto color = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4, READ);
    auto depth = gpu.Texture(width, height, DXGI_FORMAT_R32_FLOAT, depths.data(), 4, generator::kInputState, D3D12_RESOURCE_FLAG_NONE);
    auto mvec = gpu.Texture(width, height, DXGI_FORMAT_R32G32_FLOAT, motion.data(), 8, generator::kInputState, D3D12_RESOURCE_FLAG_NONE);
    auto output = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4, UAV);
    Parameters params;
    params.Set("DLSSG.Backbuffer", color.Get()); params.Set("DLSSG.Depth", depth.Get());
    params.Set("DLSSG.MVecs", mvec.Get()); params.Set("DLSSG.OutputInterpolated", output.Get());
    params.Set("DLSSG.MultiFrameCount", 5u);
    params.Set("DLSSG.MvecScaleX", 1.f); params.Set("DLSSG.MvecScaleY", 1.f);
    std::array<float, 16> projection{};
    projection[0] = 1.f; projection[5] = float(width) / height; projection[10] = 1.0001f;
    projection[11] = 1.f; projection[14] = -.10001f;
    params.Set("DLSSG.CameraViewToClip", static_cast<void*>(projection.data()));
    for (unsigned pair = 0; pair < 4; ++pair) {
      for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x)
        colors[y * width + x] = Pixel(x + .5, y + .5, pair, width, height);
      Upload(gpu, color.Get(), colors.data(), 4, READ);
      for (unsigned index = 1; index <= 5; ++index) {
        params.Set("DLSSG.MultiFrameIndex", index); bool realWritten = false;
        Check(generator::Generate(gpu.list.Get(), &params, realWritten), "Generate refused a resized/cached context");
        if (pair > 0) {
          Check(generator::Get().lastGenerated, "cached context did not resume actual generation");
          ++generated;
        }
      }
      gpu.Submit();
    }
    Check(!generator::Get().contextResetOwed, "cached context never consumed its history reset");
    if (segment == 1) contextsAfterFirstCycle = generator::Get().contexts;
    if (segment > 1) Check(generator::Get().contexts == contextsAfterFirstCycle, "size switching kept allocating native contexts");
  }
  Check(generator::Get().contexts <= initialContexts + 2u, "repeated shapes exceeded native context bound");
  std::cout << "PASS real XMX cached-context Execute: 8 size switches, " << generated
            << " generated frames, retained contexts " << generator::Get().contexts << '\n';
}
}
int main(int argc, char** argv) { try {
  const bool profile = argc == 11 && std::string_view(argv[10]) == "--profile";
  Check(argc == 7 || argc == 10 || (argc == 11 && (profile || std::string_view(argv[10]) == "--resize")),
        "usage: benchmark runtime-dir output-dir width height generated-frames atlas[0/1] [pairs warmup batch-size [--resize|--profile]]");
  const std::filesystem::path runtime = std::filesystem::absolute(argv[1]), output = std::filesystem::absolute(argv[2]);
  const unsigned width = std::stoul(argv[3]), height = std::stoul(argv[4]), frames = std::stoul(argv[5]);
  const bool atlas = std::stoul(argv[6]) != 0;
  const unsigned pairs = argc >= 10 ? std::stoul(argv[7]) : 40;
  const unsigned warmup = argc >= 10 ? std::stoul(argv[8]) : 8;
  const unsigned batchSize = argc >= 10 ? std::stoul(argv[9]) : 1;
  Check(pairs >= 2 && pairs <= 512 && warmup < pairs - 1 && batchSize >= 1 && batchSize <= pairs, "invalid sample count/batch size");
  Check(!profile || batchSize == 1, "profiling needs one fenced pair per batch");
  Check(width >= 640 && height >= 360 && width <= 3840 && height <= 2160 && frames >= 1 && frames <= 5, "invalid benchmark dimensions/count");
  std::filesystem::create_directories(output);
  nr::SetLogSink([](nr::LogLevel, std::string_view text, void*) { std::cout << text << '\n'; }, nullptr, nr::LogLevel::INFO);
  // Preserve production loading semantics using byte-verified copies of the supplied DLLs.
  for (const auto* name : {L"libxess_fg.dll", L"libxell.dll"}) {
    const auto destination = xmx::AddonDirectory() / name;
    if (!std::filesystem::exists(destination)) std::filesystem::copy_file(runtime / name, destination);
    const auto hash = [](const std::filesystem::path& path) {
      std::ifstream file(path, std::ios::binary);
      const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
      return xess_payload::Hash(bytes);
    };
    Check(hash(runtime / name) == hash(destination), "benchmark directory contains a different runtime DLL");
  }
  // Benchmark native driver execution. The debug-layer device is deliberately refused by the
  // production CUDA route when it cannot expose its original device; regression tests keep it on.
  Gpu gpu(true, 30000u, false);
  Parameters params;
  const unsigned ox = atlas ? 64 : 0, oy = atlas ? 36 : 0;
  const unsigned iw = width + ox * 2, ih = height + oy * 2;
  std::vector<float> depths(iw * ih, 1.f), motion(iw * ih * 2, 0.f);
  std::vector<uint32_t> colors(width * height);
  auto interpolated = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4, UAV);
  auto color = gpu.Texture(width, height, DXGI_FORMAT_R8G8B8A8_UNORM, nullptr, 4, READ);
  auto depth = gpu.Texture(iw, ih, DXGI_FORMAT_R32_FLOAT, nullptr, 4, generator::kInputState, D3D12_RESOURCE_FLAG_NONE);
  auto mvec = gpu.Texture(iw, ih, DXGI_FORMAT_R32G32_FLOAT, nullptr, 8, generator::kInputState, D3D12_RESOURCE_FLAG_NONE);
  params.Set("DLSSG.Backbuffer", color.Get()); params.Set("DLSSG.Depth", depth.Get()); params.Set("DLSSG.MVecs", mvec.Get());
  params.Set("DLSSG.OutputInterpolated", interpolated.Get());
  params.Set("DLSSG.MultiFrameCount", frames);
  params.Set("DLSSG.MvecScaleX", 1.f); params.Set("DLSSG.MvecScaleY", 1.f);
  params.Set("DLSSG.DepthInverted", 0); params.Set("DLSSG.MvecJittered", 0);
  std::array<float, 16> projection{};
  projection[0] = 1.f; projection[5] = float(width) / height; projection[10] = 1.0001f;
  projection[11] = 1.f; projection[14] = -.10001f;
  params.Set("DLSSG.CameraViewToClip", static_cast<void*>(projection.data()));
  for (const auto* prefix : {"DLSSG.Depth", "DLSSG.MVecs"}) {
    const std::string key(prefix);
    params.Set((key + "SubrectBaseX").c_str(), ox); params.Set((key + "SubrectBaseY").c_str(), oy);
    params.Set((key + "SubrectWidth").c_str(), width); params.Set((key + "SubrectHeight").c_str(), height);
  }
  ComPtr<ID3D12QueryHeap> queries; D3D12_QUERY_HEAP_DESC queryDesc{};
  queryDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; queryDesc.Count = pairs * 2;
  Hr(gpu.device->CreateQueryHeap(&queryDesc, IID_PPV_ARGS(&queries)));
  auto timing = gpu.Buffer(pairs * 16ull, D3D12_HEAP_TYPE_READBACK);
  uint64_t frequency{}; Hr(gpu.queue->GetTimestampFrequency(&frequency));
  std::vector<double> gpuUs, cpuUs; unsigned generated = 0, repeated = 0;
  std::vector<Gpu::Read> finalImages(frames);
  std::vector<xefg_cuda::LayerProfile> layerTotals;
  uint32_t profiledPairs{};
  double profiledPairGpuUs{};
  for (unsigned pair = 0; pair < pairs; ++pair) {
    for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
      colors[y * width + x] = Pixel(x + .5, y + .5, pair, width, height);
      const double sx = x + .5 - pair * 2.;
      const bool foreground = sx >= width * .2 && sx < width * .65 && y >= height * .2 && y < height * .8;
      const auto at = size_t(y + oy) * iw + x + ox;
      depths[at] = foreground ? .3f : .9f; motion[at * 2] = foreground ? -2.f : 0.f;
    }
    Upload(gpu, color.Get(), colors.data(), 4, READ);
    Upload(gpu, depth.Get(), depths.data(), 4, generator::kInputState);
    Upload(gpu, mvec.Get(), motion.data(), 8, generator::kInputState);
    const bool profiling = profile && pair >= warmup && pair + 1 < pairs && (pair - warmup) % 8 == 0 && xefg_cuda::BeginGpuProfile();
    gpu.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, pair * 2);
    const auto started = std::chrono::steady_clock::now();
    for (unsigned index = 1; index <= frames; ++index) {
      params.Set("DLSSG.MultiFrameIndex", index);
      bool realWritten = false;
      Check(generator::Generate(gpu.list.Get(), &params, realWritten), "production Generate refused; see diagnostics");
      if (pair >= warmup) {
        // lastGenerated also selects the cached source for repeats beyond the model's capacity.
        if (index <= generator::Get().maxFrames && generator::Get().lastGenerated) ++generated;
        else ++repeated;
      }
      if (pair == pairs - 1) finalImages[index - 1] = gpu.Readback(interpolated.Get(), UAV);
    }
    const double cpu = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started).count();
    gpu.list->EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, pair * 2 + 1);
    gpu.list->ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, pair * 2, 2, timing.Get(), pair * 16ull);
    if ((pair + 1) % batchSize == 0 || pair == pairs - 1) {
      gpu.Submit();
      // Submit waits for this fixture's fence; production never takes this shortcut.
      generator::ReadStamps(true);
      if (profiling) {
        ++profiledPairs;
        void* sampled{}; const D3D12_RANGE sampledRange{pair * 16ull, (pair + 1) * 16ull};
        Hr(timing->Map(0, &sampledRange, &sampled));
        const auto* ticks = static_cast<const uint64_t*>(sampled) + pair * 2;
        Check(ticks[1] > ticks[0], "invalid profiled pair timestamps");
        profiledPairGpuUs += double(ticks[1] - ticks[0]) * 1e6 / frequency;
        const D3D12_RANGE noWrites{}; timing->Unmap(0, &noWrites);
        for (const auto& layer : xefg_cuda::EndGpuProfile(frequency)) {
          auto at = std::find_if(layerTotals.begin(), layerTotals.end(), [&](const auto& v) { return v.program == layer.program; });
          if (at == layerTotals.end()) { layerTotals.push_back({layer.program}); at = layerTotals.end()-1; }
          at->calls += layer.calls; at->gpuUs += layer.gpuUs; at->prepareCpuUs += layer.prepareCpuUs;
          at->descriptorsCpuUs += layer.descriptorsCpuUs; at->launchCpuUs += layer.launchCpuUs;
        }
      }
      if (pair < warmup) {
        generator::Get().gpuStageTotalUs = {};
        generator::Get().gpuStageSamples = generator::Get().gpuExecuteSamples = 0;
      }
    }
    if (pair >= warmup && pair != pairs - 1) cpuUs.push_back(cpu);
    if (pair == pairs - 1) {
      Save(output / "generated.ppm", finalImages.back(), width, height);
      for (unsigned i = 0; i < frames; ++i)
        Save(output / ("generated-" + std::to_string(i + 1) + ".ppm"), finalImages[i], width, height);
      std::ofstream reference(output / "reference.ppm", std::ios::binary);
      reference << "P6\n" << width << ' ' << height << "\n255\n";
      const double time = pair - 1. + double(frames) / (frames + 1);
      for (unsigned y = 0; y < height; ++y) for (unsigned x = 0; x < width; ++x) {
        const uint32_t pixel = Pixel(x + .5, y + .5, time, width, height);
        reference.write(reinterpret_cast<const char*>(&pixel), 3);
      }
    }
  }
  void* mapped{}; const D3D12_RANGE range{0, pairs * 16ull}; Hr(timing->Map(0, &range, &mapped));
  const auto* stamp = static_cast<const uint64_t*>(mapped);
  // The last pair saves every output and includes readbacks: exclude it from timing. Counts and
  // image checks still include it. All query data is read after a fence, never by frame-age guess.
  for (unsigned pair = warmup; pair + 1 < pairs; ++pair) {
    Check(stamp[pair * 2 + 1] > stamp[pair * 2], "invalid pipeline timestamps");
    gpuUs.push_back(double(stamp[pair * 2 + 1] - stamp[pair * 2]) * 1e6 / frequency);
  }
  const D3D12_RANGE none{}; timing->Unmap(0, &none);
  std::sort(gpuUs.begin(), gpuUs.end()); std::sort(cpuUs.begin(), cpuUs.end());
  const auto route = xefg_cuda::Snapshot();
  uint64_t captureBytes{};
  std::vector<ID3D12Resource*> captures;
  for (const auto& frame : generator::Get().frames) {
    for (auto* image : {frame.backbuffer.Get(), frame.depth.Get(), frame.motion.Get(), frame.hudless.Get()}) {
      if (!image || std::find(captures.begin(), captures.end(), image) != captures.end()) continue;
      captures.push_back(image);
      const auto desc = image->GetDesc();
      captureBytes += gpu.device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    }
  }
  const double mean = std::accumulate(gpuUs.begin(), gpuUs.end(), 0.) / gpuUs.size();
  std::ofstream report(output / "metrics.json");
  const auto& stages = generator::Get();
  report << std::setprecision(10) << "{\n  \"width\": " << width << ", \"height\": " << height
    << ", \"frames_requested\": " << frames << ", \"atlas\": " << atlas
    << ", \"pairs\": " << pairs << ", \"warmup\": " << warmup << ", \"batch_size\": " << batchSize
    << ", \"capture_allocation_bytes\": " << captureBytes << ", \"timed_pairs\": " << gpuUs.size()
    << ",\n  \"gpu_pair_mean_us\": " << mean << ", \"gpu_pair_median_us\": " << gpuUs[gpuUs.size()/2]
    << ", \"gpu_pair_p95_us\": " << gpuUs[size_t(gpuUs.size()*.95)]
    << ", \"gpu_stage_samples\": " << stages.gpuStageSamples
    << ", \"gpu_generate_samples\": " << stages.gpuExecuteSamples
    << ", \"gpu_input_copy_mean_us\": " << (stages.gpuStageSamples ? double(stages.gpuStageTotalUs[0]) / stages.gpuStageSamples : 0)
    << ", \"gpu_generate_mean_us\": " << (stages.gpuExecuteSamples ? double(stages.gpuStageTotalUs[1]) / stages.gpuExecuteSamples : 0)
    << ", \"gpu_output_copy_mean_us\": " << (stages.gpuStageSamples ? double(stages.gpuStageTotalUs[2]) / stages.gpuStageSamples : 0)
    << ", \"cpu_pair_median_us\": " << cpuUs[cpuUs.size()/2]
    << ", \"profiled_pairs\": " << profiledPairs
    << ", \"profiled_gpu_pair_mean_us\": " << (profiledPairs ? profiledPairGpuUs / profiledPairs : 0)
    << ",\n  \"generated\": " << generated << ", \"repeated\": " << repeated
    << ", \"cuda_launches\": " << route.counters.launches << ", \"cuda_fallbacks\": " << route.counters.fallbacks << "\n}\n";
  std::cout << "RESULT gpu pair mean " << mean << " us, generated " << generated << ", repeated " << repeated
            << ", CUDA launches " << route.counters.launches << ", fallbacks " << route.counters.fallbacks << '\n';
  if (profile) {
    std::sort(layerTotals.begin(), layerTotals.end(), [](const auto& a, const auto& b) { return a.gpuUs > b.gpuUs; });
    std::ofstream csv(output / "layers.csv");
    csv << "program,profiled_pairs,calls,gpu_us_per_pair,prepare_cpu_us_per_pair,descriptors_cpu_us_per_pair,launch_cpu_us_per_pair\n";
    for (const auto& l : layerTotals) csv << l.program << "," << profiledPairs << "," << l.calls << "," << l.gpuUs/profiledPairs
        << "," << l.prepareCpuUs/profiledPairs << "," << l.descriptorsCpuUs/profiledPairs << "," << l.launchCpuUs/profiledPairs << "\n";
    Check(profiledPairs && !layerTotals.empty(), "no CUDA layers profiled");
  }
  if (argc == 11 && !profile) ContextResizeSmoke(gpu);
  return repeated == 0 && generated != 0 ? 0 : 2;
} catch (const std::exception& error) { std::cerr << "FAIL: " << error.what() << '\n'; return 1; } }
