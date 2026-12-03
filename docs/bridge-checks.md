# Testing the LFS bridge

Build the Win32 add-on and x64 worker from the same commit using the README commands. This branch uses shared-memory protocol 8. The performance baseline uses protocol 6 and the preceding surface-normal update uses protocol 7. A mixed pair should leave LFS on its own tone pass and log a worker startup failure.

## What to compare

The published Blackwood observation at `4c96132` was 9.7 rendered and 58.3 displayed FPS over one stretch, with Native, 3440×1440, 8× MSAA, RTX 5070 and driver 621.40. There is also a user report of drops to 5–9 FPS. Changed Windows frame times, night-scene image quality and sustained 6× generation need measurements.

| Logical image data at Native 3440×1440, per traced frame | Baseline | Changed |
| --- | ---: | ---: |
| Guide read back from DX11, copied through IPC and uploaded by the worker | 79,257,600 bytes per leg | 0 |
| Ray result read back from DX12, copied through IPC and uploaded by the add-on | 79,257,600 bytes per leg | 0 |
| DX11 coverage readback | Included in guide | 619,200 bytes |
| Worker hit-count readback | Included in ray result | 0 normally, 619,200 bytes on a statistics frame |

These sizes come from the resource layouts. Driver row padding and geometry, matrix and light transfers are additional. Geometry still requires a blocking stream-output map, CPU copy and worker upload. The DXR acceleration structures are built each traced frame. Native also traces each output pixel and runs reconstruction at that resolution.

The guide and result textures belong to one worker generation. A DX11 event query covers the staging copies, gather write and earlier consumers before the trace request. DX12 returns both textures to COMMON and checks its queue fence and device before acknowledging that frame. DX11 prepares the NGX inputs, including the resolved depth used by HSF, and completes another query. The worker transitions the NGX surfaces back to COMMON and acknowledges evaluation after its fence. The add-on uses the reconstructed output only on a matching successful reply. A failed NGX generation retires with its own textures. Spatial retry gets new handles and a new mapping.

## Portable regression check

From the repository root, run the following with a C++17 compiler and assertions enabled.

```sh
c++ -std=c++17 -O2 tests/bridge.cpp -o /tmp/lfs-bridge-check
/tmp/lfs-bridge-check
```

The 120-frame simulated sequence at 210 ms per frame produces 120 history resets with the baseline rule and two with the changed rule, including the first frame. This checks empty, full, sparse and edge-only masks with padded rows, startup deadlines, stale requests, retry, mode changes and low-cadence reconstruction history. In Developer PowerShell, use `cl /std:c++17 /EHsc tests/bridge.cpp /Fe:bridge-check.exe` and run the executable.

## Windows worker smoke test

In an x64 Developer PowerShell, build and run the test below against the matching worker. Run from a test directory because the deliberate invalid request appends to the worker error log. The test uses the high-performance adapter, checks two odd-sized shared textures against known red and unmarked pixels, and checks hit counters. It also exercises a protocol mismatch, stop before startup, an unexpected evaluation request, a fresh process after failure and parent exit while the worker is idle.

```powershell
cl /std:c++17 /EHsc /DNOMINMAX C:\src\LFS-Path-Lighting\tests\worker_smoke.cpp d3d11.lib dxgi.lib
.\worker_smoke.exe C:\LFS\LfsPathRenderer.exe
```

## Windows RTX comparison

1. Save a single-player Blackwood replay with the slow section. Record the camera, replay start and end, LFS build, driver, quality, MSAA, HSF version and multiplier. Use the same focused windowed or borderless setup. For the reported speckles, also save a replay and camera at the affected night scene. Capture the same track position moving and stopped.
2. Run the baseline and changed binaries in turn. Use a fixed mode per run, warm up for one lap, then replay the same measured section at least three times. Include path tracing off, Native with Ray Reconstruction and frame generation off, then Native with HSF 6×. Repeat with Quality to isolate the effect of tracing fewer pixels. For a denoiser comparison, keep the same render resolution and switch Reconstruction between Ray Reconstruction and Super Resolution. Verify the active path in the overlay or evaluation log.
3. For stage timings, enable `LfsPathLighting.verify` in the game directory for both builds. Leave witness recording and direct-only mode off for timing runs. Use a separate run for visual captures. Save `LfsPathLighting.log`, `LfsPathNGX-error.log` if present, and `HSF.log` after each run. Keep one fixed condition per folder. Retain the full logs and select matching steady sections in copies for comparison. Repeat the FPS comparison with verification off to check logging overhead.
4. Summarize saved runs with `python scripts/compare_bridge.py baseline-run changed-run`. Compare median, p95 and worst game-present interval. Use HSF's presenter samples for real and shown FPS, generating yes/no and guard trips. Record the time and track position of the first trip and whether generation lasts the whole section. Also record time to the first successful lit frame after a switch.

