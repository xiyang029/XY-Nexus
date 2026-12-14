# Contributing

Nexus's English and Simplified Chinese interface is maintained in one source catalogue: [src/ui/localization.cpp](src/ui/localization.cpp), in the `CHINESE` table. Translations are compiled into the addons, so there are no language packs or extra runtime files.

## Find translations to update

1. Sync your fork with this repository's `main` branch before editing.
2. Search the catalogue for `TODO(zh-CN)`. From the repository root, run:

   ```sh
   rg -n -F 'TODO(zh-CN)' src/ui/localization.cpp
   ```

3. Each marked entry contains the exact English interface text on the left and an English placeholder on the right:

   ```cpp
   // TODO(zh-CN): translate
   {"New option description", "New option description"},
   ```

4. Replace only the right-hand string with Simplified Chinese, then remove the TODO comment:

   ```cpp
   {"New option description", "新选项说明"},
   ```

Existing translations can also be corrected directly in the right-hand string. No search results means there are no marked pending translations; it does not prove that every interface string has a catalogue entry. If you find English interface text that should be translated, search for its exact wording in the catalogue and add an entry if it is missing.

## Editing rules

- The English string is the lookup key. Keep it identical to the English wording used by the interface, including punctuation and spaces.
- Keep the table sorted by its English keys, in the existing case-sensitive order, with no duplicate keys.
- Preserve formatting placeholders such as `{}`, `{:.1f}`, `%s` and `%u` exactly, in the same order. Preserve intentional `\n` line breaks and paragraph spacing. Values are inserted in their original order; numbered placeholders do not enable reordering.
- Save the source as UTF-8. Preserve C++ string escaping, including `\"` for embedded quotation marks and `\\` for a literal backslash.
- Translate visible wording only. Keep technical identifiers, model names, configuration keys, paths and ImGui `##`/`###` identifiers unchanged. Diagnostic logs keep their canonical wording.
- Pending translations use the English text in both strings plus the TODO comment. Do not use an empty right-hand string: it currently produces blank interface text.

## Check and submit

Follow the [build instructions](#building-from-source), select Chinese in Nexus and inspect the affected controls, tooltips, warnings and readouts. Check for clipped text and confirm that numbers and model names are still correct. Nexus uses a private ImGui context and loads Microsoft YaHei (`msyh.ttc` and `msyhbd.ttc`) from the Windows Fonts directory. ReShade's Global font does not configure this panel; if Chinese glyphs are missing, check those fonts and `src/ui/panel_font.cpp`.

Open a pull request against `main` with the translation changes. For wording that is unclear without context, mention the control or attach a screenshot in the pull request. The catalogue has a compile-time key-order check. Run `nexus_panel_smoke` to exercise all six tabs in English and Chinese; inspect translated wording and layout separately.

## Process for UI changes

Every change that adds or rewords user-facing interface text must update the catalogue in the same change. This includes labels, choices, tooltips, warnings and status/readout text.

- Supply the Chinese translation when it has been reviewed. Otherwise, add the English text to both fields and mark the entry with `// TODO(zh-CN): translate`.
- When English wording changes, review its Chinese translation too. Until it has been reviewed, replace that translation with the new English text and mark it as pending. Retain an old English entry only if that wording is still used elsewhere.
- Keep placeholders and ordering correct, and check the pending list during review. The marker is a source-maintenance convention, not an automatic string extractor or a missing-translation report.
- Build the catalogue and run the panel smoke test after changing text. Resolve pending translations before release; the smoke test checks drawing and interaction, not translation completeness.

## Building from source

You need:

- **Visual Studio 2026** or **2022** (17.14), any edition, with the **Desktop development with C++** workload (it includes CMake, Ninja
  and the Windows SDK, whose `dxc.exe` compiles the Direct3D shaders);
- the **Vulkan SDK** (it sets `VULKAN_SDK`), for its headers and the `dxc.exe` that compiles the SPIR-V shaders;
- **Python 3** available as `python` on PATH, for XeMFG input acquisition and extraction;
- **Git**, and an internet connection for the first build.

Then, from a command prompt (in PowerShell, type `.\build.cmd`):

```bat
git clone https://github.com/xiyang029/XY-Nexus.git
cd XY-Nexus
build.cmd release
build.cmd release-x86
```

- `build.cmd` runs `tools\fetch_deps.cmd` before configuring. The dependency script fetches the pinned NGX, Streamline, ReShade, Dear ImGui, MinHook and XeSS dependencies into `third_party\_deps`, and checks the XeMFG release inputs. It does not supply the NVIDIA NR runtime or custom model weights. See [XeMFG input acquisition](docs/xmx-build-inputs.md) for verification, cache and offline behavior.
- `build.cmd release` makes `build\release\XY-Nexus.addon64` and `build\release\XY-Nexus-helper64.exe`.
- `build.cmd release-x86` makes `build\release-x86\XY-Nexus.addon32`.
- The add-ons and the helper check each other's build id, so always use the ones from the same build.

From a Visual Studio x64 developer shell, build and run the basic panel/configuration checks:

```bat
cmake --build build/release --target nexus_panel_smoke nexus_deploy_features_regression
build\release\nexus_panel_smoke.exe
build\release\nexus_deploy_features_regression.exe
```

On systems where localized MSVC include output prevents Ninja from tracking header dependencies, use `cmake --build build/release --clean-first` after changing shared structures. An incremental link alone does not verify that every consumer was rebuilt.

For a standalone panel preview, run `.\Preview-UI.ps1` from PowerShell. Use `.\Preview-UI.ps1 -Rebuild` after editing the UI; close any existing preview window first. The preview exercises the panel without a game and does not validate NR or frame generation.

Feature-specific regression targets and their scope are listed in [the deployment guide](docs/deploy-feature-port.md#构建和回归). XeMFG acquisition checks run with `python -m unittest discover -s tools -p test_xemfg_inputs.py`.
