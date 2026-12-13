# XMX：运行路径与输入参数

维护日期：2026-12-11。本文描述当前本地实现；外部版本和性能结果按各次实验日期记录。移植决策和输入尺寸说明见下文，离线测量见 [基准](xmx-benchmark-20261207.md)。

## 运行要求

XMX 在 x64 D3D12 的 NGX DLSS-G Evaluate 内工作，呈现仍由 NGX 管理。将用户提供的 libxess_fg.dll 1.3.1.78 和兼容的 libxell.dll 放在 gitc-uplift.addon64 旁；不会随插件提供这些运行库。Preflight 校验 XeFG 的 PE 时间戳，加载后还校验私有布局；其他 XeFG 构建会被拒绝。libxell 的实际加载来源以日志为准。

构建时嵌入的程序与 CUDA fatbin 不能替代运行时 DLL。CUDA 接管失败时保留原 DXIL Dispatch；启用开关或识别到 PSO 本身不能证明 Tensor Core 已实际执行。

## 几个硬件术语

| 名称 | 含义 | 当前 XMX 的对应实现 |
| --- | --- | --- |
| CUDA 卷积调用 | 提交计算神经网络卷积的 CUDA 内核。CUDA 是编程/执行体系，使用 CUDA 不保证使用 Tensor Core。 | 识别 XeFG 的特定卷积 PSO，将对应 Dispatch 替换为 NVAPI LaunchCubinShader；仍在原 D3D12 命令列表中执行。 |
| Tensor Core 路径 | 使用专门的矩阵乘加硬件，把卷积里的大量乘加组合为矩阵运算。 | CUDA 内核中的 INT8 mma.sync，INT32 累加；数据打包、寻址、激活和搬运仍需要普通运算与内存访问。 |
| DP4A 回退 | 对四对打包的 8 位整数做乘加，累加到 32 位整数的点积指令路径。属于 GPU 整数计算，不是 CPU 回退。 | 拦截条件不满足或 CUDA 提交失败时，保留原 DXIL Dispatch。不同 shader 的具体指令由驱动编译决定，不是整个 XeFG 都只有 DP4A。 |
| ALU | 算术逻辑单元，执行加减乘、比较、位运算等普通运算。 | 处理地址、索引、量化、激活和非矩阵运算等。 |
| TMU | 纹理单元，处理纹理寻址、读取、采样/过滤等。整数读取也可以使用纹理通路。 | CUDA 卷积用 tex 指令读取输入与权重；读取不等于进行了纹理过滤。 |

Tensor Core 是张量/矩阵运算加速硬件，但不能把“整个 XeFG”“所有 CUDA 运算”和“Tensor Core”划等号。本实现保持原卷积计算语义，Tensor Core 本身不会自动提高画质。运动矢量、深度、有效区域、历史和 HUD 输入是否正确，才是这里的画质修复重点。

源码依据：src/xmx/vendor/cuda/xefg_cuda_layers.cu 的 Mma32/Mma16、Fetch2D/Fetch1D，以及 cuda_route.cpp 的 Launch/HookDispatch。

## 当前读取的 DLSS-G 参数

以下省略所有键名的 DLSSG. 前缀。资源均为 ID3D12Resource*。

| 参数 | 必需性及缺省行为 | 用途 |
| --- | --- | --- |
| Backbuffer | 必需 | 当前真实颜色帧；模块保留前后两帧副本。 |
| Depth | 必需 | 深度/遮挡判断。 |
| MVecs | 必需 | 运动矢量/重投影。 |
| OutputInterpolated | 必需 | 写回生成帧，或失败时写回真实帧。 |
| OutputReal | 可选 | 第一张生成帧的 Evaluate 中复制真实帧输出。 |
| HUDLess | 可选 | HUD 分离；与 Backbuffer 相同的资源共享捕获副本。 |
| DepthInverted | int，缺省 0 | 深度方向，影响初始化标志。 |
| MvecJittered | int，缺省 0 | 运动矢量是否包含抖动，影响初始化标志。 |
| MvecScaleX / MvecScaleY | float，各缺省 1 | 将游戏的运动矢量缩放到 XeFG 使用的尺度。 |
| JitterOffsetX / JitterOffsetY | float，各缺省 0 | 帧抖动偏移。 |
| Reset | unsigned，缺省 0 | 清空历史；该帧不跨重置点插帧。 |
| CameraViewToClip | void*，可选 | 复制 16 个 float 的投影矩阵；缺失时矩阵保持零初始化。 |
| MultiFrameCount | unsigned，缺省 1，至少 1 | 要求生成的帧数，倍率为它加 1；再受实际模型容量限制。 |
| MultiFrameIndex | unsigned，缺省 1 | 当前请求第几张生成帧，限制在本对帧的有效范围内。 |
| DepthSubrectBaseX/Y、DepthSubrectWidth/Height | unsigned，缺省 0 | 深度有效区域及其纹理内原点。 |
| MVecsSubrectBaseX/Y、MVecsSubrectWidth/Height | unsigned，缺省 0 | 运动矢量有效区域及其纹理内原点。 |

