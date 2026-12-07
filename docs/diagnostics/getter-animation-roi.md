# Animated layer receipt clipping: AE 25.6x101

## Candidate verified on 2026-12-08

The Pixel Getter now binds a disabled guide layer that reads the selected 2D
layer through Set Channels. AE resolves the original layer's content at the
requested time. The Getter selects the guide belonging to each source
keyframe. Static same-composition shape and text bindings can still use their
native SmartFX dependency. Each effect resolves its current owner from AE.

An independent AE 25.6.0.101 instance on an Intel Mac loaded the candidate
under a temporary effect name. A 64×64 source composition placed a moving
12×12 red shape over an opaque blue background. The pixel comparisons cover
all four channels at every pixel against AE's isolated reference.

| Operation | Observed result |
| --- | --- |
| Cross-composition source, sampling seconds 0 and 1 with the source playhead parked at either time | All four outputs matched their respective reference frames, including the transparent background |
| Duplicate the consuming layer, remove the original, sample seconds 0 and 1 | Both frames identical |
| Delete the original, set the copy's start time to 0.2 s and stretch to 150%, request 1.4, 0.8 and 0.5 s with both playheads at 0, 1 and 2 s | All nine frames matched and both playheads stayed at their initial positions |
| Same-composition A → B → A, requested in reverse order | All three frames identical |
| Render-queue output across both source switches | Eleven RGBA TIFF frames identical |
| Change the bound source's parent position, rotation expression and opacity expression | Identical antialiased output at 50% opacity |
| Translate an 8×4 solid with 90° rotation and 50% opacity at 0.5 s and 0.8 s | Both PNGs matched byte for byte. The transformed coverage was rounded to eight bits before the layer opacity was applied |
| Set the source opacity to zero, then restore it and stretch the source to 200% | Identical transparent and stretched frames |
| Save and reopen the A → B → A project, park both playheads at 2 s, request 1, 0 and 0.5 s | Three identical frames, both playheads remained at 2 s, one guide per referenced source |
| Open two older projects after removing their guides and relay IDs | AE recreated one guide per distinct source. All eight serialized binding records preserved their other fields. The static frame and all three A → B → A frames matched the references |
| Duplicate a consuming layer and remove the original, then remove the final consumer | Two shared guides survived the first deletion and AE removed both guides on idle after the second deletion |

In the same host, Set Channels returned the pre-effect color from a shape with
an active Fill effect. The Getter therefore reports active effects and masks as
`unsupported` for isolated-layer reads. Select an isolated rendered composition
to include them. The historical measurements below describe direct checkout of
the moving layer and earlier native experiments.

## Reproduction confirmed 2026-09-28

An isolated native idle-hook probe renders a 392×542 rectangle in a 1920×1080
composition. Its layer position animates from (858,540) at 0 seconds to
(1829,521) at 2 seconds. Rectangle-local center is (-542,30). No source effects,
mask, parent, scaling, rotation, or opacity animation is involved.

For each read, the probe creates new LayerRenderOptionsSuite2 options using
NewFromLayer, explicitly sets the requested time, full resolution, 8-bit world
and straight matte, then uses RenderSuite5.RenderAndCheckoutLayerFrame.
It releases each receipt and options handle. The probe changes the composition's
current UI time only to test independence; this is not a production workaround.

The same requested frame returns different pixels depending on current UI time:

| UI time | Requested time | Returned region | Buffer | Nonzero-alpha pixels |
|---|---|---|---|---|
| 0 s | 0 s | 120,299,512,841 | 392×542 | 212464 |
| 1 s | 0 s | 485,299,512,841 | 27×542 | 14634 |
| 2 s | 0 s | empty | 0×0 | 0 |
| 0 s | 2 s | empty | 0×0 | 0 |
| 1 s | 2 s | 1091,280,1434,822 | 343×542 | 185906 |
| 2 s | 2 s | 1091,280,1483,822 | 392×542 | 212464 |

Every checkout returned error 0. The options' initial time tracked the UI time;
SetTime changed the requested frame, but did not make coverage UI-independent.
The rectangle is inside the composition at both endpoints. Complete receipts
already use composition coordinates for this shape fixture.

## Direct checkout findings from September 2026

The failure is reproducible without Momentum's JavaScript evaluator, pixel copy,
halftone algorithm, cache, or multi-frame rendering. It originates in this AE
layer-checkout route. This confirms UI-time-dependent coverage; the exact private
implementation of AE's ROI calculation remains unknown.

The installed SDK documents NewFromLayer as initializing ROI to nominal layer
bounds. LayerRenderOptionsSuite2 exposes no ROI setter. The item RenderOptions
suite exposes one, but accepts a different opaque handle: do not cast a layer
options handle to an item options handle.

A separate legacy RenderSuite4/plain-layer experiment did not return promptly and
was terminated in its isolated test process. This is not a qualified fallback.

## Requirements recorded in September 2026

