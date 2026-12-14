#include <Windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <DirectXPackedVector.h>
#include <wrl/client.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>
#include "color/color_pipeline.hpp"
#include "native_nr_test_gpu.hpp"
#include "look/look_math.hpp"
#include "nr/foveation.hpp"
#include "nr/timeline.hpp"
#include "sources/after_dlss_source.hpp"
#include "sources/present_dlss_producer.hpp"
#include "sources/present_motion_ring.hpp"
#include "sources/present_change_history.hpp"
#include "testing/identity_host.hpp"
#include "testing/hud_gpu_timing.hpp"
#include "testing/nr_pipeline.hpp"
#include "testing/upstream_edge_aware.hpp"
#include "testing/compact_upsampling.hpp"
#include "testing/encode_footprint.hpp"
#include "testing/per_pass_strengths.hpp"
#include "testing/exposure_adaptation.hpp"
#include "testing/change_stability.hpp"

using Microsoft::WRL::ComPtr;
using namespace nexus;
using native_nr_test::Check;
using native_nr_test::Hr;

void FoveationPercentOverflowRegression() {
  const uint32_t largest = UINT32_MAX;
  const nr::foveation::Params params = nr::foveation::FromPercent(100u, 100u, 100u, 100u, 100u, 100u, largest, largest);
  Check(params.center_width == largest && params.center_height == largest && params.falloff_x == largest && params.falloff_y == largest,
        "100% foveation shares overflowed at the largest dimension");
  std::cout << "PASS foveation percentages remain valid at the largest dimension\n";
}

void PresentMotionWriteSlots() {
  const std::array<uint64_t, 4> frames = {8u, 5u, 6u, 7u};
  const std::array<uint8_t, 4> writable = {0u, 1u, 1u, 0u};
  Check(sources::PickPresentMotionWriteSlot(frames, writable, 0u) == 1u,
        "busy preferred motion slot did not redirect to the oldest safe copy");
  const std::array<uint64_t, 4> with_empty = {8u, 5u, 0u, 7u};
  Check(sources::PickPresentMotionWriteSlot(with_empty, writable, 0u) == 2u,
        "motion writer overwrote an old copy while an empty slot was available");
  const std::array<uint8_t, 4> all_busy = {};
  Check(!sources::PickPresentMotionWriteSlot(frames, all_busy, 0u), "motion writer selected a busy slot");
  const std::array<uint8_t, 4> preferred_free = {1u, 1u, 1u, 0u};
  Check(sources::PickPresentMotionWriteSlot(frames, preferred_free, 0u) == 0u,
        "motion writer stopped preferring its natural ring slot");
  std::cout << "PASS motion-copy writes redirect only to retired slots\n";
}

void PresentDlssProducer() {
  using Capture = sources::PresentDlssProducer::Capture;
  constexpr nr::Size present{2560u, 1440u};
  constexpr nr::Rect full{0u, 0u, 2560u, 1440u};
  const auto eligible = [&](nr::Rect region) { return sources::CoversPresent(region, present, present); };
  Check(eligible(full) && !eligible({0u, 0u, 853u, 1440u}) && !eligible({853u, 0u, 2560u, 1440u})
        && !sources::CoversPresent(full, {2560u, 720u}, present), "subview, offset or incompatible output accepted as full-frame");
  for (const bool reverse : {false, true}) {
    sources::PresentDlssProducer route;
    Check(!route.SetExtent(present), "initial extent discarded history");
    const auto offer = [&](uint64_t frame, uint64_t serial, nr::Rect rect, bool reset = false) {
      return route.Observe(frame, serial, static_cast<uintptr_t>(serial), eligible(rect), reset, {.motion = true});
    };
    Check(offer(1, 7, full) == Capture::UNSELECTED && !route.Finish(1).changed && route.Serial() == 7u,
          "unique full-frame producer was not learned without guessing on the first frame");
    for (int i = 0; i < 6; ++i) {
      const int j = reverse ? 5 - i : i;
      Check(offer(2, 10u + j, {0u, 0u, 853u, 1440u}, true) == Capture::NOT_FULL_FRAME,
            "tile was accepted as the Present source");
      if (i == 2) {
        Check(offer(2, 7, full) == Capture::RECORD && offer(2, 7, full) == Capture::RECORD,
              "failed capture prevented a retry of the actual producer");
        route.Captured({.motion = true});
      }
    }
    Check(offer(2, 7, full) == Capture::ALREADY_CAPTURED, "one producer could record twice for the same Present");
    const auto stable = route.Finish(2);
    Check(!stable.changed && !stable.game_reset && route.Serial() == 7u, "tile resets contaminated the selected producer");
    Check(offer(3, 7, full, true) == Capture::RECORD && route.Finish(3).game_reset, "real producer reset was lost");
    Check(offer(4, 8, full, true) == Capture::UNSELECTED, "new source captured without observing a full window");
    const auto changed = route.Finish(4);
    Check(changed.changed && changed.game_reset && route.Serial() == 8u, "real source change or explicit reset was lost");
    Check(!route.Finish(5).changed && route.Serial() == 8u, "missing evaluate invalidated a safe one-frame fallback");
    const std::array<uint64_t, 2> competing = reverse ? std::array<uint64_t, 2>{9u, 8u} : std::array<uint64_t, 2>{8u, 9u};
    for (const uint64_t id : competing) (void)offer(6, id, full);
    const auto ambiguous = route.Finish(6);
    Check(ambiguous.changed && ambiguous.ambiguous && route.Serial() == 0u, "competing full-frame claims depended on callback order");
    for (uint64_t id = 10; id < 16; ++id) (void)offer(7, id, {0u, 0u, 853u, 1440u}, true);
    Check(!route.Finish(7).changed && route.Serial() == 0u, "tile-only frames kept resetting or elected a tile");
    (void)offer(8, 7, full); (void)route.Finish(8);
    Check(offer(9, 7, full) == Capture::RECORD, "stable source was not eligible");
    Check(route.Observe(9, 7, 0x1234u, true, false, {.motion = true}) == Capture::UNSELECTED && route.Finish(9).ambiguous,
          "one handle writing two full outputs was treated as unique");
    (void)offer(10, 7, full); (void)route.Finish(10);
    Check(route.SetExtent({1920u, 1080u}) && route.Serial() == 0u, "resize kept the previous producer");
  }
  using Guides = sources::PresentDlssProducer::Inputs;
  sources::PresentDlssProducer route;
  route.SetExtent(present);
  const Guides both{.motion = true, .depth = true};
  const auto guides = [&](uint64_t frame, Guides requested) { return route.Observe(frame, 7, 1, true, false, requested); };
  (void)guides(1, both); (void)route.Finish(1);
  Check(guides(2, {.depth = true}) == Capture::RECORD, "depth-only call was not eligible");
  route.Captured({.depth = true});
  Check(guides(2, both) == Capture::RECORD && route.Pending(both).motion && !route.Pending(both).depth,
        "depth-only copy blocked the later same-frame motion or would copy depth again");
  Check(guides(2, both) == Capture::RECORD, "a failed motion copy could not be retried");
  route.Captured({.motion = true});
  Check(guides(2, both) == Capture::ALREADY_CAPTURED, "both copied guides did not deduplicate");
  (void)route.Finish(2);
  Check(guides(3, {.motion = true}) == Capture::RECORD, "guide state leaked into the next frame");
  route.Captured({.motion = true});
  Check(guides(3, both) == Capture::RECORD && !route.Pending(both).motion && route.Pending(both).depth,
        "motion-only copy blocked later depth or would copy motion again");
  std::cout << "PASS Present DLSS producer uniqueness, independent guide capture, reset isolation and real source changes\n";
}

void PresentMotionReadFallback() {
  using sources::MotionSource;
  sources::PresentMotionCadence cadence;
  for (auto frame : {1u, 2u, 3u, 4u, 5u}) cadence.Record(frame);
  Check(!cadence.CanExtend(7), "ordinary rendering widened motion age");
  for (auto frame : {27355u, 27358u, 27359u, 27362u, 27364u}) cadence.Record(frame);
  Check(cadence.CanExtend(27366) && !cadence.CanExtend(27367), "2x jitter or expiration mishandled");
  std::array<uint64_t, 4> ring{27364, 27353, 27362, 27359};
  const auto no_wait = [](size_t) { return false; };
  Check(sources::PickD3D12PresentMotion(ring, ring, 27366, true, no_wait, cadence.CanExtend(27366)).slot == 0u,
        "ordered DLSS copy lost at Present 27366");
  auto ready = ring;
  ready[0] = 0;
  Check(!sources::PickD3D12PresentMotion(ring, ready, 27366, true, no_wait, true).slot, "unsafe extended copy");
  ready = ring;
  ring[1] = 27365;
  Check(!sources::PickD3D12PresentMotion(ring, ready, 27366, true, no_wait, true).slot, "ignored newer producer");
  sources::PresentChangeHistory history;
  const sources::PresentChangeMotion dlss{MotionSource::PRESENT_COPY, true, true}, gap{MotionSource::NONE, false, true};
  Check(history.Advance(dlss, false).reset && !history.Advance(gap, false).reset && !history.Advance(dlss, false).reset,
        "single motion gap reset history");
  Check(!history.Advance(gap, false).reset && history.Advance(gap, false).reset && !history.Advance(gap, false).reset,
        "persistent motion loss should reset once");
  Check(history.Advance(dlss, false).reset && history.Advance(gap, true).reset, "explicit reset was suppressed");
  const std::array<uint64_t, 5> copies{10u, 9u, 9u, 8u, 11u};
  const std::array<uint64_t, 5> all_ready = copies;
  std::vector<size_t> checked;
  std::optional<size_t> waitable;
  const auto wait = [&](size_t slot) { checked.push_back(slot); return waitable == slot; };
  auto pick = sources::PickD3D12PresentMotion(copies, all_ready, 10u, true, wait);
  Check(pick.slot == 0u && pick.age == 0u && checked.empty(), "ready current frame did not win without a wait");
  const std::array<uint64_t, 5> old_ready{0u, 9u, 0u, 8u, 11u};
  waitable = 0u;
  pick = sources::PickD3D12PresentMotion(copies, old_ready, 10u, true, wait);
  Check(pick.slot == 0u && checked == std::vector<size_t>{0u}, "waitable current frame did not win before the older one");
  const std::array<uint64_t, 5> missing_current{0u, 9u, 9u, 8u, 11u};
  const std::array<uint64_t, 5> none_ready{};
  checked.clear(); waitable = 1u;
  pick = sources::PickD3D12PresentMotion(missing_current, none_ready, 10u, true, wait);
  Check(pick.slot == 1u && pick.age == 1u && checked == std::vector<size_t>{1u}, "waitable older copy was missed or extra waits were attempted");
  checked.clear(); waitable.reset();
  pick = sources::PickD3D12PresentMotion(missing_current, none_ready, 10u, true, wait);
  Check(!pick.slot && checked == std::vector<size_t>{1u, 2u}, "unorderable, future or two-frame-old motion was bound");
  checked.clear(); waitable = 1u;
  pick = sources::PickD3D12PresentMotion(missing_current, none_ready, 10u, false, wait);
  Check(!pick.slot && checked.empty(), "non-foveated path began waiting on old motion");
  std::cout << "PASS D3D12 Present motion ordering priority, one-frame wait fallback and safe miss\n";
}

