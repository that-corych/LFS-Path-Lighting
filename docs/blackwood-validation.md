# Blackwood renderer validation

Compare the Win32 add-on **and** x64 worker from `4c96132` (A) with the pair from the candidate commit (B). The repository screenshot documents an earlier final-pass comparison. The following measurements use synthetic inputs. An in-game verdict requires a matching Blackwood replay on Windows with DXR 1.1 and RTX hardware.

## Renderer regressions

| Probe | Baseline | Candidate |
|---|---|---|
| Prepared HDR from a unit irradiance tap on a sloped plane, row 269 of 541 | 0.00606986 | 0.13029675 (analytic weight 0.13029638) |
| Four MSAA samples containing road, curb and an occluded marker | First accepted sample determines the normal. Nearby center depths can contribute another surface's albedo and velocity. An unmarked pixel can return zero from sample 0 despite covered depth. | Both permutations choose curb normal 8, albedo and velocity 0.75, coverage 1/4. The unmarked pixel retains the nearest native reversed Z. A fully covered road retains coverage 1, including a one-code change in the packed normal across adjacent triangles. |
| Spatial history with a stationary camera, identical native color and a depth change from 0.0625 to 0.125 | Retains 0.993 of an obsolete correction | Below 0.00001. A matching surface still retains 0.993. At quarter-pixel motion, each lookup uses its own depth confidence. |
| DXR primary position and side of a synthetic road | Pixel-center unprojection was already present. The eye-dot sign can invert a shading normal tilted two degrees when the camera looks along the road. | 132 origins across all five quality modes, all phase combinations, 3440×1440 and 1921×1081. Reprojection within 0.001 horizontal pixels, plane height within 0.0002 scene units, correct sign for both windings. |

At 1081 output rows, five adjacent gathered depths can belong to rows 534, 536, 538, 540 and 541. Hardware depth on a triangle is affine in native raster coordinates. Predicting it in equally spaced input cells suppresses taps near that spacing change. The RR input and spatial composite now estimate and apply the slope in native pixels. The two-pass MSAA gather checks scene and marker hardware depth at each sample and chooses a visible surface by reversed **pixel-center** depth. Primary rays use that center and the camera-facing side of the raster triangle for orienting the shading normal. The add-on and worker use protocol 7 for the oriented normal. Both ray bias magnitudes and units are unchanged.

The NGX path still supplies low-resolution motion in input pixels, inverted hardware depth and phase jitter, resets after discontinuities as before, and binds full-size RR/SR output directly to the original LFS tone draw. The history fix applies to the spatial fallback. At fractional scales, rounding to a native pixel center can vary across the image while NGX receives one jitter offset per frame. The replay comparisons below isolate that possibility, sparse secondary lighting, LFS exposure and road texture.

### Repeat the checks

On a Linux machine with a Vulkan adapter (software Vulkan works), Python 3.11+ and the SPIR-V-enabled Linux DXC from Microsoft v1.8.2505.1 on `PATH`, run from the checkout root:

```sh
python3 -m venv build/test-env
build/test-env/bin/pip install wgpu==0.28.1
WGPU_BACKEND_TYPE=Vulkan build/test-env/bin/python tests/test_renderer.py
python3 tests/compile_shaders.py --dxc dxc
```

The four shader tests exercise the production gather, NGX preparation, spatial stabilization and DXR surface math. The Linux compile sweep covers eight add-on entry/variant combinations at SM6 and the worker at its native `cs_6_5` profile. The fixtures passed locally on SwiftShader. DXC compiled all nine entries. To reproduce the three failing integration fixtures against the original shader bodies, use the candidate test harness:

```sh
git worktree add --detach ../lfs-baseline 4c96132
LFS_TEST_SOURCE=../lfs-baseline WGPU_BACKEND_TYPE=Vulkan build/test-env/bin/python tests/test_renderer.py \
  RendererTests.test_prepare_grazing_plane RendererTests.test_gather_msaa RendererTests.test_stationary_disocclusion
```