缺失、零尺寸或越界的深度/运动区域按整张纹理处理。两者都没有有效区域声明时，只允许对约 1% 以内的尺寸舍入差异取公共大小；不会把明显不同的图像任意裁成相同尺寸。相同分配尺寸也会处理有效区域声明。

当前**不读取** DLSS-SR 的曝光、法线、粗糙度、反照率、DLSS 模型权重，也不要求 DLSS-G 提供已算好的光流。XeFG 自己执行网络及光流工作。

当前还没有处理 InputBackbuffer、HUDLess、OutputReal、OutputInterpolated 的子区域键；颜色与输出按完整纹理复制。CameraPos、CameraRight/Up/Fwd、CameraNear/Far 等也没有读取或据此构造 view matrix，私有 FrameData.view 与 renderTimeMs 保持零初始化。这是当前适配范围，不能理解为这些信息对所有游戏都没有价值。JitterStrip 的兼容策略仍保留：多帧模型可去掉其拒绝的 jittered-motion 初始化标志，它不是新的运动矢量去抖算法。

私有 InitParams / FrameData / ExecuteParams 中的 ui、view、保留位和堆参数即使目前未赋非零值，也属于二进制 ABI；必须保留尺寸、偏移和零初始化。

参数源码：src/xmx/generator.hpp 的 Generate、Prepare、CaptureInputs、RawArea。SDK 键定义位于 third_party/_deps/dlss/include/nvsdk_ngx_defs_dlssg.h；XeFG 帧常量定义位于 third_party/_deps/xess/inc/xess_fg/xefg_swapchain.h。

## 批量生成与历史寿命

同一真实帧对请求多张生成帧时，首次 Evaluate 尝试一次 Execute 生成整批，后续 Evaluate 只复制对应输出；整批拒绝后不标记复用，后续按单张尝试。超过模型容量时重复最后可用生成帧；若本对没有成功生成，则复制真实帧。OutputReal 只在 requestedIndex=1 写入。

输入深度/运动的有效区域、格式，或 HUDLess 的有无发生变化时，不跨布局使用前一帧；游戏 Reset 与长暂停也阻止不连续帧配对。切换 XMX 会清除帧历史，重新启用后下一次成功 Execute 携带上下文 reset，失败时保留该标记；关闭时把旧帧缓冲移入延迟退休队列。退休采用真实帧对龄估计，不能视为 fence 完成证明。

输出形状变化时缓存并复用兼容上下文，最多保留 16 个；达到上限后拒绝未见形状，已缓存形状仍可恢复。切换上下文后下一次成功 Execute 携带 reset。此上限与复用策略不等于可无限创建新分辨率；需要时返回已用尺寸或重启游戏。

## 验证入口

在 Visual Studio x64 开发者命令行中，先完成常规 release 构建，再显式构建测试目标：

```bat
cmake --build build/release --target uplift_xmx_cuda_regression uplift_native_nr_regression uplift_xmx_pipeline_benchmark
build\release\uplift_xmx_cuda_regression.exe
build\release\uplift_native_nr_regression.exe
```