The pinned HSF v0.10.1 presenter turns generation off after two of its own GPU fence timeouts over 500 ms within five seconds. Its log distinguishes this event from missing motion or depth. Match HSF's local timestamp to the add-on's `local` and `tick` startup anchor, then inspect the surrounding LFS frames. A long LFS pass can coincide with a guard trip. The LFS timing alone cannot identify the HSF wait. [HSF guard source](https://github.com/Capt-Hunter/HSF/blob/v0.10.1/HSF/src/dlssg_core.cpp)

### Reading the logs

- `presented` measures wall time between game presents. The changed verification log includes unlit warmup and fallback frames. The baseline logged successful lit frames only, including an initial near-zero interval. Compare continuous steady windows, and keep switches and failures as separate observations.
- `bridge` reports CPU elapsed milliseconds. `map_ms` covers the DX11 staging maps. `vertex_copy_ms` and `mask_ms` cover CPU processing. `guide_ready_ms` and `input_ready_ms` cover DX11 ownership waits. `dxr_reply_ms` includes worker upload, build, trace and reply. `ngx_reply_ms` includes evaluation and reply. The fence fields measure submission through CPU observation of completion and can include queue contention. Verification also records D3D12 timestamp deltas for acceleration-structure builds, trace dispatch and NGX evaluation. These GPU fields use the existing submission fence. A value of −1 means the stage was not profiled. The reply intervals contain the worker timings, so adding them double-counts time.
- `stats=1` identifies frames that also collect centroid and secondary hits. Verification emits a bridge row for every successful traced frame. Normal logging samples successful frames and rate-limits slow-frame reports. Calculate percentiles from verification runs. `live` rows in either build are diagnostic samples.
- `mode=1` means Ray Reconstruction, `2` means Super Resolution and `0` means spatial. Check `reset` and `ngx_interval_ms` during the 5–9 FPS section. A camera cut, missing frame or genuine pause should reset history. At a sustained 210 ms cadence the new worker can retain consecutive history after warmup. Compare movement, road sparkle, silhouettes, cockpit glass and ghosting at identical replay frames.
- Check allocation, worker startup, configure and first evaluation separately. Rendering can continue during feature creation. Resource allocation on the game thread, steady trace/evaluate waits and competing GPU work can still cause spikes.

### Failure, retry and exit checks

| Action | Expected observation |
| --- | --- |
| Cycle Ultra Performance → Performance → Balanced → Quality → Native and back, including a change during startup | Latest requested input size wins, first evaluation resets history, full-size MSAA targets are retained. The old PID exits before the next worker starts. |
| Switch between Ray Reconstruction, Super Resolution and Spatial. Test 1× and 8× MSAA plus an odd window size | Correct corners and coverage, stable shape of thin objects, active mode and depth binding match the current frame. The 8× run supplies resolved reversed-Z depth to HSF. |
| Toggle Path tracing in the overlay, then F8, including during startup | Both controls show the same state. Off restores LFS rendering and releases the active HSF depth override. On resumes with fresh reconstruction history. |
| In a disposable install, start with the worker missing, restore the matching executable and press Retry renderer | Game draws normally after failure. The retry starts a new worker. A mixed protocol pair fails before surface use. |
| Make the NGX runtime unavailable in a disposable install. Restore it after the spatial fallback and press Retry renderer | Configuration failure is logged and a new spatial worker can render. After retry, require Ray Reconstruction Evaluate OK and the corresponding Active status. |
| Pause the worker in a debugger before a trace or evaluation reply, past the host deadline, then resume it | A trace timeout stops lighting. An evaluation timeout retires the generation and retries spatial. A late reply cannot supply a new frame or surface. The game continues while waiting for the retired PID to exit. If it stays stuck for 60 seconds while LFS is presenting, the add-on terminates that retired worker before starting another. |
| Close LFS, resize, or leave the session during startup, active rendering and fallback. Repeat rapid mode changes | Stop and parent-exit events let the worker leave its request loop. Check Task Manager for leftover renderer processes, handle growth, device removal or a hang at exit. |
| Replay the worst section with HSF 6× and the D3D debug layers for a separate diagnostic run | Check the add-on, ReShade, HSF and debug-layer logs for resource-state, cross-device ownership or lifetime errors. Record any guard trip. |
