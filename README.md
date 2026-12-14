# XY Nexus

**DLSS Neural Rendering through ReShade, built for performance and ease of use.**

Drop it in, switch it on, and tune the look to suit your gameplay or shot.

Supports DirectX 9–12, Vulkan and OpenGL, in both 64-bit and 32-bit games.

**[Download](https://github.com/xiyang029/XY-Nexus/releases)** · [Illustrated guide](https://github.com/ghostinthecamera/GITC-Uplift/wiki/Guide) · [Get help](https://github.com/xiyang029/XY-Nexus/issues)

Plug of my website and camera mods (which this mod works great with)! Take shots and much more with these:  
Documentation: https://ghostinthecamera.co.uk/  
Mods: https://www.patreon.com/ghostinthecamera  

## What you need

- An **NVIDIA GeForce RTX** graphics card with up-to-date drivers.
- [ReShade](https://reshade.me) **with full add-on support**. Vulkan and OpenGL require version 6.8 or newer.
- **`nvngx_dlssnr.dll`** compatible with your graphics card, supplied separately. NVIDIA files are not included.

Use in **single-player games only**, and remove other DLSS-NR add-ons before installing.

## Install

1. Download and extract the latest release.
2. Copy everything inside **`Addons`** into your ReShade add-on folder.
3. Put **`nvngx_dlssnr.dll`** inside the copied **`XY-Nexus`** subfolder.
4. Copy the contents of **`Shaders`** into your ReShade shader folder.

Your add-on folder is usually the game's folder, unless you changed `AddonPath` in `ReShade.ini`. Keep the NVIDIA DLL inside `XY-Nexus`, not beside the game's executable.

**Updating?** Move old add-ons and helpers out of the add-on folder before installing XY Nexus. Settings start fresh in the [Nexus] section of ReShade.ini.

## Switch it on

1. Start the game and press **Insert** to open the Nexus panel (the default hotkey).
2. Tick **Enable**. **F7** toggles NR by default; both hotkeys can be changed in General.

That's it.

Adjust **Look** to taste. Enable **Keep faces** to help preserve facial detail, or lower **Resolution** for better performance and lower memory use.

The status card tells you whether Nexus is working and what to do if something needs attention. The panel has General, Look, Layers, Fixes, DLSS / Reflex and Advanced tabs; its default language is Simplified Chinese and can be changed in General. See the [local documentation](docs/README.md) for implementation and validation guides. The upstream [illustrated guide](https://github.com/ghostinthecamera/GITC-Uplift/wiki/Guide) may show a different interface.

For an external NR mask, enable the technique in `NexusMask.fx`. Nexus automatically uses its `NEXUS_MASK` texture; there is no separate NR mask switch. Disabling the effect restores unmasked processing.

## Profiles

Open the **Profiles** tab. Choose the groups to save and use **Save as** to create a named INI file in `XY-Nexus/Profiles` beside the add-on. NR look (including layers and face masks) and DLSS / Reflex are selected by default. Frame generation includes FG, XMX and Smooth Motion. Smooth Motion can change the game's NVIDIA driver profile.

**Load** applies all groups stored in the selected file. **Undo load** restores those groups once during the current session. The profile list marks the active profile as **Modified** when its settings change. **Overwrite** replaces the selected file with the currently checked groups. Overwrite and delete require confirmation. Rename or refresh the list to manage shared profiles. Hotkeys, paths, placement, language and safety settings stay local.

## What works where

| | DX12 | DX11 | DX10 | DX9 | Vulkan | OpenGL |
|---|---|---|---|---|---|---|
| **64-bit** | ✓ + DLSS | ✓ + DLSS | ✓ | ✓ | ✓ + DLSS | ✓ |
| **32-bit** | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ |

XMX is a separate D3D12 frame-generation option. It requires user-supplied `libxess_fg.dll` **1.3.1.78** and compatible `libxell.dll` beside `XY-Nexus.addon64`; an unsupported XeFG build is refused. Custom NVFP4 / FP8 NR models also require separately supplied weights and the D3D12 processing path. See [XMX requirements](docs/xmx-runtime.md) and [model configuration](docs/deploy-feature-port.md#配置与模型).

## Smooth Motion

The 64-bit DLSS / Reflex tab saves On or Off in the game's NVIDIA DRS profile for DX11, DX12 and Vulkan. This affects every executable sharing that profile. Save On and restart once if NvPresent is missing. With an active wrapper, On and Off also switch live. Save Off to prevent loading on the next launch.

Profile changes save in the background. If you switch several times during a save, only the last pending choice is applied afterward. Wait for the saving message to clear and check for errors before restarting or uninstalling.

Select Driver before uninstalling to stop live control and restore the previous values saved in ReShade.ini. Driver 621.47 rejects deletion of the two private settings. Previously absent values become explicit defaults (Off and all three APIs), and newly created profiles remain in place.

Vulkan uses the driver's native integration. When upgrading from the old Nexus Vulkan layer, unregister only its `gitc-smooth-motion-vulkan.json` entry under `Software\Khronos\Vulkan\ImplicitLayers` (HKCU or HKLM) and remove its companion DLL, manifest and `smooth-motion-vulkan.ini`.

This adapter accepts only the inspected driver 621.47 `NvPresent64.dll`, SHA-256 `0bda80be76070a9d22d6bdcf6daffaa6916e64a0b8bfef29da74fcf30f3fc7e4`. Standalone GPU checks cover all three APIs; real games, HDR and combinations with other layers require separate validation.

## If something's wrong

The card at the top of the Nexus panel tells you what's wrong. The usual ones:

| The card says | What to do |
|---|---|
| "The NR runtime was not found" | Put `nvngx_dlssnr.dll` into the `XY-Nexus` folder next to the add-ons and restart the game. |
| "Copy nvngx_dlssnr.dll into XY-Nexus" | NVIDIA's DLSS loaded the very file Nexus would use (a copy next to the game's .exe). Copy `nvngx_dlssnr.dll` into the `XY-Nexus` folder next to the add-ons, and restart the game. A DLSS 5 game's own copy next to the .exe is left alone: Nexus runs its own beside it. |
| "NR failed", with an NVIDIA error code | Your `nvngx_dlssnr.dll` doesn't work with your card (see "What you need"), or your driver is out of date. |
| "Nexus's 64-bit helper stopped" | Copy `XY-Nexus-helper64.exe` from the same release next to the add-ons, then press **Retry now**. |
| "The GPU device was removed" | Press **Retry now** if the card has it; otherwise restart the game. After a stop, some video memory (1 GB or more at 4K) stays in use until you restart the game. If it happens twice, restart the game, and please report it with `ReShade.log`. |
| "NR needs at least 640x360" | Raise the game's resolution or window size. |
| "NR skipped: needs 1.2 GB, 0.6 GB free" | The game is using most of the video memory. Lower **VRAM margin**, or set **Video memory check** to **Relaxed** or **Off** (both in Advanced). |
| A Vulkan game crashes while starting, with Nexus | Start it again: Nexus turns off its additions to the game's Vulkan device by itself. If it keeps crashing, set **Vulkan NR at Present** (Advanced) to **Helper**. |
| NR costs a lot at a very low resolution | Set **Pass count** to 1. Below about 720p, NR's cost hardly shrinks with the image, so **Resolution** helps little there. |
| At **Present** with **Motion vectors** on DLSS, the image shimmers when the camera moves | The game keeps its images upside down (many Unity games do). Set `RESHADE_DEPTH_INPUT_IS_UPSIDE_DOWN` to 1 in ReShade's global preprocessor definitions, as for depth effects: Nexus then turns DLSS's motion vectors the right way up. |
| With **Keep faces** on, characters get specks or glowing spots | Tick **Show the face mask** (Advanced) and tune it: see [the wiki](https://github.com/ghostinthecamera/GITC-Uplift/wiki/Guide#keep-faces). |
| "Another NR tool is running" | Remove other DLSS-NR add-ons and restart the game. |
| "The Vulkan swap chain cannot take NR's result" | Update ReShade to 6.8 (choose **Update ReShade only** in the installer). If it mentions exclusive fullscreen, use borderless or windowed mode. |
| "Not enough address space in this 32-bit game" | Apply a 4 GB (large-address-aware) patch to the game. |

Still stuck? [Open an issue](https://github.com/xiyang029/XY-Nexus/issues) and include:

- `ReShade.log` (it's next to `ReShade.ini`, usually in the game's folder);
- what the status card says, and the runtime diagnostics in **Advanced**;
- your graphics card, driver and ReShade version;
- the game.

---

[MIT licence](LICENSE) · [Third-party notices](THIRD_PARTY_NOTICES.md) · [Contributing](CONTRIBUTING.md)

XY Nexus is not affiliated with NVIDIA or ReShade.
