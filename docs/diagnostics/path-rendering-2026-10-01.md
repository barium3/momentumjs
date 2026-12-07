# Path rendering audit — 2026-10-01

## Confirmed defects

Regression cases reproduced missing strokes for closed two-point paths and
self-crossing paths, failure of self-crossing fills, removal of coincident end
points on open paths, and visible geometry at zero stroke width. Inspection
also identified CPU/GPU transform differences and complex fills being scheduled
after their strokes. The precise path in the user's screenshot was not exported;
the fixes are verified against independent deterministic reproductions.

## Changes

- Build stroke segments, caps and joins as convex pieces, union their coverage
  and composite once per command. No whole-outline triangulation is required.
- Remove internal boundaries from the union before GPU antialiasing, preserving
  opacity at crossings and between overlapping subpaths.
- Construct stroke width in local space, then transform the mesh, including
  nonuniform scale, reflection and shear. Singular transforms emit no stroke.
- Share curve flattening between CPU and GPU. Preserve coincident endpoints on
  open paths; discard consecutive duplicate points and reject nonfinite inputs.
- Use the existing nonzero-winding fill kernel for nonsimple contours or failed
  triangulations. Align CPU winding semantics and schedule fills before strokes.
- Preserve fractional stroke widths and suppress zero/negative/nonfinite widths.
- Use matching eight-sample boundary coverage in software, Metal and shared
  CUDA/OpenCL kernels. Clamp offscreen raster bounds before integer conversion.

## Validation

- `momentum_canvas_surface_contract_test` includes `path_rendering_cases.h` and
  executes the actual shared compute kernels through `compute_path_kernel_cases.h`.
  Covers reversals, crossings, repeated points, open loops, closed two-point paths,
  collapsed inner rings, all cap/join combinations, cubic curves, transparent
  overlaps, holes, fractional widths, transforms, offscreen and invalid inputs,
  and deterministic randomized paths. Checks remain active in release builds.
- All 11 configured CTest targets passed. Some preexisting tests use assertions
  disabled by the Release configuration; the new path checks do not.
- Seven offscreen native Metal render cases matched the shared kernel results
  on AMD Radeon Pro 555X. Metal pipelines compiled successfully.
- Combined OpenCL source passed CL1.2 syntax checking. Windows hardware and CUDA
  device execution were not available in this session.
- A 1000-point sinusoidal stroke generated 5823 triangles in approximately 4–5 ms
  on this machine. This measures geometry preparation only, not AE playback or a
  before/after speedup. Dense overlapping geometry can still be more expensive.

## Remaining verification

The user's original AE path animation needs a replay after restarting AE to load
the installed plugin. Arbitrarily large coordinates/paths, extreme transforms,
and every possible shape are not claimed exhaustively tested.