The diagnostic build still required a replacement acquisition route. The
requirements excluded moving the user's playhead per render, adding a second
transform to already transformed pixels, stretching clipped receipts, reusing
old visible frames, and classifying all empty receipts as errors.
A truly empty/masked source is legitimate, and masked bounds alone do not prove
that visible pixels must exist.

A replacement must preserve stable source identity, same-time transform/opacity,
full source-comp output dimensions, parent transforms, animated source switches,
and the existing native controls. It must support (or explicitly delimit) image,
video, text, shape, cross-comp sources, reduced previews, render-queue frames and
out-of-order requests. Native layer dependencies are composition-scoped; they
cannot simply replace arbitrary cross-comp references without additional design.

At that point an internally managed isolated composition was under
consideration for cross-comp layers. The design required live source
synchronization and preservation of expressions, parents and the source's time
context.


## Native replay prototype from 2026-09-29

The first native prototype declared only the display-time input. Runtime replay
then requested other times, missed the native frame, and silently used the
UI-dependent AEGP route. In session 1062196470878343, native reads returned
432x700 with 301269 visible pixels, while a legacy read at 114688/30720 returned
an empty world. This confirms mixed acquisition paths; it does not by itself
prove that every observed flicker has the same cause.

The revision declares source dependencies for every simulation time from the
active Code start through the target, deduplicating setup/first draw. Pixels are
converted lazily when JavaScript actually reads that frame. Equivalent rational
times match. A failed/missing frame for a native binding reports an error instead
of silently taking the legacy path. Temporary fixture hooks are removed.

The September prototype covered same-comp, non-animated source bindings to 2D
shape/text layers with CPU rendering. It still used the legacy route for
cross-comp sources and animated source bindings. Full-history dependency declarations can increase pre-render time,
and a cold replay can retain many images until the invocation finishes. This is
a correctness experiment, not the final performance architecture. Reducing this
cost requires coordinating the dependency range with runtime checkpoint/replay
requirements without races between pre-render and SmartRender.

Code tests cover history inclusion, setup deduplication, subframe targets, Code
start offsets, NTSC spacing and equivalent rational times. They cannot validate
AE SmartFX behavior. Manual acceptance: restart AE with this build, purge cached
frames, play the moving rectangle through the end, then seek backward/forward
and replay; repeat with the playhead initially at the final position. Check for
native-frame-unavailable diagnostics if rendering fails. No automated AE UI
operations were performed for this revision, per the user's request.

### Manual feedback and first performance pass

User confirmed the history revision no longer flickers, but preview is slower.
The following revision reuses invocation-scoped controller timeline samples in
native preparation instead of resolving source identity, dimensions, ancestry,
in/out points and timestamp again for every historical frame. It retains all
SmartFX dependencies; it does not claim to solve the O(N²) cumulative dependency
count across N preview frames. Unscaled, full-opacity pixel placement uses the
existing tested row-copy routine rather than bilinear sampling. Sampled
`getter-native-prepare` logs report dependency count, total preparation time and
host checkout time to measure remaining overhead. Build, 11 CTests and the two
getter JS checks pass. AE timing comparison remains manual.

### Bounded immutable source snapshots (2026-09-29)

Instead of predicting the mutable JavaScript lane's frontier during PreRender,
retain successful native source receipts as immutable, losslessly packed pixel
snapshots. PreRender pins available historical snapshots and declares SmartFX
checkouts only for missing snapshots and the current target. SmartRender can
therefore replay any declared simulation time even if another render has moved
or reset the evaluator in the meantime. Current-time dependency is retained.
No legacy fallback is introduced.

Identity includes the live effect session, source fingerprint (binding, source
composition time, AE project rendering timestamp), source dimensions, downsample
ratios, bit depth and quality. The existing controller timeline GUID includes
these source fingerprints. Cache reuse is disabled without GuidMixInPtr or a
project revision. A revision change during preparation/acquisition cancels the
render. SDK AE_GeneralPlug.h describes GetCurrentTimestamp as increasing for
project changes affecting rendering. New source revisions cannot hit old keys.

Cache holds only the native receipt rectangle, with run-length encoding when it
is smaller than raw pixels; no lossy compression is used. The retained LRU budget
is 256 MiB / 4096 entries. In-flight owning pins can temporarily exceed this
retained budget, and full canvas allocations remain governed by existing runtime
behavior. Global runtime cleanup clears the cache. Empty snapshots are valid.
Cold parallel pre-renders may still declare overlapping missing frames before
another render publishes them. Metadata scanning is still linear in history;
this change removes repeated host frame dependencies on cache hits, not all
history work or CPU rendering costs.

Tests cover lossless flat/transparent/partial-alpha/noisy data, LRU order, byte
budget rejection, revision/source key misses, pin lifetime across eviction and
purge, and a 300-frame sequential cache model. Build, all 11 CTests and both JS
getter checks passed. Actual AE timing and edit invalidation remain for the user
to verify. Logs now report frames/dependencies/cached separately. Expected warm
sequential behavior for one source: dependencies=1 and increasing cached count.
Manual check: restart/purge/play, seek backward/forward, then change the source
position or fill and replay to confirm the old pixels are not retained.
