# Third-party notices

The original GITC Uplift MIT copyright and permission notice is in `LICENSE`.
Third-party components retain their respective licence notices below.

## MFGAdaUnlock-RenoDx (MIT) — Copyright (c) 2026 ImDreamt

The SR-only Streamline frame-generation route in `src/fg_host/streamline_sr.*`
and its integration derive from the Route A policies and Reflex drive in
`mavismmg/MFGAdaUnlock-RenoDx`, commit `83e1219f95a246db4fe5e43e78c8517b51ac53f4`.
The full notice is retained in `LICENSES/MFGAdaUnlock-RenoDx-MIT.txt`.

## NVFP4 4-bit NR kernels (GPL-3.0) — from OptiScaler by wilsjo2
The four-bit NR implementation in `src/nvfp4/` (the NvAPI CUDA-on-D3D12 Model A replacement and its
weight loader) and the hook in `src/addon/nvfp4_hook.cpp` derive from the NVFP4 work in OptiScaler
v0.9.0 (https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass). That work is licensed under the
GNU General Public License v3.0. Its full licence is retained in `LICENSES/NVFP4-GPL-3.0.txt`.
The trained weight files are not committed: the user supplies them in
`gitc-uplift.addon64`'s directory under `nvfp4/`. Source: https://github.com/wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass

## openNR (MIT) — Copyright (c) 2026 Carlos Lopez Jr.
Snippet loading, caller-identity spoof and NGX parameter-provider logic in `src/nr/snippet.cpp`
and `src/nr/pe_imports.cpp` are derived from `benchmarks/native/include/neural_rendering_direct.hpp`.
Source: https://github.com/clshortfuse/openNR

## RenoDX (MIT) — Copyright (c) 2025 Carlos Lopez Jr.
The luminance Neutwo tonemapper (`shaders/color_common.hlsli`) and the
UpgradeToneMap-style restore semantics derive from RenoDX. The DLSS-SR override mapping follows the NGX SDK header,
not RenoDX.
Source: https://github.com/clshortfuse/renodx

## NVIDIA NGX SDK headers
Fetched at build time from https://github.com/NVIDIA/DLSS into `third_party/_deps/` and used
under the NVIDIA RTX SDKs license. Not redistributed by this repository or its releases. Only the SDK's
headers are fetched; no NVIDIA library or binary is linked, committed or redistributed. NVIDIA's DLSS-NR
runtime (`nvngx_dlssnr.dll`) is supplied by the user and loaded at run time.

## Intel XeSS Frame Generation program data — Intel Corporation's work, under Intel's XeSS SDK licence
The XMX mode (`src/xmx/`) runs Intel's XeSS Frame Generation multi-frame model inside DLSS-G's
`EvaluateFeature`. It embeds compute shader programs (DXIL) that run that model on non-Intel GPUs:
46 of the 54 are derived from programs in Intel's XeSS SDK (`libxess_fg.dll`) and were modified by
MFG Unlocker; the others are MFG Unlocker's own. Seven replacement shaders shipped here are
MFG Unlocker's own HLSL (`src/xmx/vendor/port/*.hlsl`); this build extracts their compiled DXIL
from the latest stable release, alongside the CUDA fatbin. The local shader/kernel sources are retained
for inspection and offline rebuilding.

These programs remain subject to Intel's licence terms for the XeSS SDK.
They are never committed: `tools/fetch_deps.cmd` checks and downloads the latest stable
MFG Unlocker DLL into `third_party/_deps/mfgunlocker/` (ignored by git), and
`tools/prepare_xemfg_inputs.py` reads the programs out of its RCDATA section at build time, verifying
the DLL against published SHA-256 checksums and every program against that release's manifest.
The matching source contracts validate CUDA parameters, layer geometry and kernel identities.
`release-info.json` and the build's `xmx-inputs/input-provenance.json` record the exact release,
commit and payload digests. Do not redistribute `gitc-uplift.addon64`.

No Intel XeSS SDK binary, model weights or tensors are included. The mode uses the `libxess_fg.dll`
and `libxell.dll` the user supplies beside the add-on. Intel and XeSS are trademarks of Intel
Corporation or its subsidiaries.
Source: https://github.com/dashdogy/MFG-Unlocker (latest stable by default; v1.7.3 verified on
2026-12-07, DLL SHA-256 `ae31d1d4…`), derived from
https://github.com/intel/xess

