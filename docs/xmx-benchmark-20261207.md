# XeFG 离线实验，2026-12-07

本文保留当日二进制身份、测量和来源判断；“本次”“新版”均指该轮实验。当前输入获取策略见 [构建输入说明](xmx-build-inputs.md)，当前运行与 GPU 计时口径见 [XMX 运行说明](xmx-runtime.md)；历史本机数据和基线快照不随仓库分发。

## 结论

使用用户提供的实际 XeFG/XeLL DLL，在 RTX 5070 Ti 上完成了 XeFG 的初始化、输入捕获、完整模型生成、输出复制与读回。不是仅测一个卷积。

- 普通全图输入：清理前后保存的输出逐字节相同，2x、6x 都如此。
- atlas 有效区域输入：旧生成器忽略相同尺寸深度/运动纹理上的有效区域，新生成器的输出恢复到与正确全图输入相同；合成场景的画质修复得到验证。
- GPU 耗时：多轮测试有明显波动，不能确认稳定提速。2x 的新版中位数更慢，6x 的差距很小。此前约 61.5% 的数字只属于单独复制微基准，不代表完整 XeFG。
- 生成帧数量：两版一样完成全部请求，不代表游戏实际呈现 FPS 增长。
- 没有执行游戏、呈现、Reflex/XeLL 标记与睡眠控制，未测输入到显示的延迟。也未建立原生 NVIDIA DLSS-G 的生成对照。

## 二进制身份

| 文件 | FileVersion | SHA-256 | 本次用途 |
| --- | --- | --- | --- |
| libxess_fg.dll | 1.3.1.78 | EC5E0C65E075570C6EDE72618BB666D0BE0C2E10B2EA9762C0FE8CB8E375AB27 | 实际模型执行 |
| libxell.dll | 1.3.2.10 | D2030DCD694FDA8F2EC7E044B13E6DB8F0B56D4BA9113A5EFAD334E3F3DED8C7 | 生成器的模型发布/帧数解锁所需配套 DLL；未测低延迟调度 |
| nvngx_dlssg.dll | 310.9.16.0 | 8D59D49B36410DD6B62FEF2503A5871D347415BD85D943FA0848563A95DD50C7 | 只核对身份；未执行其生成或呈现 |

测试程序使用经过 SHA-256 比对的 XeFG/XeLL 副本，放在 build/release 下，遵循生产生成器的加载方式。没有改写用户 DLL 或重新部署游戏插件。

最终 release 构建与 CUDA/native NR 回归均通过，包含调用者命令列表接管、CUDA dispatch 替换、DP4A 回退、atlas 区域、历史与 HUD-less 别名转换检查；git diff --check 通过。构建和回归日志分别为 build/xmx-pipeline-final-build.log 与 build/xmx-pipeline-regression.log。

## 测试方法

工具为 tools/xmx_pipeline_benchmark.cpp，生产版本包含当前 src/xmx/generator.hpp；对照版本包含上一轮清理前保存在 build/xmx-module-baseline 的生成器与 policy 快照。为避免重复枚举类型，对照头只把 policy include 改为快照的绝对路径。两者使用相同的当前 host/model/CUDA 路由、同一 DLL、模型与已验证内核，比较重点是生成器的捕获、输入、复制及执行流程，不是两个完整旧/新插件的黑盒比较。

输入为确定性的移动棋盘前景、静态渐变背景、深度与运动矢量。输出 1920×1080 RGBA8，正常场景的深度/运动也为 1920×1080；atlas 场景将有效区域放入 2048×1152 分配，原点 (64,36)，有效大小仍为 1920×1080。

当时的工具每进程 40 对帧，前 8 对预热，其后统计 32 对；每场景每版本启动 3 次独立进程，并交替执行顺序。D3D12 调试层关闭，实际 CUDA launch 非零，fallback 均为零。GPU 时间戳包括输入捕获、XeFG Execute 和本对请求的输出复制；排除输入上传、图像读回、磁盘写入与 DLL/上下文初始化。每对帧使用 fence 等待完成后读时间戳，统计全部请求的生成帧。

CPU 合成输入、逐对提交和同步等待不等同于游戏队列负载，没有锁定 GPU 时钟。各轮 GPU 均值的范围明显重叠，因此这些数据不能证明稳定的整体性能改善，也不能把耗时倒数称为游戏 FPS。

## GPU 结果

数值为“3 次进程各自的 32 对帧均值，再取中位数”，括号为 3 次均值的最小/最大值。单位为 ms/真实帧对，包含该对要求的所有生成帧。

| 场景 | 清理前生成器 | 当前生成器 | 每次统计的生成帧数：前/后 |
| --- | --- | --- | --- |
| 全图，2x | 0.704（0.687–0.843） | 0.805（0.677–0.860） | 32 / 32 |
| atlas，2x | 0.742（0.737–0.979） | 0.856（0.712–0.977） | 32 / 32 |
| 全图，6x | 3.061（2.703–3.105） | 3.027（2.912–3.203） | 160 / 160 |

