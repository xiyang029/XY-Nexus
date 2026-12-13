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
- ConfigVersion、AutoExposureMode、DLSSQualityMode、DLSSAutoExposure 和 StabilizeChangeMs 已退役，不再读取或写入。曝光和混合值直接读取当前键。
- NR 自动使用已启用效果提供的 UPLIFT_MASK。面板和帧配置均无 Mask 开关，旧 Mask 键被忽略。
- 实验性 MaskBlendMode 0–3（默认 1）传入 Uplift 的 D3D12/Vulkan NR 层，独立后续层使用同一值；面板不绘制此项。它与外部 UPLIFT_MASK 不是同一功能。
- 隐藏的 Performance 1–6（默认 3）以 Performance - 1 写入 NGX PerfQualityValue。自建 NR 指定 ScalingRatio = 1；不能仅凭缩放查询反汇编推断该项能改变推理速度。
- 面板模型为 Default (0)、Legacy (1)、Small FP8 (2)、NVFP4 Original (4)、NVFP4 2x (21)、NVFP4 3x (22)、FP8 2x (23)、FP8 3x (24)。旧 FP8 17/19 与 18/20 分别映射至 23 与 24；15/16 被拒绝，不迁移。
- 第 2–10 层可使用独立亮度/颜色强度，在人脸保护之前执行；跟随第 1 层时不应用独立强度。
- 历史相关外观滑块在共用面板入口按 100 ms 合并提交；释放或离开控件立即提交最终值。分辨率和 FOV 保持释放后应用。

## 构建和回归

构建环境和头文件依赖注意事项见 [贡献指南](../CONTRIBUTING.md#building-from-source)。常规入口为 build.cmd release、build.cmd debug、build.cmd release-x86。测试目标不属于默认 release 构建，需要显式指定。

| 目标 | 覆盖范围 |
| --- | --- |
| uplift_deploy_features_regression | 配置加载/保存、退役键忽略、尺寸、模型映射、逐层强度和曝光判定 |
| uplift_panel_smoke | 中英文六个 Tab、鼠标交互、字体纹理生命周期和绘制数据 |
| uplift_dlss_ratio_regression、uplift_dlss_swap_regression | SR/RR 比例、预设切换、冷却和恢复 |
| uplift_fg_hud_inputs_regression、uplift_hud_present_regression | FG/HUD 生命周期、路由和像素合成 |
| uplift_reflex_limiter_regression | Reflex 模式、限制和恢复 |
| uplift_native_nr_regression | 模式互斥、严格输入读取、六参数恢复、替换回退、区域/FOV/像素检查 |
| uplift_nvfp4_scratch_regression、uplift_nvfp4_failure_regression | 模型隔离、临时资源、内核失败和设备移除 |
| uplift_nr_regression、uplift_vk_nr_regression | D3D12/Vulkan 图像处理、逐层强度、曝光和稳定 |
| uplift_xmx_cuda_regression、uplift_xmx_pipeline_benchmark | CUDA 接管/回退；完整 XeFG 离线测量 |

从 Visual Studio x64 开发者命令行显式构建相应目标，再运行 build/release 下的同名 EXE。基本面板/配置命令见贡献指南。

这些检查使用受控资源和测试宿主，不等同于游戏内对实际 DLSS/XeFG 运行时和外部权重的兼容性实测。历史本机日志不随仓库分发。第三方许可范围见 [第三方通知](../THIRD_PARTY_NOTICES.md)。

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
cmake --build build/release --target uplift_nvfp4_failure_regression uplift_nvfp4_scratch_regression uplift_nr_regression
build\release\uplift_nvfp4_failure_regression.exe
build\release\uplift_nvfp4_scratch_regression.exe
build\release\uplift_nr_regression.exe
~~~

检查覆盖模型选择、缺失/损坏权重、WARP 上传、命令列表隔离、临时资源寿命、内核失败与历史恢复。受控或模拟内核检查不代替用户提供 NVIDIA NR 运行时后的游戏实测。