## XeFG CUDA route and caller-list adoption (MIT)
The tensor-core route and kernels in `src/xmx/vendor/cuda/` derive from MFG-Unlocker,
Copyright (c) 2026 Michael Robles. The caller-list adoption and known-wrapper table handling follow
`src/MfgPort/Cuda/cuda_route.cpp` in realdody/dlssg-to-xefg-xmx at commit
`7d9c0db6476613cfc40b0c96e7a25a708e66fd84`, whose NOTICE.md identifies this CUDA port as MIT-licensed.
Its full permission notice is retained in `LICENSES/MFG-Unlocker-MIT.txt`.
Sources: https://github.com/dashdogy/MFG-Unlocker and https://github.com/realdody/dlssg-to-xefg-xmx

## Intel XeSS SDK headers
Fetched at build time from https://github.com/intel/xess at tag v3.0.2 into `third_party/_deps/xess/`
under Intel's XeSS SDK licence; sparse-checkout of `inc/` only. Headers only: no XeSS library or
binary is linked, committed or redistributed by this repository. The headers are used solely to name
the XeFG/XeLL types the XMX generator drives.

## ReShade add-on API headers (BSD-3-Clause) — Copyright (C) 2014 Patrick Mours
`include/` of https://github.com/crosire/reshade at tag v6.8.0, fetched into `third_party/_deps/reshade/` at build
time. The API is header-only, so its inline code is compiled into `gitc-uplift.addon64` and `gitc-uplift.addon32`. Not redistributed as source.

## Dear ImGui (MIT) — Copyright (c) 2014-2023 Omar Cornut
`imgui.h` and the `imconfig.h` it includes, at the revision ReShade v6.8.0 pins, sparse-fetched into
`third_party/_deps/imgui/` (`LICENSE.txt` fetched alongside, for this notice). The private panel compiles
the pinned ImGui sources into `uplift_panel`; the ReShade host integration uses ReShade's exported
function table. Source: https://github.com/ocornut/imgui

## OkLab (MIT) — Copyright (c) 2020 Björn Ottosson
The linear sRGB ↔ OkLab matrices in `shaders/color_common.hlsli`.
Source: https://bottosson.github.io/posts/oklab/

## MinHook (BSD-2-Clause) — Copyright (C) 2009-2017 Tsuda Kageyu; Hacker Disassembler Engine 32/64 C — Copyright (c) 2008-2009 Vyacheslav Patkov
`include/` and `src/` of https://github.com/TsudaKageyu/minhook at commit 8fda4f5481fed5797dc2651cd91e238e9b3928c6 (the
commit ReShade v6.8.0's `deps/minhook` submodule records), fetched into `third_party/_deps/minhook/` at build time and
compiled into `gitc-uplift.addon64` and `gitc-uplift.addon32`. Its licence, reproduced in full:

```text
MinHook - The Minimalistic API Hooking Library for x64/x86
Copyright (C) 2009-2017 Tsuda Kageyu.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER
OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

================================================================================
Portions of this software are Copyright (c) 2008-2009, Vyacheslav Patkov.
================================================================================
Hacker Disassembler Engine 32 C
Copyright (c) 2008-2009, Vyacheslav Patkov.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

-------------------------------------------------------------------------------
Hacker Disassembler Engine 64 C
Copyright (c) 2008-2009, Vyacheslav Patkov.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:

 1. Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
 2. Redistributions in binary form must reproduce the above copyright
    notice, this list of conditions and the following disclaimer in the
    documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A
PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE REGENTS OR
CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR
PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF
LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

## Licence texts

### openNR
```text
MIT License

Copyright (c) 2026 Carlos Lopez Jr.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### Dear ImGui
```text
The MIT License (MIT)

Copyright (c) 2014-2023 Omar Cornut

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### ReShade
```text
Copyright 2014 Patrick Mours. All rights reserved.

Redistribution and use in source and binary forms, with or without modification, are permitted provided that the following conditions are met:

  * Redistributions of source code must retain the above copyright notice, this list of conditions and the following disclaimer.
  * Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following disclaimer in the documentation and/or other materials provided with the distribution.
  * Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

### RenoDX
```text
MIT License

Copyright (c) 2025 Carlos Lopez Jr.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### OkLab
```text
Copyright (c) 2020 Björn Ottosson

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```
