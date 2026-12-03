# LFS Path Lighting

LFS Path Lighting adds real-time ray-traced sunlight, indirect lighting and reflections to **Live for Speed 0.8C42 on Windows**. A ReShade add-on captures geometry from the 32-bit Direct3D 11 game and sends it to a 64-bit DXR renderer. NVIDIA DLSS Ray Reconstruction processes the result before LFS applies its own tone mapping. Optional DLSS Frame Generation is available through HSF.

[Download the Windows build](https://github.com/that-corych/LFS-Path-Lighting/releases/latest)

## Installation

1. Close LFS. Run the **ReShade 6.8.0 installer with full add-on support**, select `LFS.exe` and choose DirectX 10/11/12. [ReShade downloads](https://reshade.me/)
2. Download the **Windows ZIP** from the release page and extract it. If Windows has blocked the downloaded archive, open its Properties and select **Unblock** before extracting. Open PowerShell in the extracted folder and run the installer with the path to your copy of LFS.

   ```powershell
   .\Install.ps1 -GameDirectory 'C:\LFS' -FrameGeneration
   ```

   Omit `-FrameGeneration` to install just path lighting and reconstruction. The installer checks the game version and downloads the NVIDIA runtime models from a pinned SDK revision. With frame generation enabled, it also downloads HSF and iMMERSE LaunchPad from their authors’ repositories. The downloads require an internet connection and are verified against SHA-256 checksums.

3. Start a single-player race at Blackwood. For frame generation, use windowed or borderless mode and keep the game window in focus.

## In-game controls

| Control | Function |
|---|---|
| **Home → LFS Path Lighting → Path tracing** | Turn path tracing on or off for this session. F8 controls the same switch. |
| **Home → LFS Path Lighting → Reconstruction** | Select DLSS Ray Reconstruction (denoising and upscaling), DLSS Super Resolution or the spatial filter. **Active** shows the last completed path. The default is Ray Reconstruction. |
| **Home → LFS Path Lighting → DLSS quality** | Choose Ultra Performance, Performance, Balanced, Quality or Native (DLAA). The menu shows the render and output resolutions and saves your choice in `LfsPathNGX/settings.ini`. |
| **Home → HSF → FRAME GEN / MULTIPLIER** | Toggle frame generation and choose a supported multiplier from 2× to 6×. The installer defaults to 2×. |
| **F8** | Toggle DXR lighting during a race. |

Native (DLAA) renders at the output resolution. Quality and Balanced trace fewer pixels per rendered frame. Switching quality resets reconstruction history. LFS displays its own frames while the worker opens the new surfaces and creates the selected feature. HSF uses optical flow from LaunchPad and depth from the scene. If you use a custom ReShade preset, enable **MartysMods_Launchpad** in that preset.

To verify reconstruction, look for `NGX Ray Reconstruction Evaluate OK` in `LfsPathLighting.log`. The `secondary=` field reports secondary ray hits. For frame generation, check `real`, `shown` and `generating` in `HSF.log`.

## Blackwood test results

All five DLSS quality modes were tested in motion during single-player races on an RTX 5070 with driver 621.40. At 3440×1440 with 8× MSAA, HSF received resolved scene depth. During one stretch in Native mode, **9.7 rendered frames per second produced 58.3 displayed frames per second**. Control response still depends on the underlying render rate. In demanding scenes and during quality changes, long GPU waits caused HSF to disable generation. The tests confirmed 6× on part of the course only.

Both panels below show the same patch of asphalt in the same frame. On the left, the old final pass reintroduced grain from the road texture. On the right, the Ray Reconstruction output shows the image the current renderer sends directly to the game's tone mapper. The lighting filter also accounts for the slope of surfaces near the horizon, and the renderer integrates diffuse light from the open sky analytically.

![The same Blackwood road surface with the old final pass on the left and Ray Reconstruction output on the right](docs/blackwood-road.jpg)

For renderer regression commands and the garage-facing replay A/B procedure, see [Blackwood validation](docs/blackwood-validation.md).

## How the renderer works

- The add-on identifies opaque passes using shaders from the installed game. It captures triangles, camera parameters, normals, MSAA coverage and object motion.
- The DXR renderer builds acceleration structures from the captured triangles. It traces sun shadows and secondary rays for diffuse lighting and glossy reflections. Ray origins correspond to the pixels selected from the depth buffer.
- Shared memory and textures carry geometry and render results between the two processes. Reconstruction runs in the D3D12 process on the same GPU. LFS still draws the sky, transparent materials and user interface through its own rendering passes.
- Capture uses the geometry available in the current frame, with a budget of **600,000 triangles**. The `dropped=` log field counts draw calls skipped when the budget is exhausted. Geometry still passes through CPU memory. The guide and ray results stay in shared GPU textures. The game waits for the current frame at each ownership transfer.

The tested configuration used 64-bit Windows, a GPU with DXR 1.1 support and GeForce RTX hardware for the NVIDIA features. The frame generation multipliers available in HSF depend on the GPU and driver. [HSF hardware requirements](https://github.com/Capt-Hunter/HSF)

For the repeatable RTX comparison, log fields and failure checks, see [Testing the LFS bridge](docs/bridge-checks.md).

## Build from source

Install CMake, Git, Visual Studio with x86 and x64 C++ tools, and a Windows SDK that includes `dxc.exe`. The repository includes the ReShade and Dear ImGui headers. Run the following commands from the repository root in Developer PowerShell. Add the Windows SDK directory containing the 64-bit `dxc.exe` to `PATH`, or pass the full executable path to CMake using `-DDXC`.

```powershell
git clone --filter=blob:none --no-checkout https://github.com/NVIDIA/DLSS.git deps/DLSS
git -C deps/DLSS sparse-checkout set --no-cone /include/ /lib/Windows_x86_64/x64/nvsdk_ngx_d.lib /LICENSE.txt
git -C deps/DLSS checkout 9981c6350dc58c0ce21f024fd65e31e851c31689
cmake -S . -B build/win32 -A Win32
cmake --build build/win32 --config Release
cmake -S . -B build/x64 -A x64
cmake --build build/x64 --config Release
```

The build produces `build/win32/Release/LfsPathLighting.addon32` and `build/x64/Release/LfsPathRenderer.exe`. To install your build, place both files alongside copies of the two installer scripts from `scripts`, then run `Install.ps1`.

## Credits and licenses

LFS Path Lighting is a community project. The DXR acceleration-structure code was adapted from Skynizz’s URTI. See the [license](LICENSE) and [third-party notices](THIRD_PARTY.md) for attribution and component terms.