On Windows use Developer PowerShell, Python 3 and the x64 Windows SDK compiler directory on `PATH`. Compile the add-on shaders at the same SM5 profiles used by `D3DCompile`, including both gather variants. The Windows CI run compiled these profiles and built both Release targets on Windows Server 2022. Then follow the pinned NGX checkout and both Release build commands in the [build instructions](../README.md#build-from-source).

```powershell
python tests/compile_shaders.py --fxc fxc.exe --dxc dxc.exe
```

## Matching replay protocol

1. Save one single-player Blackwood replay in LFS 0.8C42 with a clear view of asphalt and the pit garages. Record its filename, SHA-256, track configuration, car, weather, replay tick/time and the camera definition. Use a fixed Shift+U camera **facing the garages**, with the foreground asphalt, reported central band and garage doors in the same frame. Save camera position, heading, pitch, roll and FOV or a reproducible camera preset. Keep the replay and lossless reference image with the run.
2. Install build A. Record commit and binary hashes, LFS version, GPU, driver, ReShade version, resolution, MSAA, DLSS quality/input size, exposure and graphics settings. Start at the reported conditions if available (the historical README run used 3440×1440 and 8× MSAA). Disable HSF/frame generation and other ReShade color effects for both runs. Keep identical LFS tone and camera settings.
3. Create a fresh capture directory per build and mode. The add-on reads the verification directory, `direct-only` and `LfsPathLighting.video` at startup. Set the environment in the PowerShell session that launches LFS. For example:

   ```powershell
   $capture = 'C:\LFS-captures\A-RR'
   New-Item -ItemType Directory -Path $capture
   $env:LFS_PATH_CAPTURE_DIR = $capture
   Remove-Item Env:LFS_PATH_MODE -ErrorAction SilentlyContinue
   New-Item -ItemType File -Path "$capture/LfsPathLighting.video"
   Start-Process C:\LFS\LFS.exe -WorkingDirectory C:\LFS
   ```

4. Load the same replay from the same start, with the same warm-up interval and replay speed. Pause at a recorded tick for the static test. Let the same number of rendered frames settle, then create `LfsPathLighting.record` in the capture directory. Verification writes up to 90 sets in video mode. Preserve the log before restarting LFS. Repeat with build B, a new directory and the same camera. For motion, repeat from a common lead-in and keep a sequence of matched replay frames. For history resets include a separate run with the same camera cut or quality switch and examine the first frames and settled output.
5. Match A/B by replay tick, camera and the **native before-image hash**. `LFS-PT-<frame>` contains the add-on render counter. Equal counters alone cannot identify the replay tick. Conversely, native images from a paused replay can repeat. Record each counter, quality phase and warm-up length. Use the same render counters for a seed-matched comparison (DXR also seeds from the counter). Keep runs with unmatched stochastic histories separate from a seed-matched pair. Reacquire mismatched frames before comparing. For example, set the two prefixes to the observed matched captures:

   ```powershell
   $a = 'C:\LFS-captures\A-RR\LFS-PT-00001234'
   $b = 'C:\LFS-captures\B-RR\LFS-PT-00001234'
   if ((Get-FileHash "$a-before.ppm").Hash -ne (Get-FileHash "$b-before.ppm").Hash) {
       throw 'Native replay frames differ'
   }
   foreach ($prefix in $a,$b) {
       if ((Get-FileHash "$prefix-raw.ppm").Hash -ne (Get-FileHash "$prefix-after.ppm").Hash) {
           throw 'Inspect the NGX-to-tone handoff for this frame'
       }
   }
   ```

   All three PPMs are backbuffer captures **after LFS runs its tone shader**. `before` uses the native HDR input. `raw` uses the NGX output. `after` uses the selected final input. A successful RR run should give identical `raw` and `after` pixels on each frame. Confirm `NGX Ray Reconstruction Evaluate OK` and the input/output size in the log. Spatial fallback produces no `raw` file.
6. Mark the same integer-pixel rectangles on the native reference: flat asphalt away from edges, the band and two flanking road strips, and a curb/garage silhouette. Save their coordinates and lossless crops. Across paused captures measure frame-to-frame RMS luma change in the road rectangle (record frame spacing). For each matched frame compare mean luma in the band against the average of its flanks and inspect the same profile across its width. Subtract the contrast in the corresponding native image to account for the original road texture. Report A and B values, units, sample counts and dispersion. Check for silhouette bleeding, detached shadows and lost road detail. Use identical crop, display range and luma conversion on both builds.
7. Vary one condition per paired run: 1× vs 8× MSAA, Native vs Performance vs a fractional scale (Balanced or Quality), and native output vs an odd height where supported. Repeat at a shallow and a steeper pitch. For isolation run default RR, then `LFS_PATH_MODE=PT` for the spatial path, or create `direct-only` for local light and sun without secondary rays. Record `dropped=`, mask, triangles, secondary hits, pass and worker time, NGX errors/resets and mode changes. Preserve matched native/raw/final captures, settings, replay identity and logs with the verdict.

The remaining hardware checks are the visible band and temporal noise, foreground/edge coverage, ray self-shadowing and light leaks at grazing angles, NGX recovery in motion and the cost of the new gather and filters. No candidate replay captures are included in this repository.