实际 NVAPI 内核验证使用 uplift_xmx_cuda_regression 的 --driver 参数，指向 build/release/xmx-inputs/xefg_cuda_layers.fatbin。实际 XeFG/XeLL 布局检查使用 uplift_native_nr_regression 的 --xmx-layout 参数，后接用户提供的 libxess_fg.dll 与 libxell.dll 路径；复制微基准为 --xmx-copy-bench。完整模型基准的参数见 [离线对比](xmx-benchmark-20261207.md#当前工具与复测)。这些 DLL、历史快照和 build/ 日志不随仓库分发。

构建输入的校验和离线行为见 [输入获取](xmx-build-inputs.md)。改动共享头文件后按 [构建注意事项](../CONTRIBUTING.md#building-from-source) 确保所有消费者重新编译。

游戏日志使用 cuda_first_launch、持续增长的 launch 与 fallback 计数确认卷积接管。gpu evaluate 是一次 Evaluate 的参考耗时；3x 下第二次 Evaluate 只复制输出，不能将两次的平均值当作完整真实帧对耗时。generate-per-call 只对实际 Execute 求平均，input-copy/output-copy 对 Evaluate 求平均。游戏内读回和资源退休按帧龄估计完成状态，不具备离线 fence 测量同样的同步条件，也不能用它证明游戏 FPS 或端到端延迟改善。逐层离线测量数据不随仓库分发。

## 输入尺寸与拒绝诊断

XeFG (the `libxess_fg.dll` 1.3.1.78 this add-on drives) validates every input's shape before generating and
refuses the frame with `-4` when a rule is broken. The refusal is per frame and silent: the tell is the
`xmx rates` log line, where `refused` climbs with `asked` while `generated` stays at zero, and the picture
stutters because the hook then copies the back buffer (the frame rate even goes *up*). A `-4` alone is not a
symptom; the mode is expected to survive it.

### The rule that bit us: depth and motion vectors must be the same size

Intel's developer guide: depth's "buffer size must be the same as the motion vectors buffer", and the tagged
resources of a group share a `resourceSize`. Measured 2026-11-03 at a 2048x1152 swap chain: settings whose
two sizes agree generated everything; quality 0.67 -- depth 1368x772 against motion vectors **1367x769** --
refused every frame for a whole session. One column and three rows are enough: the check is exact.

### Two explanations that were measured and are wrong

Do not reintroduce either.

- **An odd row or column.** Trimming 1367x769 to 1366x768 changed nothing: depth stayed 1368x772, the mode
  stayed 100% refused, the tensor-core launch counter stayed flat.
- **An integer ratio to the swap chain.** 0.67's 1367x769 is 1.5:1 and works as soon as the two agree; 0.5's
  exact 1:2 was never the reason it worked. Low-res motion vectors at any upscaler ratio are supported.

### Capture policy

The parameter rules above are implemented by MatchDepthAndMotion, InputArea and SharedArea. Captures retain allocation size and atlas origin; eligible single-mip, single-layer, non-MSAA, non-depth/stencil inputs copy only the declared region, while restricted resources keep a full copy.

### Open: the short-lived 1368x1024 depth

One session (2026-11-03, 09:57:05-09:57:19) logged 24 frames whose depth was 1368x1024 against 1367x769
motion vectors: 40 refused frames inside a 2s window that otherwise generated everything. Unexplained; it
looks like a pass resolving depth at another geometry (1024 = 1152 x 8/9) rather than a mip of the 1368x772
buffer. Whoever picks it up should first find what the player was doing in those seconds.

### Reading it out of a log

Read the game's `ReShade.log`, written through `xess_mod::WriteLog`. Three lines answer "is XMX generating, and if
not why": `xmx arguments` (every distinct resource set handed to XeFG, one line per change), `xmx refused
execute refused: ... previous ... | next ...` (what XeFG said no to), and `xmx rates over 2000ms asked N ...
generated N ... refused N | pairs N ... | execute Nus avg` (the per-2s truth, unaffected by the 48-line cap on
the generator's own log). For large files, inspect a bounded tail or narrow the search to these prefixes.

### Historical video-memory observation

A player saw XMX use nearly twice NVIDIA's frame generation memory. Upstream measured it on the Streamline
Sample at 2560x1440 4x (RTX 4070 SUPER, Windows' per-process dedicated counter): no FG 1267 MiB, NVIDIA's
DLSS-G +580 MiB, XMX +975 MiB, of which XMX's own copies are 160 MiB in 11 resources. Creating XeFG's context
for 3 generated frames instead of 5 changed nothing. That measurement did not show a capacity-related saving, so no
capacity option was added (upstream 1.10.0, `603a4fa`). The 160 MiB is the copies' own allocations; this port's
generator retains input allocations at their own shapes (above), so the number is a historical reference,
not a local measurement. The maintenance decisions below retain the reason for omitting the capacity option.


## 移植来源与维护决策

### 来源与比较基线

生成器来自 mavismmg/MFGAdaUnlock-RenoDx，初始移植提交为 0d55206。历史比较从 3b8889f 经 efc1fe7（1.8.4）、2928eeb（1.8.6）、1226d4f（1.9.0）、c25358c（1.10.0）、395ed32（1.10.1）至 8b854ff（2026-11-22）。这些是已记录的比较基线，不表示上游当前版本。

CUDA 路由和内核来自 dashdogy/MFG-Unlocker；Execute 调用者列表接管参考 realdody/dlssg-to-xefg-xmx 提交 7d9c0db6476613cfc40b0c96e7a25a708e66fd84。构建资源来源和摘要由 [输入获取流程](xmx-build-inputs.md) 记录；许可归属见 [第三方通知](../THIRD_PARTY_NOTICES.md)。

### 保留的实现

| 范围 | 本地行为及依据 |
| --- | --- |
| 运行库 ABI | 仅接受 libxess_fg.dll 1.3.1.78 对应的身份和布局；私有结构尺寸、偏移及零初始化保留。拒绝不匹配版本。 |
| 输入尺寸 | 深度和运动矢量保留各自分配及 atlas 原点；有效区域先解析再匹配。无裁剪声明时保留 1% 舍入门槛，避免把明显不同几何强行裁齐。详见 [输入尺寸](xmx-runtime.md#输入尺寸与拒绝诊断)。 |
| 资源状态与复制 | 计算列表的图形专用状态降为非像素着色器状态；直接列表使用调用方声明的状态。副本合并共享源查找，HUDLess 与 Backbuffer 同资源时共享捕获。 |
| 运行库生命周期 | 初始化、版本验证、模型发布及 CUDA 安装只执行一次；重建上下文复用模块。拒绝形状被记忆，成功形状清除失败状态。 |
| 模型兼容 | 保留 JitterStrip 和 2x 模型回退；超出模型容量的请求重复最后一张已生成帧。此项不保证新增帧质量。 |
| CUDA 接管 | 每次实际 XeFG Execute 前采用调用者命令列表；每线程保留八个列表的录制状态并跟踪嵌套转发。已知包装层通过公开 QueryInterface 解包原生设备、heap/list，校验边界和引用寿命。 |
| CUDA 失败 | 未知列表、绑定不完整、描述符不合法和 launch 失败保留原 DXIL Dispatch；驱动异常关闭本会话 CUDA 路由。 |
| 诊断 | 保留 cuda_first_launch、launch/fallback 计数、2 秒生成速率；GPU 计时按单次 Evaluate 采样，分别报告输入复制、XeFG Execute、输出复制，并保留整段 GPU 时间。OutputReal 只在请求索引 1 复制，多帧计时覆盖最后输出。 |

### 没有采用的上游功能

- 提供程序模块多槽安装、预 Ada NVIDIA 内核重定向、自动早期加载及其面板：本地在 NGX Evaluate 内生成，不能直接套用上游提供程序安装模型。
- XeFG 自持交换链的 Present/Sleep/延迟控制器：当前呈现由 NGX 管理，单换资源包不会带入这些控制器。补充帧生成路径现在在 NGX hook 安装前创建 FG feature 时也会在首次完整评估中收养该 feature；这保证“补充帧生成 + XMX”双开不依赖启动时序。
- 上游 HUD 重合成与 HudGuard：会改变交给 XeFG 的输入和输出合成策略；本地未加入该通路。Uplift NR 的 [UI 校正](fg-off-ui-correction.md) 是另一条处理链。
- 取消无声明输入的 1% 尺寸门槛：曾观察到 1368×1024 深度对 1367×769 运动矢量，强行匹配会掩盖几何错误。
- 以生成帧容量换显存的设置：历史上游测量未显示收益。显存数据不能代替本地当前分配测量。
- 紧凑历史纹理：2026-12-07 的实验虽节省分配并保持测试图一致，耗时回退不稳定，已撤回；当前仍保留原分配和 atlas 坐标。

### 已记录验证的边界

2026-12-07 的受控验证覆盖包装层解包、CUDA/DP4A 回退、真实 NVAPI INT8 卷积的 1024 字节参考输出，以及完整 XeFG 的 1080p 2x/6x、全图/atlas 输入。Naraka 的一段日志记录 191331 次 CUDA launch、零 fallback。这些记录分别证明当时的测试和会话，不证明当前所有游戏、所有模型或端到端延迟。

MFG-Unlocker v1.7.3（提交 753953773d4925bece82f92f191d0747b9973105）的已核对资源与上一轮提取的 63 个 payload 文件逐字节一致；更新插件版本不等于更新卷积内核或画质算法。

### 再次比较上游

在仓库根目录执行：

~~~sh
git clone --filter=blob:none --sparse https://github.com/mavismmg/MFGAdaUnlock-RenoDx.git build/upstream-reference
git -C build/upstream-reference sparse-checkout set src/addons/mfgunlock tests
git -C build/upstream-reference log --oneline
~~~

选定明确的 base/head 提交并记录日期；先确认该版本的目录布局。比较 ABI、调用约定、资源状态和 NGX 层等价实现，再决定是否移植。构建输入需通过本地源码契约校验；复测命令与限制见运行说明和离线实验。
