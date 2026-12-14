# Native NR modes and strict three-input policy

Implementation checked against the local source on 2026-12-11. Build prerequisites are in [the contribution guide](../CONTRIBUTING.md#building-from-source); commands below run the retained regression tools.

The Native DLSS-NR mode choice uses the panel's shared left/right control and
detail-pane radio list under Advanced > Routing: Off, Parameters, After and
Replace. The detail explanation follows the selected mode, including its
parameter scope, inputs/output and failure behavior. The INI stores
`NativeNrMode=0/1/2/3` in that order, defaulting to Off. The three former boolean
keys are no longer read or written; there is no migration.
The master switch gates all active modes. When native NR is disabled or absent,
ordinary Nexus follows Source. The Streamline model adapter applies only to
parameter mode, preserving the game's feature lifetime and handle.

## After / Replace

Both modes read Color, Depth and Motion from the native evaluate, together with
DepthInverted to interpret the captured depth.
After runs on the tracked D3D12 list after a successful original call, reading
Color rather than choosing Output as its source. Replace records before the
original and skips it only if Nexus successfully writes Output. Failed,
unsupported or untracked replacements retain the original game call.
If Color aliases Output, it naturally contains whatever the original call
wrote when After runs. Neither mode preserves a separate pre-call Color copy.

Output and the four resource subrects are necessary destination/geometry
metadata, not processing settings. Enabled and feature identity control routing
and lifetime. Missing Color and mismatched Color/Output active extents fail
safely. Independent Color is read directly when its typed/typeless raw-value SRV
is legal and compute texture loads are supported. Meter, encode, change/look and
decode all retain the source atlas origin. Decode still writes native Output
directly; no output copy or extra command-list submission is introduced.

Creation hooks attach allocation provenance to resources, without retaining them.
Private committed resources and known disjoint placed ranges can use direct reads.
Same-resource or overlapping ranges, and allocation pairs whose independence
cannot be established, keep the input snapshot. Shared heaps and reserved resources
are not assigned private allocation IDs. CreatePlacedResource2 stays untracked
because its castable formats need newer allocation-size handling. Resources made
before observation also stay unknown. One known private committed resource can
prove independence even when the other allocation is unknown.

Typed sRGB and denied-SRV inputs retain the raw snapshot rather than reinterpret
an incompatible view. Snapshot barriers are batched at each copy dependency and
restore the input immediately, avoiding a redundant intermediate SRV state on
aliased Output. Direct Color restores its entry state on success and every early
return. Only mip 0 is transitioned; other mip states are preserved.

All processing settings come from Nexus: model, controls, pass count, encoding,
exposure policy, diffuse white, transfer, motion scale, depth direction,
resolution, FOV and history. AUTO encoding follows Nexus's output colour-space
policy. GAME depth direction follows the same native evaluate's
`DLSSNR.DepthInverted` flag (signed or unsigned integer), defaulting to
non-inverted when absent. An explicit Nexus depth-direction setting overrides
that flag. Native create flags, exposure texture/scales, jitter, reset, control mask, backbuffer, UI,
alpha and UI-correction flags are neither read nor forwarded. History resets
are owned by Nexus (mode/feature/layout changes and skipped work).

Foveated depth and motion follow the same work grid as Color, with a dedicated
depth descriptor table. Missing or unsupported warped depth binds null.
One native chain owns each Present interval; ordinary callbacks cannot stack
another chain, including delayed effects callbacks. Image ownership expires at
Present. Enabled primary-native activity also reserves the following interval's
route, so ordinary DLSS running first cannot starve native After/Replace. This
prediction expires after an interval without fresh primary-native activity;
disabled and auxiliary calls cannot renew it. A first native call arriving after
ordinary NR ran takes over on the next interval, avoiding a second temporal chain.
Successful game evaluations are observed while Nexus is off, so a hotkey enable
can use the native stage immediately. At a Present-to-native handoff, Nexus
leaves the game in charge until the GPU finishes using shared NR buffers at Present.

## Parameter overrides

Only Style, Intensity, Local Tone, Local Structure, Skin Structure and Auto Mask
are temporarily written to existing native keys, with original types/values
restored after success or failure. MaskBlendMode is used by Nexus's own passes;
parameter mode leaves the game's mask mode unchanged.

## Validation

From a Visual Studio x64 developer shell at the repository root, after configuring release:

```bat
cmake --build build/release --target nexus_native_nr_regression nexus_hud_present_regression nexus_nr_regression nexus_vk_nr_regression
build\release\nexus_native_nr_regression.exe
build\release\nexus_hud_present_regression.exe
build\release\nexus_nr_regression.exe
build\release\nexus_vk_nr_regression.exe
```

Native tests cover:
mode/config round-trips, invalid-value handling and resets, a strict native
parameter-read allowlist, native depth-direction capture and explicit overrides
through both After/Replace chains, Nexus-owned processing settings, real wrapper
six-key restoration, replacement dispatch,
fallback and duplicate prevention, history, auxiliary views, separate/aliased
Color/Output, atlas pixels, source states, RGBA32F and a depth/motion FOV pixel
oracle. A shared routing sequence covers all three Sources and active native
modes, pre/post-SR, both callback orders, continuous history and disabled-primary
expiry. Focused checks cover absent-primary fallback, first native takeover,
trigger logs, failure recovery and mode-Off fallback.
Encoding tests cover explicit SDR/HDR selections, native UNORM/FP16 and
missing-Color fallback, and ordinary HDR inference. Auto Mask reads are counted
for both integer types alongside restoration on success/failure.
Creation tests cover all seven hooked API variants, private/shared/unknown
allocations and overlapping/disjoint placed resources. Pixel tests compare the
direct and snapshot paths bit for bit using varying SDR/HDR inputs, eight source
formats, nonzero atlas origins, alpha, full/reduced work sizes, one/two passes,
metering, look and nonzero changes from a deterministic shifted-image evaluator.
Multi-mip tests verify source-state restoration on success and evaluate failure.
HUD tests cover execution-stage reporting across Sources and work sizes.
Native FOV depth remapping now uses a single R32F surface and a point-sampled
depth shader; unused multi-input indexing and bilinear sampling have been removed.
Independent model/zero-motion, change/basis and pyramid transitions are batched
at their existing dependency points, without crossing a dispatch.

Reduced and foveated reconstruction use the same compact 2x2 interpolation
footprint for Classic and Edge-aware. Edge-aware retains the original-pixel
luminance guide, sigma and minimum-weight fallback, but no longer reaches
outside the bilinear cell with a 4x4 tent. The fallback reuses its loaded taps.
Native-height/width axes use exact integer coordinates, and a Full foveated
plateau uses an exact integer translation; aligned samples skip guide math and
zero-weight neighbours. The forward FOV map now returns only coordinates,
removing its unused inverse-density result and duplicated density integral.
No resolution floor, edge-density limit or motion endpoint mapping changes.

Run nexus_nr_regression and nexus_vk_nr_regression for 116 impulse-footprint
cases per backend, covering both filters, compute/Present or sampled/in-place,
native axes, FOV centre/ramp/edge, zero falloff, odd extents and a 5K-wide grid.
Outside each interpolation footprint pixels must remain bit-exact originals;
a Full centre impulse must affect exactly one output pixel. Nonconstant guided
fixtures use an independent double-precision four-neighbour reference; the
upstream constant-field and all-guides-rejected fallback goldens are retained.
The narrower kernel trades some spatial averaging for more local edits; these
tests establish support and correctness, not neural-model ghosting quality or
an in-game FPS gain. Strong compression still represents multiple output
pixels with one work texel and requires visual validation in motion.

Input resampling also uses exact integer boundaries for native axes and the
Full FOV plateau. Shared boundaries are calculated identically instead of
adding a rounded ratio to the preceding low edge. The former 0.001-pixel
coverage trim is removed: it hid rounding drift but also discarded real
coverage at near-native Custom scales, visible in the 4097-to-4096 fixtures.
The affine scale and offset use four previously spare pass constants, computed
once on the CPU, and one-texel-wide footprints use a one-dimensional loop.
NR dimensions, grid density and the nonlinear inverse remain unchanged.

The suites add 24 D3D12 and 48 Vulkan input-area cases against a double-precision
area integral with an independent bisection inverse. They cover true subpixel
coverage, native axes, FOV centre/ramp/edge, atlas origins, mirrored padding,
sampled/storage reads, odd and long dimensions, plus bit-exact encode/change
recomputation. Full plateau values are checked bit for bit; non-affine values
allow FP32 inverse error and FP16 storage error in linear light.

## NR change stabilization

`StabilizeChange` uses a fixed 60 ms time constant in the shared D3D12/Vulkan shader. The retired `StabilizeChangeMs` key is ignored on load and omitted on save. Look stabilization retains its own time setting. Motion is mapped into work pixels; invalid vectors and invalid FP16 history taps reject history rather than contaminating valid reprojection. Reset/rate-one frames without spatial filtering bypass the shared tile.

Both backend regressions retain stationary flicker and moving-line sequences, invalid-motion/history checks, partial groups, clipping and flat-filter fixtures. These checks establish behavior on controlled inputs; visual motion quality still requires a game test.

## Historical optimization decisions (2026-12-06)

Compact 2x2 reconstruction and exact input-area boundaries were retained. An RTX 5070 Ti / driver 621.47 experiment with NR runtime 310.9.16.0 measured reduced/foveated Edge-aware reconstruction savings of 0.0494–0.0616 ms; whole-chain deltas were small and noisy. Narrower nearest/triangle candidates were rejected because their synthetic image deviations did not establish preserved quality. Stability timings improved some matching-history cases and regressed dense spatial/reprojection cases; neither experiment established a universal speedup or lower game latency.

Temporary runtime, encoder and stability benchmark modes and their CMake targets were removed. Their old command lines are not supported validation entry points. Historical manifests/readbacks lived in local `build/nr-runtime-results/`, `build/nr-compact-experiment/`, `build/nr-triangle-experiment/` and `build/nr-stability-before/`; they are not repository dependencies. The retained regression commands above are the reproducible checks in this tree.

## Streamline 私有 ABI

Verified locally on 2026-11-28 against the `sl.dlss_nr.dll` supplied with Naraka. This is a private,
version-gated adapter, not a claim about a published NVIDIA DLSS-NR SDK.

Provider identity: PE timestamp `0x6ac513cc`, SizeOfImage `0x63000`.
`slGetPluginFunction` returns RVA `0x40180` for `slDLSSNRSetOptions`.
The function accepts `const sl::ViewportHandle&` and an options reference;
it copies the 40-byte viewport, links options at `next`, and calls set-data
at RVA `0x3ff20`. The existing pinned Streamline headers supply BaseStructure
and ViewportHandle; their x64 sizes are asserted.

Options GUID: `29dfdfe0-273a-4e72-b492-2dc823d5b1ad`. The base is 32 bytes:
next at `+0`, GUID at `+8`, size_t version at `+0x18`. The set-data function
reads `+0x38` only for version >= 2, normalizes to version 4 and stores a
per-viewport 0x50-byte copy. Version 2 ends at `+0x44` (size 0x48); version 3
adds a uint32 at `+0x44` (size 0x48); version 4 adds a uint32 at `+0x48`
(size 0x50). Only versions 2-4 are accepted by Nexus.

The options `+0x38` word goes to the evaluation packet `+0x10c`: caller
RVA `0x3ecfd` -> stack `rbp+0x13c`, packet starts at `rbp+0x30`;
RVA `0x42eea` preserves that offset in the backend packet. Backend RVA
`0x3ab23` compares it with the cached preset and releases the old feature
on a change. RVA `0x3adbe` passes it directly to NGX key
`DLSSNR.Hint.Render.Preset`. Thus the provider owns feature recreation.

In the supplied `nvngx_dlssnr.dll`, the preset-key read at RVA `0x17cfd`
is followed by `btr ecx, 0x1f` at `0x17d1a`. Bit 31 is stripped before
network selection. Nexus preserves that bit from the game while selecting
its existing network IDs 1 (Legacy) or 2 (Small FP8). All other panel IDs
restore the last unmodified game preset, including its flag.

Both existing slGetFeatureFunction observers wrap only this verified
provider. Game calls are copied, never written in place. A panel change
replays cached original game options once before public slEvaluateFeature;
it does not manually replace NGX handles. Unknown versions/providers are
forwarded unchanged. Extension chains are used only within the live game
call; replay waits for the next game call if either chain contains a borrowed
next pointer. Only the evaluated NR viewport's options are replayed. A
successful NR `slFreeResources` drops that viewport's cached options; all
cached pointers/options are cleared before `slShutdown`. A
rejected override restores game options and is not retried for the same
selection until it changes. If no original game options were observed,
the log reports waiting; no options structure is fabricated.

For mode selection and the retained regression commands, see [native NR validation](native-nr-replacement-testing.md#validation).

Diagnostics: `Native NR preset:` covers panel selection, actual Streamline
submission, and NGX create input/result. A successful SetOptions means only
that options were accepted; a subsequent successful NGX create is needed
to verify recreation. GPU output still requires an in-game check.
