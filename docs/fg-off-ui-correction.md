# FG multiplier Off with UI correction

Implementation checked against the local source on 2026-12-11. Historical timing observations below apply only to the measured sessions.

The **FG multiplier** choice **Off** submits `DLSSGMode::eOff` to Streamline.
It has priority over fixed multipliers, Dynamic MFG, XMX and FG-preset draining.
The game's latest original request remains tracked for restoration.

With **UI correction On** and the game's own FG request enabled, Off can use
**Before Framegen** and the game's HUD-less colour/opacity tags. Backend FG
remains Off. If the game requests Off itself, or stops supplying usable tags,
correction cannot use stale inputs and falls back to the full presented image.
Unknown options ABI versions and refused Off requests do not enable FG silently.
The stored `FGMultiplier` Off value is `6`. The former `FGHudInputsOnly`
setting is not migrated. `UICorrection` stores the panel index directly:
`0` is Off (the default), `1` is On. Former Auto/Off/On numeric mappings are
not migrated; values outside 0/1 are rejected and default to Off.

## Correction work and compatibility

Tag capture holds resource identities, metadata and references; it does not
read pixels to the CPU or render HUD-less/alpha images. The game owns generation
of those inputs, whose cost depends on its implementation.

On D3D12, NR snapshots HUD-less colour H directly into its existing raw input
surface and writes decoded N. Correction snapshots final frame F and computes
`F + (1-A)*(N-H)`, reusing the raw H snapshot and sampling opacity A directly.
Compatible FP16 targets with an available MRT pipeline fuse decode and composition
into one draw writing N and corrected F. Other cases use separate decode and
composition draws. UNORM8, BGRA8 and UNORM10/HDR10 stay separate: their rejected
fusion candidates differed from hardware intermediate RTV rounding by up to
one channel code. Only the FP16 fusion pipeline and shader are built.

FP16 composition round-trips decoded RGB through FP16 to match reading stored N;
final alpha comes from F. Historical tested FP16 outputs agreed bit for bit,
including reduced work sizes; that evidence covers the tested workload/GPU.
No environment variables, forced routes or alternating comparison modes select
the path. Compatibility is checked before recording fusion copies or barriers.
Independent F/N/opacity transitions are batched after the F copy, and the
restoration transitions share one barrier call after the draw.

Both outer Before-FG and early ReShade D3D12 routes use this policy. Usable
correction with FG Off, 2x or 3x performs one NR chain per real frame. Vulkan
retains its separate copies/composition and copies the composed output back.
Native NR After/Replace and ordinary Present without correction do not use HUD
fusion. A native NR reservation suppresses HUD preparation for that interval.

## Snapshot and resource lifetime

H must match N's size, single-sample 2D geometry and copy-format family. Only
mip 0 is copied; its entry state is restored, leaving other mips untouched.
The typeless snapshot preserves raw sRGB bits, avoiding an additional sRGB copy.
N is not an NR input, so the former H-to-N preparation copy is absent.

The successful pipeline returns the full-resolution H snapshot in both shader-read
states. Composition consumes it immediately on the same queue, before another
recording can reuse it. The pipeline timeline retains the allocation through
submission completion. Failed/skipped work does not compose or publish N.
FG ownership, busy slots and submission failure prevent premature N reuse.

The remaining H/F snapshots, output writes, opacity reads and required barriers
consume bandwidth and GPU time even when FG is Off. The outer game-queue route
does not normally wait on a CPU fence; the early ReShade route can flush pending
commands before NR. These ordering costs and existing GPU backlog can affect
Present latency.

## GPU summaries and Reflex interpretation

GPU stage timing is enabled by default and samples the first recording, then one in sixteen for each stage. A
16-slot asynchronous query/readback ring polls completed work without waiting;
full rings drop measurements. Only completed query pairs are resolved, combining
contiguous pairs. Failed/skipped recordings issue no query resolves and do not enter report
windows; their slots still wait for owner completion before reuse.

HUD completion uses the composer's existing fence; ordinary Present uses its
existing Timeline. The timer creates no private fence and never signals a queue.
Completed samples feed bounded 120-sample report windows directly, without an
additional raw-sample queue. Regression-only probes inspect those same windows.

Each actual route reports at most once every 10 seconds: `HUD GPU split`,
`HUD GPU fused` or `NR GPU present`. Completed windows within that interval
are discarded without percentile sorting/logging. Extent/format changes reset
the window. Logs include stage means and total/tail p50/p95. p50/p95 describe
percentiles of the window, not averages of 50/95 samples.

HUD stages are H snapshot, encode/exposure, NR, change/look, F snapshot, decode
and composition (or fused decode/composition). Ordinary Present, including UI
correction Off, has source snapshot, encode, NR, look and decode only. Absent
stages print zero without implying that an executed pass costs zero.

HUD total ends after composition and N restoration. Ordinary total ends at
RecordPresent's exit, before the host restores its final target state. Neither
includes the earlier host flush, CPU work, Present/FG queue or Reflex latency.
The ordinary D3D12 pipeline also keeps independent per-stage NR/total timing and stage labels; this is separate from the detailed HUD split/fused summary. Do not interpret these timers as CPU, presentation or end-to-end latency measurements.

RTSS Reflex queue/total latency is not per-pass GPU time. Compare common stages
and complete totals with fixed scene, resolution, work size, NR passes, Reflex
and frame cap. UI On reads H while Off reads the final image, so the difference
includes input-dependent NR work. Tail alone is not the full correction cost.
The observed 2-3 ms Reflex increase has not been attributed by these summaries.

## Validation

`nexus_hud_present_regression` checks the actual Present path using a
substitute NR evaluator: full/custom/foveated layouts, automatic FP16 fusion,
UNORM fallback, incompatible/sRGB rejection, pixels/alpha, multi-mip states,
mutated H, failed/skipped work, FG ownership and timestamp validity.
`nexus_fg_hud_inputs_regression` checks real Streamline wrapper Off requests,
restoration, refusal/retry, unknown ABI and persistence. NR regressions check
ordinary timing, throttling and report-window/ring reuse. Timer tests supply real
owner completion or a controlled Timeline; no test-only submission mode exists.

Build prerequisites and command conventions are in [the contribution guide](../CONTRIBUTING.md#building-from-source). The retained regression tools exercise production routes directly; they do not measure end-to-end latency.
