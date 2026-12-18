# 部署功能、配置与验证

维护日期：2026-12-11。当前行为以设置表和运行代码为准。初始移植基线为 GITC Uplift 2.1.0（82db9512097c50057676f134e1bbc45a002764ca），初始功能来源为 5a3117ac04c4a8d0d737f16410b28b9e2d7f0f02；这些提交不代表当前分支状态。

## 功能与实现

| 功能 | 实现与说明 |
| --- | --- |
| FOV 与独立横纵密度 | src/nr/foveation.hpp、shaders/foveation.hlsli、颜色/运动矢量处理及工作尺寸规划 |
| 自定义分辨率高度 | 设置表 → 帧配置 → 阶段尺寸；分辨率和 FOV 在释放控件后应用 |
| DLSS SR / RR | 预设、渲染比例、NGX 创建/求值钩子及原始设置恢复 |
| FG / Dynamic MFG / Reflex | 运行时能力读取、原生 Reflex 覆盖和帧率限制；请求拒绝时不回退软件锁帧 |
| FG Off 与 UI 校正 | HUD 标签、合成和 Before FG 路由，见 [专门说明](fg-off-ui-correction.md) |
| XMX | 运行时选择及构建输入，见 [运行说明](xmx-runtime.md) |
| NVFP4 / FP8 | 模型选择、NVAPI 钩子和失败恢复，见下方模型配置和 [移植决策](deploy-feature-port.md#nvfp4--fp8-维护) |
| 原生 NR | Parameters / After / Replace，见 [输入策略与验证](native-nr-replacement-testing.md) |
| 私有面板 | 六个 Tab、双语、独立字体/ImGui 上下文、快捷键和预览工具 |

Classic 和 Edge-aware 当前使用紧凑 2×2 插值范围；Edge-aware 保留原图亮度引导、固定 sigma 和最低权重回退。FOV 坐标映射仍保留。Look 稳定和 NR 变化稳定是独立功能：后者时间常数固定为 60 ms，D3D12 / Vulkan 共用着色器；稳定切场依据平均亮度变化超过 1.5 档。

## 配置与模型

- UICorrection 和 FG Off 的持久化值、默认值及旧键处理统一见 [FG Off 与 UI 校正](fg-off-ui-correction.md)。
- ConfigVersion、AutoExposureMode、DLSSQualityMode、DLSSAutoExposure 已退役，不再读取或写入。曝光和混合值直接读取当前键。
- NR 自动使用已启用效果提供的 NEXUS_MASK。面板和帧配置均无 Mask 开关，旧 Mask 键被忽略。
- 实验性 MaskBlendMode 0–3（默认 1）传入 Nexus 的 D3D12/Vulkan NR 层，独立后续层使用同一值；面板不绘制此项。它与外部 NEXUS_MASK 不是同一功能。
- 隐藏的 Performance 1–6（默认 3）以 Performance - 1 写入 NGX PerfQualityValue。自建 NR 指定 ScalingRatio = 1；不能仅凭缩放查询反汇编推断该项能改变推理速度。
- 面板模型为 Default (0)、Legacy (1)、Small FP8 (2)、NVFP4 Original (4)、NVFP4 2x (21)、NVFP4 3x (22)、FP8 2x (23)、FP8 3x (24)。旧 FP8 17/19 与 18/20 分别映射至 23 与 24；15/16 被拒绝，不迁移。
- 第 2–10 层可使用独立亮度/颜色强度，在人脸保护之前执行；跟随第 1 层时不应用独立强度。
- 历史相关外观滑块在共用面板入口按 100 ms 合并提交；释放或离开控件立即提交最终值。分辨率和 FOV 保持释放后应用。

## 构建和回归

构建环境和头文件依赖注意事项见 [贡献指南](../CONTRIBUTING.md#building-from-source)。常规入口为 build.cmd release、build.cmd debug、build.cmd release-x86。测试目标不属于默认 release 构建，需要显式指定。

| 目标 | 覆盖范围 |
| --- | --- |
| nexus_deploy_features_regression | 配置加载/保存、退役键忽略、尺寸、模型映射、逐层强度和曝光判定 |
| nexus_panel_smoke | 中英文六个 Tab、鼠标交互、字体纹理生命周期和绘制数据 |
| nexus_dlss_ratio_regression、nexus_dlss_swap_regression | SR/RR 比例、预设切换、冷却和恢复 |
| nexus_streamline_sr_regression、nexus_streamline_sr_capture_regression | D3D12 补充 FG 的初始化、资源寿命、相机重投影、原生 FG 接管和关闭恢复 |
| nexus_streamline_sr_smoke | 用实际 Streamline 运行库验证 2×、关闭、3×、调整交换链后的恢复，并记录 GPU 时间戳 |
| nexus_fg_hud_inputs_regression、nexus_hud_present_regression | FG/HUD 生命周期、路由和像素合成 |
| nexus_reflex_limiter_regression | Reflex 模式、限制和恢复 |
| nexus_native_nr_regression | 模式互斥、严格输入读取、六参数恢复、替换回退、区域/FOV/像素检查 |
| nexus_nvfp4_scratch_regression、nexus_nvfp4_failure_regression | 模型隔离、临时资源、内核失败和设备移除 |
| nexus_nr_regression、nexus_vk_nr_regression | D3D12/Vulkan 图像处理、逐层强度、曝光和稳定 |
| nexus_xmx_cuda_regression、nexus_xmx_pipeline_benchmark | CUDA 接管/回退；完整 XeFG 离线测量 |

从 Visual Studio x64 开发者命令行显式构建相应目标，再运行 build/release 下的同名 EXE。基本面板/配置命令见贡献指南。

这些检查使用受控资源和测试宿主，不等同于游戏内对实际 DLSS/XeFG 运行时和外部权重的兼容性实测。历史本机日志不随仓库分发。第三方许可范围见 [第三方通知](../THIRD_PARTY_NOTICES.md)。

### D3D12 仅有 SR/RR 时的补充帧生成

游戏提供的无 HUD 标签优先。缺少该标签时，插件会尝试使用尺寸、格式和完整区域都与交换链匹配的 SR 输出。如果仍缺少颜色，Streamline 路径可在 SR 成功后使用同一帧、同一视口明确标记的粒子、透明物体或雾效后颜色补缺。景深后颜色可以替换这些备用输入。插件不从最终交换链画面推断无 HUD 图像。备用输入可能缺少色调映射等后处理，仍需在游戏中检查 HUD 边缘和亮度变化。

只有游戏明确标记为 `eValidUntilPresent` 的颜色才直接交给 DLSS-G。短期资源需要在有效的命令列表上复制。直接 NGX 路径仍即时复制深度、运动矢量和可用颜色。面板将倍率设为 Off 后，插件停止为补充 FG 捕获这些资源。游戏原有标签和 UI 校正独立处理。

直接 NGX 路径保留以渲染像素为单位的抖动，按运动矢量的实际区域归一化有符号缩放。运动矢量分辨率标志、抖动标志或缩放方向改变时重置历史。动态分辨率正常变化不会单独触发重置。

直接 NGX 路径在深度、运动矢量、抖动或相机参数校验失败时立即断开相机历史。正在插帧或存在提前渲染时，仅保留坏帧的队列位置，不提交失效纹理。该帧到达 Present 时暂停插帧，向运行库请求保留模型资源，保留 Reflex 设置。连续第三次缺失时完整释放，下一次有效输入可以重新激活。运行库拒绝必要的常量或标签时立即停止本次接管。提供视图和投影时，单帧朝向变化超过 120° 或位移超过近裁剪距离的 1024 倍也会触发历史重置。这些阈值不能识别所有菜单或传送。游戏自行提交的 Streamline 常量保持原样。

按帧标签最多排队三帧，旧版全局标签最多一帧。溢出或 Present 失败、被遮挡时，插件丢弃失去对应关系的资源和令牌，暂停补充 FG，按剩余队列长度加一等待主交换链成功 Present 后再接收新输入。此期间不主动阻塞线程。多视口和不兼容交换链仍会停用接管。

用 `nexus_streamline_sr_smoke.exe <Streamline 目录> <模式>` 在前台运行。默认使用 1280×720，采样第 141–220 帧，报告中位数与 P95。4K 模式仅在 80 个样本均有焦点、状态正常且发生插帧时报告 GPU 时间。不同区间的时间不能直接相加，也不能据此推算整帧耗时。

| 模式 | GPU 时间戳覆盖范围 |
| --- | --- |
| `synthetic` / `sr-present` | DLSS 求值及无 HUD 标签，分别使用短期输出和有效至 Present 的输出。后者还验证面板倍率 Off 后恢复 3× |
| `post-dof` / `post-dof-present` | 景深后颜色标签及无 HUD 更新，分别使用临时纹理和有效至 Present 的纹理 |
| `ngx-host-sr` | 模拟直接 NGX SR 求值完成后的输入桥接，使用实际 DLSS-G 运行库。运行库目录需命名为 Streamline |
| `ngx-host-sr-4k` / `ngx-host-sr-4k-no-color` | 2560×1440 R32F 深度和 RG16F 运动矢量，3840×2160 输出。前者额外提交 RGBA8 无 HUD 颜色，后者仅作对照。时间戳不含 SR 推理、交换链复制和 Present 内的插帧 |

2026-12-18 在 RTX 5070 Ti 上测试，每组 80 帧均呈现 160 帧。完整输入桥接的 GPU 时间中位数为 0.114 ms，P95 为 0.120 ms。仅深度和运动矢量时，中位数为 0.050 ms，P95 为 0.053 ms。两次中位数相差约 0.063 ms。该对照使用固定纹理，不代表实际游戏帧率或取消颜色输入后的画质。

#### Reflex 时序和帧节奏

补充 FG 保留运行库已接受的原生低延迟或 Boost 设置。游戏未启用 Reflex 时，插件可临时启用基础低延迟模式，保留游戏单独设置的帧率上限、热键和线程 ID，退出补充 FG 时恢复原设置。插件只补齐游戏最后一个成功标记之后的阶段。游戏已提交 `PresentStart` 时，由游戏负责 `PresentEnd`。

只有 Streamline 显式帧号连续、同一线程提交、Present 成功且没有已排队的后续帧时，插件才考虑为下一帧调用 Reflex Sleep。游戏启用 Reflex、调用 Sleep 或提交 `SimulationStart` 时优先由游戏控制。观察到游戏主动等待或提交模拟开始后，只有运行库已接受游戏的 Off 且连续八个符合条件的真实帧都没有原生等待或模拟开始，插件才会恢复代为等待。游戏重新接手同线程同一令牌时，已完成的等待和模拟开始不重复执行。直接 NGX、隐式帧号、非阻塞 Present、遮挡和失败均跳过等待。缺帧或调整交换链会清除预测状态。等待期间不持有帧锁，返回后重新核对令牌和当前状态。

在前台分别运行 `reflex-pacing` 和 `reflex-host-pacing`。前者模拟游戏启用 Boost、主动等待且仅提交模拟开始标记，后者模拟游戏关闭 Reflex 但设置独立上限，由插件补等待。两组均设置输出上限 80 FPS（12,500 µs），仅用于测试。采样期间关闭测试宿主的固定延时。

| 采样帧号 | 倍率 | 相邻真实帧开始调用 Present 的目标间隔 |
| --- | --- | --- |
| 141–220 | 2× | 25.0 ms |
| 361–440，切换倍率并调整交换链后 | 3× | 37.5 ms |

每段要求 80 个前台样本均成功插帧，最多允许 8 个样本偏离目标超过 10%。记录中位数、P95 和超出范围的样本数。这些间隔反映真实帧提交节奏，不能直接推算生成帧的上屏间隔或输入到显示的延迟。插件代为等待时，Present 的 CPU 耗时包含这段等待。

| 附加测试模式 | 检查内容 |
| --- | --- |
| `ngx-recovery` | 注入单帧和连续三帧缺失深度、队列溢出，检查异常期间停止插帧并自动恢复 |
| `reflex-handoff` | 游戏从 Boost 切换到 Off 再切回 Boost，检查两段稳定期的限帧 |
| `reflex-pacing-long` / `reflex-host-pacing-long` | 原生等待和插件等待各按 3×、4×、2× 测试。每档预热 40 帧，采样 1,000 帧，需要支持 4×。检查焦点、插帧数量和状态，偏离目标超过 10% 的样本占比不得超过 10% |

开启 `DiagnosticBeforeFG=1` 后，查看日志中的 `FG pacing`。每个报告窗口至少持续 5 秒和 120 次 Present。各项 P99 使用最近最多 1,024 个有效样本，按最近秩计算。间隔从有效真实帧出队开始计算，排队时间从捕获入队计算到 Present 前出队，峰值为插件队列深度。Present 时间只覆盖被调用的呈现函数，插件额外的 Reflex 等待单列。没有等待样本时该项为零。这些均为 CPU 时间，无法测量显示器实际出图或输入延迟。

## NVFP4 / FP8 维护

### 来源与采用范围

实现源于 wilsjo2/OptiScaler-DLSSNR-PreSR-Multipass。初始本地移植 aaa57bd3aa0fad46e98d908e4db3752ad6121d56 对应上游 8bc0978430a9406da1a46668dd6046637c88412f；后续选择性采用至 v0.10.3.2 的模型映射和权重完整性检查。历史版本曾使用其他预设编号并临时移除 FP8；那些中间状态不再作为使用说明。

| 来源或本地改动 | 保留内容 |
| --- | --- |
| d3299ce5（2026-11-18 比较） | Swin、Net、FFN 的 SetComplete 及工作/混合权重故障检测；不采用上游整套命令列表代理寿命层。 |
| fca8f4c1、e58d15b6、7f01938 | 自定义 FP8 权重、输出块形式和设置校验；不采用校准器、命名预设、INT8 或 Vulkan 自定义模型。 |
| 9a1f3419、13328dc8 | 可选 FP8 包按集合独立报告解析错误；缺失模型在求值前拒绝；内核故障锁存到当前录制作用域并重置后续历史。 |
| cb6b6077（2026-12-03 比较） | FP8 在首次内核前完成权重上传，只对准备好的命令列表启用；失败不偷偷替换为另一模型。 |
| v0.10.3.2（2026-12-08 比较） | 模型编号、逐集合完整性和实际工作检查，恢复自定义 FP8 2x/3x。 |

许可和归属保留在 [第三方通知](../THIRD_PARTY_NOTICES.md) 与 LICENSES/NVFP4-GPL-3.0.txt。权重不是源码仓库依赖；不要把历史包的编号当成当前面板选项。

### 资源和失败处理

FFN 使用本地 RecordingScope 记录租约，缓冲需同时满足 GPU 完成及命令录制释放才可退休。可复用列表在首次执行完成后仍保留原缓冲；无追踪调用保留原六尺寸上限及设备销毁寿命。此策略不承诺游戏仍持有旧列表时的固定峰值显存节省。

FFN、Swin、Net、FP8 共享上传分配、提交和 fence 等待工具。提交失败后资源继续随设备保留，避免 GPU 引用悬空；FP8 保留 COPY queue / COMMON 状态。首次上传仍可阻塞。

每次求值前检查所选模型的完整权重；求值后检查实际内核工作、错误配对和混合集合。缺失文件、上传异常、未知布局或工作不完整均拒绝该帧；失败不会作为普通 Model A 成功返回。

### ViT 资源验证记录

2026-12 的记录使用上游 v0.10.2 包的 nvfp4/vit4/vit4.cubin，SHA-256 为 375f16315a9788f18a95f074b3ed038fe06b40faa00fe794e3e5ceb3a3939802。该轮十二组首块 GPU 对比在三个模型、四种 token 数下输出逐字节一致。它只覆盖该资源和测试范围；模型仍需其余清单、权重和模块。

### Feed-forward replacement at all supported resolutions, 2026-12-08

The local host requires the complete selected NVFP4 model, including its feed-forward weights. Upstream's performance threshold (`minTokens = 1600`, width * height / 3840) cannot be used here: it leaves only FFN on the runtime's weights while the other layers use the selected model. The complete-model check then rejects Original (4), 2x (21) and 3x (22) with `0xbad00002`, as seen at 192 tokens in ReShade.log.

Original, 2x and 3x use `ffn_v2_trained.bin`, `ffn_v2_set10.bin` and `ffn_v2_set11.bin`, respectively. FFN has no fixed token threshold. It validates the runtime's dimensions and launch layout against the kernel interface. A supported `small_contract` manifest entry can select a different NVFP4 kernel for the same weights.


### 验证入口

在已配置 release 的 Visual Studio x64 开发者命令行运行：

~~~bat
cmake --build build/release --target nexus_nvfp4_failure_regression nexus_nvfp4_scratch_regression nexus_nr_regression
build\release\nexus_nvfp4_failure_regression.exe
build\release\nexus_nvfp4_scratch_regression.exe
build\release\nexus_nr_regression.exe
~~~

检查覆盖模型选择、缺失/损坏权重、WARP 上传、命令列表隔离、临时资源寿命、内核失败与历史恢复。受控或模拟内核检查不代替用户提供 NVIDIA NR 运行时后的游戏实测。