三轮所有统计帧均为新生成，额外的真实帧重复数为零。2x 每进程含预热共 819 次 CUDA launch，6x 为 2964 次，所有版本 fallback 为零。

## 图像结果

保存每个进程最后一对帧的最后一张生成图，与合成场景对应时刻的解析参考图逐像素比较。RGB 8 位数值域计算，不是感知评分，且不能代表复杂游戏、HDR、HUD、透明物体或所有遮挡类型。这里只用 2x 指标判断 atlas 修复，不据此给 2x 与 6x 模型画质排名。

| 1080p 2x 场景 | RGB 平均绝对误差（0–255） | PSNR |
| --- | --- | --- |
| 普通全图，前/后相同 | 0.0004274 | 77.8404 dB |
| atlas，清理前 | 0.3065723 | 34.2828 dB |
| atlas，修复后 | 0.0004274 | 77.8404 dB |

普通全图在 2x 与 6x 下的前后对比，变化的 RGB 通道数均为 0。atlas 的前后对比有 188865 个通道变化，新版与正确全图输出逐字节相同。测试只证明修复在该构造场景有效。

原始数据与图像在 build/xmx-pipeline，汇总为 summary.json；640×360 的预览为 atlas-comparison.png。每轮目录中保存 metrics.json、generated.ppm、reference.ppm；旁边的同名 .log 保留实际加载路径与 CUDA 日志。

## 当前工具与复测

```powershell
# 在已配置 Visual Studio 编译环境中
cmake --build build/release --target uplift_xmx_pipeline_benchmark
$runtime = 'C:/path/to/user-provided-runtimes'
& .\build\release\uplift_xmx_pipeline_benchmark.exe $runtime build/xmx-pipeline/recheck 1920 1080 1 1
```

最后四个参数是输出宽、高、生成帧数（1 表示 2x，5 表示 6x）、是否使用 atlas。工具仅供本地测试，不加入默认 release 构建。比较旧版时用 CMake 的 UPLIFT_XMX_BASELINE_HEADER 指定本地旧生成器头，并构建 uplift_xmx_pipeline_baseline；旧头必须配套自己的 policy，不能混用两版枚举。快照不是仓库依赖，重新 checkout 后需要自行准备。

当前工具可选的末三个参数为 pairs、warmup、batch-size，必须一起指定，默认分别为 40、8、1。最后一对用于读回所有生成图，排除计时，因此默认只有 31 个计时帧对，与上面的早期 32 对记录不同。可在三参数后追加 --resize 执行上下文尺寸切换检查。

```powershell
& .\build\release\uplift_xmx_pipeline_benchmark.exe $runtime build/xmx-pipeline/batched 1920 1080 5 1 128 64 128
```

## 后续流程优化实验

同日后续实验复用输入纹理，上传在计时外；128 对帧在一个命令列表中连续执行，前 64 对预热，最后一对读回不计时，其余 63 对计时。每场景、每版本三次独立进程，交替顺序；读回先等待 fence。它与上述逐对创建/提交的早期实验负载不同，不能跨轮计算优化比例。

保留每 16 对帧采样诊断、将计时结束推迟到最后请求输出之后，以及只在 requestedIndex=1 复制 OutputReal。把有效区域压入更小历史纹理的方案已撤回：atlas 分配虽从 70 MiB 降为 63.875 MiB、测试图保持一致，但 6x 五轮中位数慢约 6.3%，只对单帧模型启用后 2x 三轮也从 0.698 ms 升到 0.974 ms。显存节省不属于保留实现。

最终连续负载的 GPU pair 毫秒数（中位数，括号为三轮范围）：

| 场景 | 修改前 | 修改后 |
| --- | --- | --- |
| full-2x | 1.003（0.771–1.049） | 0.730（0.684–1.068） |
| atlas-2x | 0.717（0.700–0.961） | 0.834（0.779–1.009） |
| full-6x | 2.665（2.485–2.712） | 2.702（2.485–2.714） |
| atlas-6x | 2.713（2.705–2.724） | 2.620（2.483–2.760） |

最后一对所有生成图逐字节一致；2x 完成 64/64 请求，6x 为 320/320，重复和 CUDA fallback 均为零。范围明显重叠且 atlas 2x 更慢，未证明普遍提速、画质改善、游戏 FPS 或端到端延迟改善。

构建曾因本地化 MSVC 头文件依赖漏跟踪而运行到旧捕获布局，该轮被排除。后续强制重编译消费者并核对 full/atlas 分配分别为 66977792 / 73400320 字节。共享头文件改动后的构建注意事项见 [贡献指南](../CONTRIBUTING.md#building-from-source)。

最终数据原存于本机 build/xmx-opt-final，紧凑候选为 build/xmx-compact-experiment.hpp，生成器基线为 build/xmx-opt-baseline.hpp；这些文件不随仓库分发。已完成的本机部署和备份路径不作为当前安装说明。资源升级兼容验证见 [构建输入](xmx-build-inputs.md)，来源与采用边界见 [移植决策](xmx-runtime.md#移植来源与维护决策)。