void RecordingBatches() {
  nr::Timeline timeline([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  struct Host final : sources::DlssFrameHost {
    unsigned restores = 0u; std::vector<uint64_t> tokens;
    ID3D12GraphicsCommandList* NativeList() override { return nullptr; }
    bool StateKnown() override { return true; }
    void ReplayState(state::RestoreMode) override { ++restores; }
    void AttachToken(uint64_t token) override { tokens.push_back(token); }
  } host;
  {
    sources::DlssRecordingBatch batch(host, state::RestoreMode::FULL);
    auto skip = sources::RecordOnGameList(batch, timeline, state::RestoreMode::FULL, [] { return sources::PipelineResult{}; });
    Check(skip.token == 0u && host.tokens.empty(), "empty recording attached a token");
    auto capture = sources::RecordOnGameList(batch, timeline, state::RestoreMode::FULL, [](uint64_t) { return sources::PipelineResult{.recorded = true}; });
    auto after = sources::RecordOnGameList(batch, timeline, state::RestoreMode::FULL, [](uint64_t) { return sources::PipelineResult{.recorded = true}; });
    skip = sources::RecordOnGameList(batch, timeline, state::RestoreMode::FULL, [] { return sources::PipelineResult{}; });
    Check(capture.token == after.token && host.tokens.size() == 1 && host.restores == 0u &&
          timeline.OutstandingTokens() == 1u, "capture and NR did not share one attached token");
  }
  Check(host.restores == 1u, "batch did not restore exactly once");
  timeline.Drop(host.tokens); host.tokens.clear();
  try {
    sources::DlssRecordingBatch batch(host, state::RestoreMode::FULL);
    sources::RecordOnGameList(batch, timeline, state::RestoreMode::FULL, []() -> sources::PipelineResult { throw std::runtime_error("injected recording failure"); });
  } catch (const std::runtime_error&) {}
  Check(host.restores == 2u && host.tokens.size() == 1u, "throwing recording lost lifetime or state restore");
  timeline.Drop(host.tokens); timeline.Flush(std::chrono::milliseconds(0));
  testing::IdentityHost runtime; nr::Session session(runtime, timeline);
  session.SetPassCount(3u);
  nr::Controls zero; zero.intensity = 0.f; nr::Controls active; active.intensity = 1.f;
  std::array<std::optional<nr::Controls>, 2> later = {active, std::nullopt};
  Check(session.SliceHasIntensity({.first = 0u, .count = 3u}, zero, later), "later active pass was skipped with pass 1 at zero");
  Check(!session.SliceHasIntensity({.first = 2u, .count = 1u}, zero, later), "slice included a different pass's intensity");
  std::cout << "PASS recording batching, exception restore and per-slice intensity\n";
}

void ProducerProofs() {
  struct Fences final : nr::QueueFences {
    uint64_t completed = 0u, signalled = 0u;
    ID3D12CommandQueue* wait_queue = nullptr;
    ID3D12CommandQueue* producer_queue = nullptr;
    uint64_t wait_value = 0u;
    unsigned waits = 0u;
    bool fail_wait = false;
    bool Signal(ID3D12CommandQueue*, uint64_t value) override { signalled = value; return true; }
    uint64_t Completed(ID3D12CommandQueue*) const override { return completed; }
    bool EnqueueWait(ID3D12CommandQueue* consumer, ID3D12CommandQueue* producer, uint64_t value) override {
      ++waits; wait_queue = consumer; producer_queue = producer; wait_value = value; return !fail_wait;
    }
    bool Wait(ID3D12CommandQueue*, uint64_t value, std::chrono::milliseconds) override { return completed >= value; }
  };
  nr::Timeline timeline([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  auto fences = std::make_unique<Fences>(); auto* progress = fences.get(); timeline.SetQueueFences(std::move(fences));
  auto* producer = reinterpret_cast<ID3D12CommandQueue*>(uintptr_t{1u});
  auto* other = reinterpret_cast<ID3D12CommandQueue*>(uintptr_t{2u});
  const auto now = std::chrono::steady_clock::now();
  const std::array recordings = {timeline.IssueToken(), timeline.IssueToken()};
  auto first = timeline.TrackSubmission(recordings[0]), second = timeline.TrackSubmission(recordings[1]);
  Check(!timeline.OrderedBefore(first.get(), producer), "unsubmitted producer was ready");
  timeline.Submit(recordings, producer, 17u, now);
  Check(!timeline.OrderedBefore(first.get(), producer), "pre-execute callback was mistaken for a completed native submission");
  // One whole frame later that window is closed: ReShade raised execute_command_list for that list a frame ago, so the
  // native ExecuteCommandLists it guards had returned before this frame began, and the queue alone orders the write.
  timeline.BeginFrame(producer);
  Check(timeline.OrderedBefore(first.get(), producer) && !timeline.OrderedBefore(first.get(), other),
        "a copy submitted on this queue in an earlier frame was refused");
  const std::array<uint64_t, 2> frames{1u, 0u};
  const std::array<uint64_t, 2> unordered{};
  const auto select_older = [&] {
    return sources::PickD3D12PresentMotion(frames, unordered, 2u, true, [&](size_t) {
      return timeline.PrepareSubmissionRead(first.get(), other).ordered;
    });
  };
  Check(!select_older().slot && progress->waits == 0u, "older unstamped submission enqueued an unproven wait");
  timeline.StampThread(17u);
  const auto queued_read = timeline.PrepareSubmissionRead(first.get(), other);
  Check(queued_read.ordered && queued_read.gpu_wait_enqueued && progress->wait_queue == other && progress->producer_queue == producer &&
            progress->wait_value == progress->signalled,
        "a signalled cross-queue producer fence was not queued before its consumer");
  const auto older = select_older();
  Check(older.slot == 0u && older.age == 1u && progress->waits == 2u, "older cross-queue fence was not used through Present selection");
  progress->fail_wait = true;
  Check(!select_older().slot && progress->waits == 3u, "failed wait was treated as an ordered fallback");
  progress->fail_wait = false;
  Check(!timeline.OrderedBefore(first.get(), other), "queue ordering wait was mistaken for CPU fence completion");
  Check(timeline.OrderedBefore(first.get(), producer) && !timeline.OrderedBefore(first.get(), other), "producer queue ordering was not checked");
  progress->completed = progress->signalled; timeline.Poll();
  Check(timeline.OrderedBefore(first.get(), other), "completed producer proof did not survive token pruning");
  timeline.Resubmit(recordings.front(), producer, 17u, now, recordings);
  Check(!timeline.OrderedBefore(first.get(), producer) && !timeline.OrderedBefore(second.get(), other), "replayed copy retained stale first-execution proof");
  Check(!select_older().slot && progress->waits == 3u, "replayed copy was used as an older fallback");
  timeline.StampThread(17u); progress->completed = progress->signalled;
  timeline.ReleaseRecordings(recordings); timeline.Poll();
  const auto discarded = timeline.IssueToken(); auto absent = timeline.TrackSubmission(discarded);
  timeline.Drop({&discarded, 1u}); timeline.Poll();
  Check(!timeline.OrderedBefore(absent.get(), producer), "discarded producer was mistaken for a completed write");
  timeline.Flush(std::chrono::milliseconds(0));
  std::cout << "PASS producer submission, queue ordering, discard and replay after token pruning" << std::endl;
}

void Lifetime() {
  nr::Timeline t([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  bool done = false, freed = false;
  t.SetTokenProbe([&](auto) { return done; });
  const auto token = t.IssueToken();
  t.ReleaseAfter(t.MarkNow(), [&] { freed = true; });
  done = true; t.Poll();
  Check(!freed && t.TokenComplete(token), "executable recording lost its resources after first completion");
  t.ReleaseRecordings({&token, 1}); t.Poll();
  Check(freed, "reset did not release completed recording");
  done = false;
  const auto executable = t.IssueToken();
  const auto owned = t.MarkNow(true);
  done = true; t.Poll();
  const auto once = t.MarkNow();
  Check(!t.IsReusable(owned) && t.IsReusable(once), "unrelated executable list blocked a one-shot slot");
  Check(!t.IsComplete(once) && t.IsExecutionComplete(once), "one-shot GPU read waited for an unrelated executable recording");
  const auto later = t.IssueToken();
  const auto later_mark = t.MarkNow(true);
  t.ReleaseRecordings({&later, 1}); t.Poll();
  Check(t.IsReusable(later_mark) && !t.IsComplete(later_mark), "recording ownership and resource retirement were conflated");
  std::array<nr::Mark, 3> slots = {owned, once, later_mark};
  Check(t.FindReusableSlot(slots, 0u) == 1u && t.FindReusableSlot(slots, 0u, 1u) == 2u, "ring did not skip a pinned recording slot");
  done = false;
  const auto pending = t.IssueToken();
  const auto pending_mark = t.MarkNow(true);
  t.ReleaseRecordings({&pending, 1});
  Check(!t.IsReusable(pending_mark), "reset released a descriptor before GPU completion");
  done = true; t.Poll();
  Check(t.IsReusable(pending_mark), "completed reset slot remained busy");
  t.ReleaseRecordings({&executable, 1});
  const auto discarded = t.IssueToken(); t.Drop({&discarded, 1});
  Check(t.IsComplete(t.MarkNow()), "discarded recording retained resources");
  t.Flush(std::chrono::milliseconds(0));
  for (nr::Size size : {nr::Size{67, 53}, {1920, 1080}, {3840, 2160}}) {
    auto atlas = look::MakeAtlas(size);
    for (float radius : {0.f, .25f, 1.f, 5.f, 50.f}) {
      auto packed = look::LowHistorySize(atlas, radius);
      auto level = look::MakeBands(radius, size.height, atlas.levels).stable_level;
      Check(packed.height == look::LevelSize(size, level).height && packed.width <= atlas.size.width,
            "compact history does not contain its two stable levels");
    }
  }
  std::cout << "PASS recording lifetime, discard and compact Look history dimensions\n";
}

struct Gpu : native_nr_test::Gpu {
  color::ColorPipeline color;
  Gpu() : native_nr_test::Gpu(true, 10000u) {
    std::string error; Check(color.Initialize(device.Get(), &error), error.c_str());
  }
  void Barrier(ID3D12Resource* image, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to) {
    native_nr_test::Barrier(list.Get(), image, from, to);
  }
  ComPtr<ID3D12Resource> Texture(UINT width, UINT height, DXGI_FORMAT format, const void* data = nullptr, UINT pixel_bytes = 0,
                               D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) {
    return native_nr_test::Gpu::Texture(width, height, format, data, pixel_bytes,
        data ? native_nr_test::READ : native_nr_test::UAV, flags);
  }
  Read Readback(ID3D12Resource* image) {
    return native_nr_test::Gpu::Readback(image, native_nr_test::UAV, false);
  }
};

void EncodeFootprints() {
  Gpu gpu;
  unsigned cases = 0u;
  for (const auto& fixture : testing::EncodeFootprints()) for (bool padded : {false, true}) {
    const nr::Rect region{2u, 3u, fixture.full.width, fixture.full.height};
    const nr::Size atlas{fixture.full.width + 5u, fixture.full.height + 7u};
    const nr::Size canvas{fixture.work.width + (padded ? 3u : 0u), fixture.work.height + (padded ? 2u : 0u)};
    const auto source = testing::EncodeSource(fixture.full, atlas, region);
    const auto expected = testing::EncodeExpected(fixture);
    auto src = gpu.Texture(atlas.width, atlas.height, DXGI_FORMAT_R32G32B32A32_FLOAT, source.data(), 16u);
    auto model = gpu.Texture(canvas.width, canvas.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto change = gpu.Texture(fixture.work.width, fixture.work.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    const color::EncodePass encode{.source = src.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .model = model.Get(), .width = fixture.work.width, .height = fixture.work.height,
        .encoding = color::Encoding::SRGB, .region = region, .canvas = canvas, .foveation = fixture.grid};
    Check(gpu.color.RecordEncode(gpu.list.Get(), 0u, encode), "input footprint encode failed");
    gpu.Barrier(model.Get(), native_nr_test::UAV, native_nr_test::READ);
    Check(gpu.color.RecordChange(gpu.list.Get(), 0u, {.encode = encode, .nr_output = model.Get(), .change = change.Get()}),
          "input footprint change recomputation failed");
    const auto read = gpu.native_nr_test::Gpu::Readback(model.Get(), native_nr_test::READ);
    const auto edits = gpu.Readback(change.Get());
    gpu.Submit();
    void* mapped = nullptr; Hr(read.buffer->Map(0u, nullptr, &mapped));
    testing::CheckEncodeFootprint(fixture, expected, canvas, [&](size_t i) {
      return DirectX::PackedVector::XMConvertHalfToFloat(
          reinterpret_cast<const uint16_t*>(static_cast<const char*>(mapped) + (i / (4u * canvas.width)) * read.pitch)[i % (4u * canvas.width)]);
    }, Check);
    read.buffer->Unmap(0u, nullptr);
    Hr(edits.buffer->Map(0u, nullptr, &mapped));
    for (uint32_t y = 0u; y < fixture.work.height; ++y) {
      const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const char*>(mapped) + y * edits.pitch);
      for (uint32_t x = 0u; x < fixture.work.width; ++x) for (uint32_t c = 0u; c < 3u; ++c)
        Check(row[4u * x + c] == 0u, "encode and recomputed model input differ");
    }
    edits.buffer->Unmap(0u, nullptr);
    ++cases;
  }
  std::cout << "PASS " << cases << " D3D12 input footprints: true subpixel coverage, native axes, FOV, atlas, padding and exact recomputation\n";
}

void EdgeAwarePixels() {
  Gpu gpu;
  unsigned cases = 0u;
  for (const auto& fixture : testing::kUpstreamEdgeAwareCases) {
    const auto source = testing::EdgeAwareSource(fixture);
    std::array<uint16_t, 48> field{};
    for (size_t i = 0; i < 12; ++i) {
      field[4 * i] = DirectX::PackedVector::XMConvertFloatToHalf(fixture.constant ? .5f : testing::kEdgeChanges[i]);
      field[4 * i + 3] = DirectX::PackedVector::XMConvertFloatToHalf(fixture.fallback ? 10.f : testing::kEdgeGuides[i]);
    }
    auto src = gpu.Texture(fixture.width, fixture.height, DXGI_FORMAT_R32G32B32A32_FLOAT, source.data(), 16u);
    auto change = gpu.Texture(fixture.work_width, fixture.work_height, DXGI_FORMAT_R16G16B16A16_FLOAT, field.data(), 8u);
    auto compute = gpu.Texture(fixture.width, fixture.height, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto graphics = gpu.Texture(fixture.width, fixture.height, DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0u,
                                D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    color::ComputeDecodePass pass{.source = src.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .nr_output = change.Get(), .target = compute.Get(), .target_uav_format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .target_width = fixture.width, .target_height = fixture.height, .width = fixture.width, .height = fixture.height,
        .encoding = color::Encoding::SRGB, .upsampling = color::Upsampling::EDGE_AWARE};
    Check(gpu.color.RecordComputeDecode(gpu.list.Get(), 0u, pass), "upstream edge-aware compute decode failed");
    gpu.Barrier(src.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    gpu.Barrier(change.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    gpu.Barrier(graphics.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Check(gpu.color.RecordDecode(gpu.list.Get(), 2u, {.source = src.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .nr_output = change.Get(), .target = graphics.Get(), .target_view_format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .width = fixture.width, .height = fixture.height, .encoding = color::Encoding::SRGB,
        .upsampling = color::Upsampling::EDGE_AWARE}), "upstream edge-aware Present decode failed");
    gpu.Barrier(graphics.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const auto a = gpu.Readback(compute.Get()), c = gpu.Readback(graphics.Get());
    gpu.Submit();
    {
      const auto& read = a;
      void* mapped = nullptr; Hr(read.buffer->Map(0, nullptr, &mapped));
      for (uint32_t y = 0; y < fixture.height; ++y) {
        const auto* row = reinterpret_cast<const float*>(static_cast<const char*>(mapped) + y * read.pitch);
        for (uint32_t x = 0; x < fixture.width; ++x) {
          for (uint32_t channel = 0; channel < 3; ++channel) {
            Check(std::abs(row[4 * x + channel] - testing::CompactEdgeExpected(fixture, source, y * fixture.width + x)) < 2e-5f,
                  "compact edge-aware compute pixels differ from reference");
          }
          Check(row[4 * x + 3] == .375f, "edge-aware compute changed alpha");
        }
      }
      read.buffer->Unmap(0, nullptr);
    }
    void* mapped = nullptr; Hr(c.buffer->Map(0, nullptr, &mapped));
    for (uint32_t y = 0; y < fixture.height; ++y) {
      const auto* row = reinterpret_cast<const uint16_t*>(static_cast<const char*>(mapped) + y * c.pitch);
      for (uint32_t x = 0; x < fixture.width; ++x) {
        for (uint32_t channel = 0; channel < 3; ++channel) {
          Check(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(row[4 * x + channel]) - testing::CompactEdgeExpected(fixture, source, y * fixture.width + x)) < 5e-4f,
                "compact edge-aware Present pixels differ from reference");
        }
        Check(DirectX::PackedVector::XMConvertHalfToFloat(row[4 * x + 3]) == .375f, "edge-aware Present changed alpha");
      }
    }
    c.buffer->Unmap(0, nullptr);
    cases += 2u;
  }
  std::cout << "PASS " << cases << " D3D12 compact edge-aware cases: compute/Present, guide rejection, upstream fallback/constant goldens\n";
}

void CompactFootprints() {
  Gpu gpu;
  unsigned cases = 0u;
  for (const auto& fixture : testing::CompactFootprints()) for (const auto mode : {color::Upsampling::CLASSIC, color::Upsampling::EDGE_AWARE}) {
    const auto source = testing::CompactSource(fixture.full);
    const auto field = testing::CompactImpulse(fixture);
    const auto [w, h] = fixture.full;
    auto src = gpu.Texture(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, source.data(), 16u);
    auto change = gpu.Texture(fixture.work.width, fixture.work.height, DXGI_FORMAT_R16G16B16A16_FLOAT, field.data(), 8u);
    auto compute = gpu.Texture(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT);
    auto graphics = gpu.Texture(w, h, DXGI_FORMAT_R16G16B16A16_FLOAT, nullptr, 0u,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    Check(gpu.color.RecordComputeDecode(gpu.list.Get(), 0u, {
        .source = src.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT, .nr_output = change.Get(),
        .target = compute.Get(), .target_uav_format = DXGI_FORMAT_R32G32B32A32_FLOAT,
        .target_width = w, .target_height = h, .width = w, .height = h,
        .encoding = color::Encoding::SRGB, .upsampling = mode, .foveation = fixture.grid}), "compact compute decode failed");
    gpu.Barrier(src.Get(), native_nr_test::READ, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    gpu.Barrier(change.Get(), native_nr_test::READ, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    gpu.Barrier(graphics.Get(), native_nr_test::UAV, D3D12_RESOURCE_STATE_RENDER_TARGET);
    Check(gpu.color.RecordDecode(gpu.list.Get(), 2u, {
        .source = src.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT, .nr_output = change.Get(),
        .target = graphics.Get(), .target_view_format = DXGI_FORMAT_R16G16B16A16_FLOAT, .width = w, .height = h,
        .encoding = color::Encoding::SRGB, .upsampling = mode, .foveation = fixture.grid}), "compact Present decode failed");
    gpu.Barrier(graphics.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, native_nr_test::UAV);
    const auto a = gpu.Readback(compute.Get()), b = gpu.Readback(graphics.Get());
    gpu.Submit();
    void* mapped = nullptr; Hr(a.buffer->Map(0u, nullptr, &mapped));
    testing::CheckCompactFootprint(fixture, [&](size_t i) {
      return reinterpret_cast<const float*>(static_cast<const char*>(mapped) + (i / (4u * w)) * a.pitch)[i % (4u * w)];
    }, 2e-5f, Check);
    a.buffer->Unmap(0u, nullptr);
    Hr(b.buffer->Map(0u, nullptr, &mapped));
    testing::CheckCompactFootprint(fixture, [&](size_t i) {
      return DirectX::PackedVector::XMConvertHalfToFloat(
          reinterpret_cast<const uint16_t*>(static_cast<const char*>(mapped) + (i / (4u * w)) * b.pitch)[i % (4u * w)]);
    }, 5e-4f, Check);
    b.buffer->Unmap(0u, nullptr);
    cases += 2u;
  }
  std::cout << "PASS " << cases << " D3D12 compact footprints: Classic/edge-aware, compute/Present, native axes, FOV centre/ramp/edge and 5K odd parity\n";
}

void GpuReportThrottle() {
  using Window = color::detail::HudGpuReportWindow;
  using namespace std::chrono_literals;
  const Window::Clock::time_point start{};
  Window window;
  window.last_report = start;
  color::HudGpuSample sample{.width = 640u, .height = 360u, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
  const auto fill = [&](auto now, bool expected) {
    for (size_t i = 0u; i < Window::SAMPLES; ++i) {
      sample.ms[0] = double(i);
      Check(window.Push(sample, now) == (expected && i + 1u == Window::SAMPLES), "GPU summary throttle/window incorrect");
      Check(window.samples.size() <= Window::SAMPLES, "GPU summary window grew beyond its bound");
    }
  };
  for (unsigned i = 0u; i < 100u; ++i) fill(start + 9s, false);
  fill(start + 10s, true);
  fill(start + 19s, false);
  fill(start + 20s, true);
  sample.width = 1280u;
  Check(!window.Push(sample, start + 30s) && window.samples.size() == 1u, "resize mixed GPU report windows");
  sample.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
  Check(!window.Push(sample, start + 30s) && window.samples.size() == 1u, "format change mixed GPU report windows");
  for (size_t i = 1u; i < Window::SAMPLES; ++i)
    Check(window.Push(sample, start + 30s) == (i + 1u == Window::SAMPLES), "GPU report lost samples after format change");
  Check(window.last_report == start + 30s, "GPU report throttle did not advance after emission");
  std::cout << "PASS GPU summary 10-second throttle, bounded windows and size/format resets\n";
}

void PresentGpuTiming() {
  native_nr_test::Gpu gpu;
  auto timeline = nr::Timeline::CreateD3D12(gpu.device.Get());
  Check(timeline != nullptr, "Present timing timeline unavailable");
  testing::IdentityHost host;
  nr::Session session(host, *timeline);
  session.SetEnabled(true); session.NoteFrameSize({640u, 360u});
  for (unsigned i = 0u; i < 1000u && session.State() != nr::SessionState::ACTIVE; ++i) { session.Tick(); Sleep(1u); }
  Check(session.State() == nr::SessionState::ACTIVE, "Present timing identity session unavailable");
  {
    sources::NrPipeline pipeline(gpu.device.Get(), session, *timeline);
    std::string error; Check(pipeline.Initialize(&error), error.c_str());
    std::vector<uint8_t> pixels(size_t(640u) * 360u * 4u, 96u);
    auto target = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, pixels.data(), 4u,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    gpu.Submit();
    unsigned recordings = 0u, expected_samples = 0u, sampled = 0u;
    size_t window_samples = 0u;
    const auto consume = [&] {
      const auto samples = testing::HudGpuTimingProbe::Samples(pipeline);
      if (samples.size() < window_samples) window_samples = 0u;  // completed 120-sample window rolled over
      for (size_t i = window_samples; i < samples.size(); ++i) {
        const auto& sample = samples[i];
        ++sampled;
        const uint32_t expected = (1u << unsigned(color::HudGpuStage::TOTAL)) | (1u << unsigned(color::HudGpuStage::SOURCE_COPY))
            | (1u << unsigned(color::HudGpuStage::ENCODE)) | (1u << unsigned(color::HudGpuStage::NR))
            | (1u << unsigned(color::HudGpuStage::LOOK)) | (1u << unsigned(color::HudGpuStage::DECODE));
        Check(!sample.hud && !sample.fused && sample.stages == expected, "ordinary NR timing included HUD stages or lost a stage");
        Check(sample.width == 640u && sample.height == 360u && sample.TailMs() <= sample.ms[0], "ordinary NR timing has invalid extent/total");
      }
      if (!samples.empty()) {
        double nr_ms = 0., total_ms = 0.;
        uint32_t stage = 0u;
        Check(pipeline.GpuTiming(nr_ms, total_ms, stage) && stage == 2u
            && nr_ms == samples.back().ms[static_cast<uint32_t>(color::HudGpuStage::NR)]
            && total_ms == samples.back().ms[static_cast<uint32_t>(color::HudGpuStage::TOTAL)],
            "panel readout differs from the latest GPU timestamp measurement");
      }
      window_samples = samples.size();
    };
    for (unsigned i = 0u; i < 126u; ++i) {
      timeline->BeginFrame(gpu.queue.Get());
      host.fail_next_evaluate = i == 1u || i == 17u;
      nr::Controls controls;
      if (i == 2u) controls.intensity = 0.f;
      const auto result = pipeline.RecordPresent(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::SRGB},
          controls, false, {}, {}, gpu.queue.Get());
      Check(result.nr_applied == (i != 1u && i != 2u && i != 17u), "ordinary timed NR did not preserve failure/skip behaviour");
      if (i != 2u && recordings++ % 16u == 0u && result.nr_applied) ++expected_samples;
      consume();
      gpu.Submit();
    }
    timeline->BeginFrame(gpu.queue.Get()); gpu.Submit(); consume();
    Check(sampled == expected_samples && sampled == 7u, "ordinary NR timing lost its one-in-sixteen cadence or counted skipped frames");
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS ordinary Present GPU stage timings, one-in-sixteen sampling and failure/skip filtering\n";
}

void SplitGpuTiming() {
  native_nr_test::Gpu gpu;
  auto timeline = nr::Timeline::CreateD3D12(gpu.device.Get());
  Check(timeline != nullptr, "split timing timeline unavailable");
  testing::IdentityHost host;
  nr::Session session(host, *timeline);
  session.SetPassCount(2u);
  session.SetEnabled(true); session.NoteFrameSize({640u, 360u});
  for (unsigned i = 0u; i < 1000u && session.State() != nr::SessionState::ACTIVE; ++i) { session.Tick(); Sleep(1u); }
  Check(session.State() == nr::SessionState::ACTIVE, "split timing identity session unavailable");
  {
    sources::NrPipeline pipeline(gpu.device.Get(), session, *timeline);
    std::string error; Check(pipeline.Initialize(&error), error.c_str());
    std::vector<uint8_t> pixels(size_t(640u) * 360u * 4u, 96u);
    auto uav = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, pixels.data(), 4u,
        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto target = gpu.Texture(640u, 360u, DXGI_FORMAT_R8G8B8A8_UNORM, pixels.data(), 4u,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    gpu.Submit();
    for (unsigned i = 0u; i < 33u; ++i) {
      timeline->BeginFrame(gpu.queue.Get());
      const std::array tokens{timeline->IssueToken()};
      Check(pipeline.RecordUav(gpu.list.Get(), {.resource = uav.Get(), .encoding = color::Encoding::SRGB}, {}, {}, {},
          {.slice = {.stage = 1u, .first = 0u, .count = 1u}, .set = 0u}).nr_applied, "split timed After DLSS failed");
      double nr_ms = 0., total_ms = 0.; uint32_t stage = 99u;
      (void)pipeline.GpuTiming(nr_ms, total_ms, stage);
      Check(stage == 1u, "After DLSS timing was labelled as another stage");
      Check(pipeline.RecordPresent(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::SRGB}, {}, false, {},
          {.slice = {.stage = 2u, .first = 1u, .count = 1u}, .set = 1u}, gpu.queue.Get()).nr_applied, "split timed Present failed");
      timeline->Submit(tokens, gpu.queue.Get(), GetCurrentThreadId(), std::chrono::steady_clock::now());
      gpu.Submit();
      timeline->StampThread(GetCurrentThreadId());
      timeline->ReleaseRecordings(tokens);
    }
    timeline->BeginFrame(gpu.queue.Get()); gpu.Submit();
    Check(testing::HudGpuTimingProbe::Samples(pipeline, 1u).size() == 3u, "split After DLSS lost its independent sampling cadence");
    Check(testing::HudGpuTimingProbe::Samples(pipeline, 2u).size() == 3u, "split Present was starved by the earlier stage");
    double nr_ms = 0., total_ms = 0.; uint32_t stage = 99u;
    Check(pipeline.GpuTiming(nr_ms, total_ms, stage) && stage == 2u && total_ms >= nr_ms,
          "split timing did not report the named Present stage");
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS split After DLSS/Present independent one-in-sixteen GPU samples and stage labels\n";
}

void ColorHistory() {
  Gpu gpu;
  testing::IdentityHost host;
  nr::Timeline timeline([] { return UINT64_MAX; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  nr::Session session(host, timeline);
  session.SetEnabled(true); session.NoteFrameSize({640u, 360u});
  for (unsigned i = 0u; i < 1000u && session.State() != nr::SessionState::ACTIVE; ++i) { session.Tick(); Sleep(1u); }
  Check(session.State() == nr::SessionState::ACTIVE, "identity session unavailable");
  {
    sources::NrPipeline pipeline(gpu.device.Get(), session, timeline);
    std::string error; Check(pipeline.Initialize(&error), error.c_str());
    {
      sources::LookConfig stabilize;
      stabilize.look.stabilize_change = true;
      pipeline.SetLookConfig(stabilize);
      constexpr nr::Size size{320u, 180u};
      std::vector<uint16_t> input(size.Pixels() * 4u);
      for (size_t i = 0u; i < input.size(); ++i) input[i] = DirectX::PackedVector::XMConvertFloatToHalf(float(i % 256u) / 256.f);
      const auto source = gpu.Texture(size.width, size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, input.data(), 8u);
      const auto motion = gpu.Texture(size.width, size.height, DXGI_FORMAT_R16G16_FLOAT, input.data(), 4u);
      const sources::UavTarget pre_sr{.resource = source.Get(), .region = {.width = size.width, .height = size.height}, .encoding = color::Encoding::SRGB};
      const auto result = pipeline.RecordPreSr(gpu.list.Get(), pre_sr, {.motion = {.resource = motion.Get()}}, nr::Controls{}, {});
      Check(result.nr_applied && result.motion_source == sources::MotionSource::DIRECT, "D3D12 sub-floor pre-SR did not run with motion");
      ID3D12Resource* const out = pipeline.PrivateColor();
      Check(out && out->GetDesc().Width == size.width && out->GetDesc().Height == size.height, "D3D12 returned the canvas instead of the original surface size");
      gpu.Barrier(out, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      const auto output = gpu.Readback(out);
      gpu.Submit();
      void* mapped = nullptr; Hr(output.buffer->Map(0u, nullptr, &mapped));
      for (uint32_t y = 0u; y < size.height; ++y) {
        Check(std::memcmp(static_cast<const std::byte*>(mapped) + y * output.pitch,
                          input.data() + y * size.width * 4u, size.width * 8u) == 0, "D3D12 padded identity changed original pixels");
      }
      output.buffer->Unmap(0u, nullptr);
      std::cout << "PASS D3D12 pre-SR padding with motion and unchanged active pixels\n";
    }
    std::vector<uint16_t> pixels(size_t(640u) * 360u * 4u, DirectX::PackedVector::XMConvertFloatToHalf(.25f));
    auto target = gpu.Texture(640u, 360u, DXGI_FORMAT_R16G16B16A16_FLOAT, pixels.data(), 8u);
    gpu.Barrier(target.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    sources::LookConfig config;
    const auto frame = [&](color::Primaries primaries, bool reset, bool expected) {
      config.fixes.primaries = primaries; pipeline.SetLookConfig(config);
      const auto result = pipeline.RecordUav(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::LINEAR_BT709},
                                              {.reset_hint = reset}, nr::Controls{});
      Check(result.nr_applied, "colour-history frame did not apply NR");
      Check(!host.resets.empty() && host.resets.back() == expected, "colour basis or explicit reset was lost/repeated");
      gpu.Submit();
    };
    frame(color::Primaries::AUTO, false, true);
    frame(color::Primaries::BT709, false, false);  // the same resolved primaries
    frame(color::Primaries::BT2020, false, true);
    frame(color::Primaries::BT2020, false, false);
    frame(color::Primaries::AP1, false, true);
    frame(color::Primaries::AP1, true, true); frame(color::Primaries::AP1, true, true);
    frame(color::Primaries::AP1, false, false);
    host.fail_next_evaluate = true;
    const auto failed = pipeline.RecordUav(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::LINEAR_BT709},
                                            {.reset_hint = false}, nr::Controls{});
    Check(!failed.nr_applied, "injected failed evaluation was reported as applied");
    gpu.Submit();
    const auto recovered = pipeline.RecordUav(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::LINEAR_BT709},
                                               {.reset_hint = false}, nr::Controls{});
    Check(recovered.nr_applied && host.resets.back(), "failed evaluation history was not reset on recovery");
    gpu.Submit();
    const auto after_recovery = pipeline.RecordUav(gpu.list.Get(), {.resource = target.Get(), .encoding = color::Encoding::LINEAR_BT709},
                                                    {.reset_hint = false}, nr::Controls{});
    Check(after_recovery.nr_applied && !host.resets.back(), "recovery reset repeated after a successful frame");
    gpu.Submit();
    // Exercise real meter dispatches and the persistently mapped check ring, including retirement and recreation.
    for (const float blend : {.8f, .8f, 0.f, .8f, 1.f, .8f, .8f, 1.f}) {
      const auto previous = pipeline.LastExposure();
      config.fixes.auto_blend = blend;
      pipeline.SetLookConfig(config);
      const auto exposed = pipeline.RecordUav(gpu.list.Get(),
          {.resource = target.Get(), .encoding = color::Encoding::LINEAR_BT709, .exposure_factor = .5f}, {}, nr::Controls{});
      Check(exposed.nr_applied, "exposure transition did not apply NR");
      const auto report = pipeline.LastExposure();
      Check(report.use == (blend == 1.f ? sources::ExposureUse::METERED : blend == 0.f ? sources::ExposureUse::GAME : sources::ExposureUse::BLEND),
            "GPU exposure endpoint selected the wrong source");
      if (report.use == sources::ExposureUse::BLEND) {
        const bool expected_gap = previous.use == sources::ExposureUse::BLEND || previous.use == sources::ExposureUse::GAME;
        Check(report.gap.has_value() == expected_gap, "mapped exposure checks were lost or survived pure-meter retirement");
      }
      gpu.Submit();
    }
    std::cout << "PASS D3D12 exposure endpoints, persistent readback and probe retirement/recreation\n";
    pipeline.ReleaseIntermediates(); timeline.Flush(std::chrono::milliseconds(0));
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS resolved colour-basis history invalidation and consecutive explicit resets\n";
}

void LookHistory() {
  Gpu gpu;
  constexpr nr::Size image{67u, 53u};
  const auto atlas = look::MakeAtlas(image);
  unsigned cases = 0u;
  for (const float radius : {0.f, 2.f, 12.f, 50.f}) for (const bool motion : {false, true}) for (const bool reset : {false, true}) {
    const auto bands = look::MakeBands(radius, image.height, atlas.levels);
    const auto packed_size = look::LowHistorySize(atlas, radius);
    const auto offset = look::LevelOffset(image, bands.stable_level);
    const auto half = [](float f) { return DirectX::PackedVector::XMConvertFloatToHalf(f); };
    std::vector<uint16_t> gauss(size_t(atlas.size.Pixels()) * 4u), previous(gauss.size()), packed(size_t(packed_size.Pixels()) * 4u);
    for (size_t i = 0u; i < gauss.size(); ++i) { gauss[i] = half(float((i * 79u) % 503u) / 1024.f); previous[i] = half(float((i * 31u) % 503u) / 1024.f); }
    for (UINT y = 0u; y < packed_size.height; ++y)
      std::memcpy(packed.data() + size_t(y) * packed_size.width * 4u, previous.data() + (size_t(y) * atlas.size.width + offset) * 4u, packed_size.width * 8u);
    std::vector<uint16_t> changes(size_t(image.Pixels()) * 4u), basis(size_t(image.Pixels()) * 2u), vectors(basis.size()), peaks(size_t(atlas.size.Pixels()), half(.8f));
    for (size_t i = 0u; i < changes.size(); ++i) changes[i] = half(float(int((i * 53u) % 461u) - 230) / 1024.f);
    for (size_t i = 0u; i < vectors.size(); ++i) vectors[i] = half(i % 2u ? -.45f : .3f);
    auto g = gpu.Texture(atlas.size.width, atlas.size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, gauss.data(), 8u);
    auto peak = gpu.Texture(atlas.size.width, atlas.size.height, DXGI_FORMAT_R16_FLOAT, peaks.data(), 2u);
    auto chroma = gpu.Texture(image.width, image.height, DXGI_FORMAT_R16G16_FLOAT, basis.data(), 4u);
    auto mv = gpu.Texture(image.width, image.height, DXGI_FORMAT_R16G16_FLOAT, vectors.data(), 4u);
    // CPU reference for the two compact levels; no production legacy-atlas mode is needed.
    auto expected = packed;
    const auto value = [&](const auto& data, size_t i) { return DirectX::PackedVector::XMConvertHalfToFloat(data[i]); };
    for (uint32_t level = bands.stable_level; level <= std::min(bands.stable_level + 1u, atlas.levels); ++level) {
      const auto size = look::LevelSize(image, level);
      const auto base = look::LevelOffset(image, level);
      for (uint32_t y = 0; y < size.height; ++y) for (uint32_t x = 0; x < size.width; ++x) {
        const float px = std::clamp(float(x) + (motion ? value(vectors, 0) * size.width / image.width : 0.f), 0.f, float(size.width - 1));
        const float py = std::clamp(float(y) + (motion ? value(vectors, 1) * size.height / image.height : 0.f), 0.f, float(size.height - 1));
        const uint32_t x0 = uint32_t(px), y0 = uint32_t(py);
        const uint32_t x1 = std::min(x0 + 1, size.width - 1), y1 = std::min(y0 + 1, size.height - 1);
        const size_t i = (size_t(y) * atlas.size.width + base + x) * 4u;
        std::array<float, 4> history{};
        for (uint32_t c = 0; c < 4; ++c) {
          const auto tap = [&](uint32_t xx, uint32_t yy) { return value(previous, (size_t(yy) * atlas.size.width + base + xx) * 4u + c); };
          history[c] = std::lerp(std::lerp(tap(x0, y0), tap(x1, y0), px - x0), std::lerp(tap(x0, y1), tap(x1, y1), px - x0), py - y0);
        }
        const float weight = reset ? 1.f : motion ? 1.f - .8f * (1.f - look::SmoothStep(.25f, 1.f, std::abs(value(gauss, i + 3u) - history[3]))) : .2f;
        for (uint32_t c = 0; c < 4; ++c)
          expected[(size_t(y) * packed_size.width + base - offset + x) * 4u + c] = half(history[c] + weight * (value(gauss, i + c) - history[c]));
      }
    }
    auto reference_history = gpu.Texture(packed_size.width, packed_size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, expected.data(), 8u);
    auto previous_small = gpu.Texture(packed_size.width, packed_size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, packed.data(), 8u);
    auto compact_history = gpu.Texture(packed_size.width, packed_size.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    const std::array<float, 4> zero{};
    auto small_state = gpu.Texture(1u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, zero.data(), 16u);
    gpu.Barrier(small_state.Get(), native_nr_test::READ, native_nr_test::UAV);
    color::StabilizePass stabilize{.gauss = g.Get(), .previous = previous_small.Get(), .current = compact_history.Get(), .state = small_state.Get(),
      .atlas = atlas, .bands = bands, .rate = .2f, .motion_mode = motion, .reset = reset,
      .motion = {.vectors = {.resource = mv.Get(), .rect = {.width = image.width, .height = image.height}}, .view_format = DXGI_FORMAT_R16G16_FLOAT}};
    Check(gpu.color.RecordStabilize(gpu.list.Get(), 1u, stabilize), "packed history stabilization failed");
    gpu.Barrier(compact_history.Get(), native_nr_test::UAV, native_nr_test::READ);
    auto reference = gpu.Texture(image.width, image.height, DXGI_FORMAT_R16G16B16A16_FLOAT, changes.data(), 8u);
    auto compact = gpu.Texture(image.width, image.height, DXGI_FORMAT_R16G16B16A16_FLOAT, changes.data(), 8u);
    for (auto* resource : {reference.Get(), compact.Get()}) gpu.Barrier(resource, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color::ShapePass shape{.change = reference.Get(), .basis = chroma.Get(), .gauss = g.Get(), .peaks = peak.Get(), .history = reference_history.Get(),
      .atlas = atlas, .bands = bands, .settings = {.tone = .7f, .detail = .8f, .halo = .3f}};
    Check(gpu.color.RecordShape(gpu.list.Get(), 0u, shape), "reference history shape failed");
    shape.change = compact.Get(); shape.history = compact_history.Get();
    Check(gpu.color.RecordShape(gpu.list.Get(), 1u, shape), "packed history shape failed");
    const auto a = gpu.Readback(reference.Get()), b = gpu.Readback(compact.Get()); gpu.Submit();
    void *pa = nullptr, *pb = nullptr; Hr(a.buffer->Map(0u, nullptr, &pa)); Hr(b.buffer->Map(0u, nullptr, &pb));
    for (UINT y = 0u; y < image.height; ++y) for (UINT x = 0u; x < image.width * 4u; ++x) {
      const auto av = reinterpret_cast<const uint16_t*>(static_cast<const std::byte*>(pa) + y * a.pitch)[x];
      const auto bv = reinterpret_cast<const uint16_t*>(static_cast<const std::byte*>(pb) + y * b.pitch)[x];
      Check(std::abs(DirectX::PackedVector::XMConvertHalfToFloat(av) - DirectX::PackedVector::XMConvertHalfToFloat(bv)) < .0005f,
            "compact Look history disagrees with CPU reference");
    }
    a.buffer->Unmap(0u, nullptr); b.buffer->Unmap(0u, nullptr); ++cases;
  }
  std::cout << "PASS " << cases << " GPU/CPU compact Look history cases: radius, motion reprojection, reset and shaped output" << std::endl;
}


void LookSceneCutGpu() {
  Gpu gpu;
  constexpr nr::Size image{64u, 64u};
  const auto atlas = look::MakeAtlas(image);
  const auto top = look::LevelSize(image, atlas.levels);
  const auto base = look::LevelOffset(image, atlas.levels);
  const auto history_size = look::LowHistorySize(atlas, 2.f);
  std::vector<uint16_t> history(history_size.Pixels() * 4u);
  for (float mean : {0.f, 1.5f, 2.f, -2.f}) {
    std::vector<uint16_t> pixels(atlas.size.Pixels() * 4u);
    for (uint32_t y = 0u; y < top.height; ++y) for (uint32_t x = 0u; x < top.width; ++x)
      pixels[(size_t(y) * atlas.size.width + base + x) * 4u + 3u] =
          DirectX::PackedVector::XMConvertFloatToHalf(mean + (((x + y) & 1u) ? 1.f : -1.f));
    const std::array<float, 4> previous{0.f, 0.f, 1.f, 0.f};
    auto gauss = gpu.Texture(atlas.size.width, atlas.size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, pixels.data(), 8u);
    auto old_history = gpu.Texture(history_size.width, history_size.height, DXGI_FORMAT_R16G16B16A16_FLOAT, history.data(), 8u);
    auto current = gpu.Texture(history_size.width, history_size.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    auto state = gpu.Texture(1u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, previous.data(), 16u);
    gpu.Barrier(state.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Check(gpu.color.RecordStabilize(gpu.list.Get(), 0u,
        {.gauss = gauss.Get(), .previous = old_history.Get(), .current = current.Get(), .state = state.Get(), .atlas = atlas,
         .bands = look::MakeBands(2.f, image.height, atlas.levels), .rate = .25f}), "Look scene-cut dispatch failed");
    const auto read = gpu.Readback(state.Get()); gpu.Submit();
    void* mapped = nullptr; Hr(read.buffer->Map(0u, nullptr, &mapped));
    const auto* values = static_cast<const float*>(mapped);
    Check((values[1] > .5f) == (std::abs(mean) > 1.5f) && values[3] == 0.f, "GPU Look cut did not follow upstream mean-only detection");
    read.buffer->Unmap(0u, nullptr);
  }
  std::cout << "PASS GPU Look ignores spread-only changes and uses upstream mean cuts with compact histories\n";
}

void ChangeStabilizeGpu() {
  Gpu gpu;
  testing::CheckChangeStabilityGpu([&](const testing::ChangeStabilityCase& c) {
    auto case_input = gpu.Texture(c.image.width, c.image.height, DXGI_FORMAT_R16G16B16A16_FLOAT, c.change.data(), 8u);
    auto old = gpu.Texture(c.image.width, c.image.height, DXGI_FORMAT_R16G16B16A16_FLOAT, c.previous.data(), 8u);
    auto mv = gpu.Texture(c.motion_size.width, c.motion_size.height, DXGI_FORMAT_R16G16_FLOAT, c.motion.data(), 4u);
    auto output = gpu.Texture(c.image.width, c.image.height, DXGI_FORMAT_R16G16B16A16_FLOAT);
    Check(gpu.color.RecordChangeStabilize(gpu.list.Get(), 0u,
        {.change = case_input.Get(), .previous = old.Get(), .current = output.Get(), .image = c.image,
         .rate = c.rate, .reset = c.reset,
         .motion = {.vectors = {c.vectors ? mv.Get() : nullptr, c.motion_rect}, .view_format = DXGI_FORMAT_R16G16_FLOAT}, .flat_denoise = c.flat}), "D3D12 NR stability dispatch failed");
    const auto read = gpu.Readback(output.Get()); gpu.Submit();
    void* mapped = nullptr; Hr(read.buffer->Map(0u, nullptr, &mapped));
    std::vector<uint16_t> pixels(c.change.size());
    for (uint32_t y = 0u; y < c.image.height; ++y) std::memcpy(pixels.data() + size_t(y) * c.image.width * 4u,
        static_cast<const char*>(mapped) + size_t(y) * read.pitch, size_t(c.image.width) * 8u);
    read.buffer->Unmap(0u, nullptr); return pixels;
  }, Check);
  std::cout << "PASS D3D12 NR stability: history validation, motion, flat filtering, fixed 60 ms and multi-frame flicker/trails\n";
}

void PerPassStrengthsGpu() {
  Gpu gpu;
  auto a_ref = testing::ResolvePixels(false), b_ref = testing::ResolvePixels(true);
  auto a = gpu.Texture(testing::RESOLVE_WIDTH, testing::RESOLVE_HEIGHT, DXGI_FORMAT_R16G16B16A16_FLOAT, a_ref.data(), 8u);
  auto b = gpu.Texture(testing::RESOLVE_WIDTH, testing::RESOLVE_HEIGHT, DXGI_FORMAT_R16G16B16A16_FLOAT, b_ref.data(), 8u);
  std::vector<Gpu::Read> reads;
  std::vector<std::vector<uint16_t>> expected;
  for (size_t i = 0u; i < testing::PASS_STRENGTHS.size(); ++i) {
    const bool swapped = i % 2u != 0u;
    auto* given = swapped ? b.Get() : a.Get(); auto* returned = swapped ? a.Get() : b.Get();
    const auto strengths = testing::PASS_STRENGTHS[i];
    testing::ResolveReference(swapped ? b_ref : a_ref, swapped ? a_ref : b_ref, strengths);
    expected.push_back(swapped ? a_ref : b_ref);
    gpu.Barrier(returned, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    Check(gpu.color.RecordResolve(gpu.list.Get(), 0u,
        {.given = given, .returned = returned, .size = {testing::RESOLVE_WIDTH, testing::RESOLVE_HEIGHT},
         .transfer_strength = strengths[0], .color_strength = strengths[1], .swapped = swapped}), "D3D12 per-pass resolve failed");
    reads.push_back(gpu.Readback(returned));
    gpu.Barrier(returned, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  }
  gpu.Submit();
  for (size_t i = 0u; i < reads.size(); ++i) {
    void* mapped = nullptr; Hr(reads[i].buffer->Map(0u, nullptr, &mapped));
    for (uint32_t y = 0u; y < testing::RESOLVE_HEIGHT; ++y)
      testing::CheckResolved(reinterpret_cast<const uint16_t*>(static_cast<const std::byte*>(mapped) + y * reads[i].pitch),
                             expected[i].data() + y * testing::RESOLVE_WIDTH * 4u, testing::RESOLVE_WIDTH * 4u);
    reads[i].buffer->Unmap(0u, nullptr);
  }
  std::cout << "PASS D3D12 nine alternating per-pass strength dispatches against CPU reference, including alpha\n";
}

void ExposureBlendRateLimitGpu() {
  Gpu gpu;
  constexpr UINT width = 64u, height = 64u;
  std::vector<float> source(size_t(width) * height * 4u);
  for (size_t i = 0; i < source.size(); i += 4u) {
    source[i] = source[i + 1u] = source[i + 2u] = .18f;
    source[i + 3u] = 1.f;
  }
  const std::array<float, 8> zero_state{};
  auto state = gpu.Texture(2u, 1u, DXGI_FORMAT_R32G32B32A32_FLOAT, zero_state.data(), 16u);
  auto game = gpu.Texture(1u, 1u, DXGI_FORMAT_R32_FLOAT);
  gpu.Barrier(state.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  bool state_in_copy = false;
  bool game_initialized = false;
  const auto frame = [&](float game_value, float weight, bool snap, float source_stops = 0.f, bool smooth = true) {
    for (size_t i = 0u; i < source.size(); i += 4u) source[i] = source[i + 1u] = source[i + 2u] = .18f * std::exp2(source_stops);
    auto image = gpu.Texture(width, height, DXGI_FORMAT_R32G32B32A32_FLOAT, source.data(), 16u);
    auto upload = gpu.Buffer(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT, D3D12_HEAP_TYPE_UPLOAD);
    void* mapped = nullptr; Hr(upload->Map(0u, nullptr, &mapped)); std::memcpy(mapped, &game_value, sizeof(game_value)); upload->Unmap(0u, nullptr);
    gpu.Barrier(game.Get(), game_initialized ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource = upload.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = {.Offset = 0u, .Footprint = {.Format = DXGI_FORMAT_R32_FLOAT, .Width = 1u, .Height = 1u, .Depth = 1u, .RowPitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT}};
    D3D12_TEXTURE_COPY_LOCATION dst{}; dst.pResource = game.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    gpu.list->CopyTextureRegion(&dst, 0u, 0u, 0u, &src, nullptr);
    gpu.Barrier(game.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    game_initialized = true;
    if (state_in_copy) gpu.Barrier(state.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    color::MeterPass pass{.source = image.Get(), .source_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT, .region = {0u, 0u, width, height},
      .encoding = color::Encoding::LINEAR_BT709, .state = state.Get(), .snap = snap, .smooth = smooth, .brighter_rate = 2.f, .darker_rate = 2.f,
      .frame_seconds = .1f, .probe = true, .game_exposure = game.Get(), .game_exposure_factor = 1.f, .game_weight = weight};
    Check(gpu.color.RecordMeter(gpu.list.Get(), 0u, pass), "D3D12 meter dispatch failed");
    auto read = gpu.Readback(state.Get()); state_in_copy = true; gpu.Submit();
    void* result = nullptr; Hr(read.buffer->Map(0u, nullptr, &result));
    const auto* values = static_cast<const float*>(result);
    const float applied = std::log2(values[0]); const float meter = values[1];
    read.buffer->Unmap(0u, nullptr);
    return std::pair{applied, meter};
  };
  testing::CheckExposureAdaptation(frame, "D3D12");
  std::cout << "PASS D3D12 exposure: final blend rate limit, independent meter, direct-game endpoint, drift, cuts and adaptation Off\n";
}

void DepthRingLifetime() {
  native_nr_test::Gpu gpu;
  uint64_t completed = 100u;
  nr::Timeline timeline([&] { return completed; }, [](auto*, auto) {}, [](auto, auto) { return true; });
  timeline.SetTokenProbe([](uint64_t) { return true; });
  testing::IdentityHost host; nr::Session session(host, timeline);
  session.SetEnabled(true); session.NoteFrameSize({640u, 360u}); session.Tick();
  Check(session.State() == nr::SessionState::ACTIVE, "depth ring session unavailable");
  {
    sources::NrPipeline pipeline(gpu.device.Get(), session, timeline);
    std::string error; Check(pipeline.Initialize(&error), error.c_str());
    std::vector<float> values(32u * 32u, .625f);
    auto depth = gpu.Texture(32u, 32u, DXGI_FORMAT_R32_TYPELESS, values.data(), 4u, native_nr_test::READ, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    gpu.Submit();
    const auto unrelated = timeline.IssueToken(); timeline.Poll();  // completed, but still executable
    std::array<uint64_t, 4> pinned{};
    for (size_t i = 0u; i < pinned.size(); ++i) {
      timeline.BeginFrame(gpu.queue.Get());
      pinned[i] = timeline.IssueToken();
      Check(pipeline.RecordDepthCopy(gpu.list.Get(), {.resource = depth.Get()}, false, {}), "depth ring initial capture failed");
      gpu.Submit(); timeline.Poll();
    }
    Check(!pipeline.RecordDepthCopy(gpu.list.Get(), {.resource = depth.Get()}, false, {}), "depth ring overwrote an executable writer");
    timeline.ReleaseRecordings(std::span<const uint64_t>{pinned}.subspan(1u));
    const auto frames = testing::NrPipelineProbe::DepthFrames(pipeline);
    size_t held = 0u;
    while (held < 4u && testing::NrPipelineProbe::DepthWriter(pipeline, held).recording_token != pinned[0]) ++held;
    Check(held < 4u, "depth ring lost writer ownership");
    for (unsigned i = 0u; i < 16u; ++i) {
      timeline.BeginFrame(gpu.queue.Get());
      const auto token = timeline.IssueToken();
      Check(pipeline.RecordDepthCopy(gpu.list.Get(), {.resource = depth.Get()}, true, {}), "unrelated executable list starved depth ring");
      gpu.Submit(); timeline.ReleaseRecordings({&token, 1u}); timeline.Poll();
      Check(testing::NrPipelineProbe::DepthFrames(pipeline)[held] == frames[held], "redirect overwrote the pinned writer");
    }
    timeline.ReleaseRecordings(pinned);
    for (size_t i = 0u; i < 4u; ++i) testing::NrPipelineProbe::DepthRead(pipeline, i, {.frame = 101u});
    Check(!pipeline.RecordDepthCopy(gpu.list.Get(), {.resource = depth.Get()}, false, {}), "depth ring overwrote outstanding Present reads");
    completed = 101u; timeline.Poll();
    const auto token = timeline.IssueToken();
    Check(pipeline.RecordDepthCopy(gpu.list.Get(), {.resource = depth.Get()}, false, {}), "completed readers did not unblock depth ring");
    const auto read = gpu.Readback(testing::NrPipelineProbe::DepthTexture(pipeline, 0u), native_nr_test::READ);
    gpu.Submit();
    Check(read.At<float>(0u, 0u) == .625f, "depth ring changed sampled depth");
    timeline.ReleaseRecordings({&token, 1u});
    timeline.ReleaseRecordings({&unrelated, 1u}); timeline.Poll();
  }
  session.OnDeviceDestroyed();
  std::cout << "PASS production depth ring: unrelated recordings, replayable writers, slot redirection and outstanding Present readers\n";
}

void FoveatedForeground() {
  Gpu gpu;
  constexpr UINT full = 64, side = 33;
  const nr::foveation::Grid grid{nr::foveation::MakeAxis(full, 32, 8, .5f), {}};
  Check(grid.active(), "missing test grid");
  for (bool reverse : {false, true}) {
    std::vector<float> depth(full * full, .5f), mv(full * full * 2u, 0.f);
    const UINT near_pixel = 31u * full + 31u;
    depth[near_pixel] = reverse ? .9f : .1f;
    mv[near_pixel * 2u + 1u] = 2.f;
    auto z = gpu.Texture(full, full, DXGI_FORMAT_R32_FLOAT, depth.data(), 4);
    auto vectors = gpu.Texture(full, full, DXGI_FORMAT_R32G32_FLOAT, mv.data(), 8);
    auto z_out = gpu.Texture(side, side, DXGI_FORMAT_R32_FLOAT);
    auto mv_out = gpu.Texture(side, side, DXGI_FORMAT_R16G16_FLOAT);
    constexpr nr::Rect region{0, 0, full, full};
    constexpr nr::Size size{side, side};
    Check(gpu.color.RecordDepth(gpu.list.Get(), 0, z.Get(), DXGI_FORMAT_R32_FLOAT, region, z_out.Get(), size,
                                grid, reverse, reverse), "warped depth dispatch");
    Check(gpu.color.RecordMotion(gpu.list.Get(), 1, {.source = vectors.Get(), .source_view_format = DXGI_FORMAT_R32G32_FLOAT,
        .region = region, .target = mv_out.Get(), .image = size, .canvas = size, .scale_y = .5f, .offset_y = .5f,
        .flip_y = reverse, .foveation = grid, .depth = z.Get(), .inverted = reverse}), "warped MV dispatch");
    auto zr = gpu.Readback(z_out.Get()), mr = gpu.Readback(mv_out.Get());
    gpu.Submit();
    const auto centre = [](const auto& read) {
      void* data = nullptr;
      Hr(read.buffer->Map(0, nullptr, &data));
      uint32_t bits;
      std::memcpy(&bits, static_cast<const std::byte*>(data) + (side / 2) * (read.pitch + 4u), 4);
      read.buffer->Unmap(0, nullptr);
      return bits;
    };
    Check(centre(zr) == std::bit_cast<uint32_t>(depth[near_pixel]), "foreground depth mismatch");
    const auto bits = centre(mr) >> 16;
    Check(bits == (reverse ? 0xbe00u : 0x3e00u), "foreground MV scale, jitter or flip mismatch");
  }
  std::cout << "PASS foveated foreground depth and MV, normal/reverse Z, scaling, jitter and flip" << std::endl;
}

void DepthCopies() {
  Gpu gpu;
  constexpr UINT width = 31u, height = 29u;
  constexpr nr::Rect region{3u, 5u, 17u, 13u};
  const std::array formats = {std::pair{DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_R32_FLOAT},
                             std::pair{DXGI_FORMAT_R16_TYPELESS, DXGI_FORMAT_R16_UNORM},
                             std::pair{DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_R24_UNORM_X8_TYPELESS}};
  for (const auto [texture_format, view_format] : formats) {
    const UINT stride = texture_format == DXGI_FORMAT_R16_TYPELESS ? 2u : 4u;
    std::vector<std::byte> data(size_t(width) * height * stride);
    std::vector<float> expected(size_t(width) * height);
    for (UINT i = 0u; i < width * height; ++i) {
      const uint32_t code = (i * 197u) % 65536u;
      if (view_format == DXGI_FORMAT_R32_FLOAT) {
        expected[i] = float(code) / 65535.f;
        std::memcpy(data.data() + i * stride, &expected[i], stride);
      } else if (view_format == DXGI_FORMAT_R16_UNORM) {
        const auto value = static_cast<uint16_t>(code); expected[i] = float(value) / 65535.f;
        std::memcpy(data.data() + i * stride, &value, stride);
      } else {
        const uint32_t value = code * 251u; expected[i] = float(value) / 16777215.f;
        std::memcpy(data.data() + i * stride, &value, stride);
      }
    }
    auto source = gpu.Texture(width, height, texture_format, data.data(), stride, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    auto target = gpu.Texture(region.width, region.height, DXGI_FORMAT_R32_FLOAT);
    Check(gpu.color.RecordDepth(gpu.list.Get(), 0u, source.Get(), view_format, region, target.Get()), "depth extraction failed");
    const auto read = gpu.Readback(target.Get()); gpu.Submit();
    void* mapped = nullptr; Hr(read.buffer->Map(0u, nullptr, &mapped));
    for (UINT y = 0u; y < region.height; ++y) {
      const auto* row = reinterpret_cast<const float*>(static_cast<const std::byte*>(mapped) + y * read.pitch);
      for (UINT x = 0u; x < region.width; ++x)
        Check(std::abs(row[x] - expected[(y + region.y) * width + x + region.x]) <= 1e-7f, "depth subrect or normalized value changed");
    }
    read.buffer->Unmap(0u, nullptr);
  }
  std::cout << "PASS D32/D16/D24S8 depth SRV subrect extraction with D3D12 validation" << std::endl;
}

void Pixels() {
  Gpu gpu; constexpr UINT w = 79, h = 61, iw = 67, ih = 53; unsigned cases = 0;
  for (auto format : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT}) {
  const UINT pixel_bytes = format == DXGI_FORMAT_R32G32B32A32_FLOAT ? 16u : format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8u : 4u;
  for (auto encoding : {color::Encoding::SRGB, color::Encoding::PQ_BT2100, color::Encoding::SCRGB, color::Encoding::LINEAR_BT709}) {
    std::vector<float> source(w * h * 4), mask(w * h * 4); std::vector<uint16_t> output(iw * ih * 4);
    for (UINT i = 0; i < w * h; ++i) {
      for (UINT c = 0; c < 4; ++c) source[4 * i + c] = float((i * 97u + c * 31u) % 1024) / 1023.f;
      if (encoding == color::Encoding::SCRGB) source[4 * i] = source[4 * i] * 12.f - .2f;
      const UINT x = i % w;
      mask[4 * i] = x < w / 3 ? 0.f : (x < 2 * w / 3 ? .35f : 1.f);
    }
    for (UINT i = 0; i < output.size(); ++i) output[i] = DirectX::PackedVector::XMConvertFloatToHalf(float((i * 37u) % 911) / 1024.f);
    std::vector<std::byte> packed(size_t(w)*h*pixel_bytes);
    for (UINT i = 0; i < w*h; ++i) {
      if (pixel_bytes == 16u) std::memcpy(packed.data()+i*16u, source.data()+i*4u, 16u);
      else if (pixel_bytes == 8u) for (UINT c=0;c<4u;++c) {
        auto half=DirectX::PackedVector::XMConvertFloatToHalf(source[i*4u+c]); std::memcpy(packed.data()+i*8u+c*2u,&half,2u);
      } else {
        uint32_t code=0u;for (UINT c=0;c<4u;++c) {
          const UINT bits=format==DXGI_FORMAT_R8G8B8A8_UNORM?8u:c==3u?2u:10u;
          code |= uint32_t(std::lround(std::clamp(source[i*4u+c],0.f,1.f)*float((1u<<bits)-1u))) << (format==DXGI_FORMAT_R8G8B8A8_UNORM?c*8u:c*10u);
        } std::memcpy(packed.data()+i*4u,&code,4u);
      }
    }
    for (bool preserved : {false, true}) for (bool masked : {false, true}) for (bool subrect : {false, true}) for (bool exposed : {false,true}) {
      auto src = gpu.Texture(w, h, format, packed.data(), pixel_bytes), m = gpu.Texture(w, h, DXGI_FORMAT_R32G32B32A32_FLOAT, mask.data(), 16);
      const float exposure_value=1.7f;auto exposure=gpu.Texture(1u,1u,DXGI_FORMAT_R32_FLOAT,&exposure_value,4u);
      auto out = gpu.Texture(iw, ih, DXGI_FORMAT_R16G16B16A16_FLOAT, output.data(), 8), input = gpu.Texture(iw, ih, DXGI_FORMAT_R16G16B16A16_FLOAT), change = gpu.Texture(iw, ih, DXGI_FORMAT_R16G16B16A16_FLOAT);
      auto old = gpu.Texture(w,h,format,packed.data(),pixel_bytes), fused=gpu.Texture(w,h,format,packed.data(),pixel_bytes);
      const nr::Rect region{.x = subrect ? 5u : 0u, .y = subrect ? 3u : 0u, .width = iw, .height = ih};
      color::EncodePass encode{.source = src.Get(), .source_view_format = format, .model = input.Get(), .width = iw, .height = ih, .encoding = encoding, .input_scale = .7f, .exposure=exposed?exposure.Get():nullptr,.exposure_factor=.6f,.region = region, .canvas = {iw, ih}, .options = color::shader_options::NEAR_BLACK_GUARD};
      Check(gpu.color.RecordEncode(gpu.list.Get(), 0, encode), "encode failed"); gpu.Barrier(input.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      Check(gpu.color.RecordChange(gpu.list.Get(), 0, {.encode = encode, .nr_output = out.Get(), .change = change.Get(), .model_input = preserved ? input.Get() : nullptr}), "change failed");
      gpu.Barrier(change.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
      for (auto* target : {old.Get(), fused.Get()}) gpu.Barrier(target, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      color::ComputeDecodePass d{.source = src.Get(), .source_view_format = format, .nr_output = change.Get(), .target = old.Get(), .target_uav_format = format,
        .origin_x = region.x, .origin_y = region.y, .target_width = w, .target_height = h, .width = iw, .height = ih, .encoding = encoding, .input_scale = .7f, .transfer_strength = .8f, .color_strength = .6f,
        .exposure=exposed?exposure.Get():nullptr,.exposure_factor=.6f,.source_x = region.x, .source_y = region.y, .options = color::shader_options::NEAR_BLACK_GUARD | color::shader_options::CONSISTENT, .mask = masked ? m.Get() : nullptr, .mask_view_format = DXGI_FORMAT_R32G32B32A32_FLOAT};
      Check(gpu.color.RecordComputeDecode(gpu.list.Get(), 0, d), "reference compose failed");
      d.nr_output = out.Get(); d.target = fused.Get(); d.options |= color::shader_options::FUSED_CHANGE; d.model_input = preserved ? input.Get() : nullptr;
      Check(gpu.color.RecordComputeDecode(gpu.list.Get(), 1, d), "fused compose failed");
      auto a = gpu.Readback(old.Get()), b = gpu.Readback(fused.Get()); gpu.Submit();
      void *pa = nullptr, *pb = nullptr; Hr(a.buffer->Map(0, nullptr, &pa)); Hr(b.buffer->Map(0, nullptr, &pb));
      bool right_changed = false;
      for (UINT y = 0; y < h; ++y) {
        auto row = static_cast<const char*>(pa) + y * a.pitch;
        Check(std::memcmp(row, static_cast<const char*>(pb) + y * b.pitch, w * pixel_bytes) == 0, "fused differs from two-pass reference");
        if (masked && y >= region.y && y < region.y + region.height) {
          for (UINT x = region.x; x < region.x + region.width; ++x) {
            const size_t index = size_t(y) * w + x;
            const bool original = std::memcmp(row + x * pixel_bytes, packed.data() + index * pixel_bytes, pixel_bytes) == 0;
            if (mask[4 * index] == 0.f) Check(original, "split mask changed the original-image side");
            if (mask[4 * index] == 1.f && !original) right_changed = true;
          }
        }
      }
      Check(!masked || right_changed, "split mask hid NR on the processed side");
      a.buffer->Unmap(0, nullptr); b.buffer->Unmap(0, nullptr); ++cases;
    }
  }
  }
  std::cout << "PASS " << cases << " GPU bit-exact cases: 8/10/16/32-bit, SDR/HDR10/scRGB/linear, exposure, preserved/recomputed, alpha, mask zero, subrect, fused/reference\n";
}

int main() {
  try {
    DepthRingLifetime();
    FoveatedForeground();
    GpuReportThrottle(); EncodeFootprints(); EdgeAwarePixels(); CompactFootprints(); FoveationPercentOverflowRegression(); PresentMotionWriteSlots(); PresentDlssProducer(); PresentMotionReadFallback(); Lifetime(); ProducerProofs(); RecordingBatches(); PresentGpuTiming(); SplitGpuTiming(); ColorHistory(); Pixels(); LookHistory(); LookSceneCutGpu(); ChangeStabilizeGpu(); PerPassStrengthsGpu(); ExposureBlendRateLimitGpu(); DepthCopies(); return 0; }
  catch (const std::exception& e) { std::cerr << "FAIL " << e.what() << '\n'; return 1; }
}
