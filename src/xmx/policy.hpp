// SPDX-License-Identifier: MIT
#pragma once
// The XMX generator's decisions, kept free of Direct3D objects so they can be checked without a
// game or libxess_fg.dll (src/xmx/generator.hpp needs both). Ported from MFGAdaUnlock-RenoDx
// 1.8.1's xmx_policy.hpp; the checks live in tools/native_nr_regression.cpp.
#include <dxgiformat.h>
#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace nexus::xmx::policy {
// EvaluateFeature has no queue to wait on, so age stands in for a fence: far more real frames than
// any game keeps in flight.
constexpr uint64_t kRetireAfterPairs = 16;
// Bound retained native contexts; cached shapes remain usable at the limit.
constexpr uint32_t kMaxContexts = 16;
// A longer gap between real frames is a pause, not a pair to interpolate.
constexpr uint64_t kStalePairMs = 500;

// Defer resource release by kRetireAfterPairs; completion is estimated by age, not a queue fence.
template <class T>
class RetireQueue {
  struct Entry { T item; uint64_t due; };
  std::vector<Entry> entries;

 public:
  void Push(T item, uint64_t pair) { entries.push_back({std::move(item), pair + kRetireAfterPairs}); }
  void Collect(uint64_t pair) {
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& entry) { return entry.due <= pair; }),
                  entries.end());
  }
  size_t Size() const { return entries.size(); }
};

struct ContextShape {
  const void* device;
  uint32_t width, height, format, flags;
  // The model capacity the context was built with: 2x asks for one generated frame and gets Intel's
  // one-frame model (see ModelFrames), so the same output shape can carry a different value here.
  uint32_t frames;
  friend constexpr bool operator==(const ContextShape&, const ContextShape&) = default;
};

// True when a context built for `have` serves a request for `want` without being rebuilt: the same
// device and output shape, and a model capacity at least what is asked for. A 2x request against a
// five-frame context is served as it was before ModelFrames -- that model's t=1/2 frame -- rather than
// spending a context on every multiplier switch in the panel.
constexpr bool Serves(const ContextShape& have, const ContextShape& want) {
  return have.device == want.device && have.width == want.width && have.height == want.height &&
         have.format == want.format && have.flags == want.flags && have.frames >= want.frames;
}

// The model capacity a multiplier asks for. XeFG builds its model for a capacity: 2x asks for a single
// generated frame, which the five-frame model serves as its t=1/2 output, while Intel's one-frame
// model (maxFrames 1, the context the fallback already built) costs about 170 us less per pair --
// 1043 us against 1214 us of GPU work measured on one title. 2x is the only multiplier where the model
// itself can be asked for less work. twoFrameModel goes false once Intel's 2x model has refused this
// game's inputs, and every multiplier then asks for the five-frame model.
constexpr uint32_t ModelFrames(uint32_t requested, uint32_t modelMax, bool twoFrameModel) {
  if (modelMax <= 1 || !twoFrameModel) return modelMax;
  return requested <= 1 ? 1u : modelMax;
}

constexpr bool PairIsStale(uint64_t lastCaptureMs, uint64_t nowMs) {
  return lastCaptureMs != 0 && nowMs - lastCaptureMs > kStalePairMs;
}

// DLSS-G's frames of one pair mapped onto what the model can produce. Frames past the model's limit
// show the last one generated.
struct FramePlan {
  uint32_t count, index;
  bool repeat, limited;
};
constexpr FramePlan PlanFrames(uint32_t requested, uint32_t index, uint32_t maxFrames) {
  const uint32_t wanted = requested ? requested : 1;
  const uint32_t count = wanted < maxFrames ? wanted : maxFrames;
  const uint32_t position = index < 1 ? 1 : index > wanted ? wanted : index;
  return {count, position < count ? position : count, position > count, wanted > count};
}

// CopyResource needs the same dimensions and the same typeless family.
constexpr int CopyFamily(DXGI_FORMAT format) {
  switch (format) {
    case DXGI_FORMAT_R8G8B8A8_TYPELESS: case DXGI_FORMAT_R8G8B8A8_UNORM: case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT: case DXGI_FORMAT_R8G8B8A8_SNORM: case DXGI_FORMAT_R8G8B8A8_SINT:
      return 1;
    case DXGI_FORMAT_B8G8R8A8_TYPELESS: case DXGI_FORMAT_B8G8R8A8_UNORM: case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
      return 2;
    case DXGI_FORMAT_B8G8R8X8_TYPELESS: case DXGI_FORMAT_B8G8R8X8_UNORM: case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
      return 3;
    case DXGI_FORMAT_R10G10B10A2_TYPELESS: case DXGI_FORMAT_R10G10B10A2_UNORM: case DXGI_FORMAT_R10G10B10A2_UINT:
      return 4;
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_SINT:
      return 5;
    default:
      return 0;
  }
}
constexpr bool CanCopy(uint64_t targetWidth, uint32_t targetHeight, DXGI_FORMAT target, uint64_t sourceWidth,
                       uint32_t sourceHeight, DXGI_FORMAT source) {
  if (targetWidth != sourceWidth || targetHeight != sourceHeight) return false;
  return target == source || (CopyFamily(target) != 0 && CopyFamily(target) == CopyFamily(source));
}

// The part of a texture a game declares valid; a declaration that is absent or falls outside the texture
// means all of it.
struct Area {
  uint32_t x, y, width, height;
  friend constexpr bool operator==(const Area&, const Area&) = default;
};
constexpr Area InputArea(uint32_t textureWidth, uint32_t textureHeight, Area declared) {
  const bool fits = declared.width != 0 && declared.height != 0 &&
                    uint64_t{declared.x} + declared.width <= textureWidth &&
                    uint64_t{declared.y} + declared.height <= textureHeight;
  return fits ? declared : Area{0, 0, textureWidth, textureHeight};
}
// XeFG answers -4 when depth and motion differ in size (Phantom Blade Zero: 1488x836 against 1485x836), so
// both describe the area they share, preserving their independent atlas origins.
constexpr std::pair<Area, Area> SharedArea(Area depth, Area motion) {
  const uint32_t width = depth.width < motion.width ? depth.width : motion.width;
  const uint32_t height = depth.height < motion.height ? depth.height : motion.height;
  return {Area{depth.x, depth.y, width, height}, Area{motion.x, motion.y, width, height}};
}
// Two sizes within a percent of each other are one picture rounded; further apart is another picture, and
// trimming to the smaller would carry the wrong pixels.
constexpr bool SameShapeWithinOnePercent(uint32_t a, uint32_t b) {
  const uint64_t narrow = a < b ? a : b;
  const uint64_t wide = a < b ? b : a;
  return narrow * 100 >= wide * 99;
}

// Why the last evaluation produced no generated frame.
enum class Idle : int {
  None,
  MissingInputs,
  NoPair,
  GameReset,
  HudlessChanged,
  InputChanged,
  ExecuteError,
  NoOutput,
  CopyMismatch,
  Count
};
constexpr const char* IdleText(Idle idle) {
  switch (idle) {
    case Idle::MissingInputs: return "the game sent no color, depth or motion input";
    case Idle::NoPair: return "waiting for two real frames in a row";
    case Idle::GameReset: return "the game reset its history";
    case Idle::HudlessChanged: return "the game's HUD-less input came and went";
    case Idle::InputChanged: return "the game's depth or motion input area changed";
    case Idle::ExecuteError: return "XeFG returned an error";
    case Idle::NoOutput: return "XeFG produced no frame";
    case Idle::CopyMismatch: return "the game's textures do not match in size or format";
    default: return "";
  }
}
}  // namespace nexus::xmx::policy
