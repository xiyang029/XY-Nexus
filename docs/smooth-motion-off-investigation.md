# DX11 / DX12 / Vulkan Smooth Motion 中途关闭后的帧率损失

日期：2026-12-13。硬件：RTX 5070 Ti，驱动 621.47。

## 结论与证据边界

本机对照已证明：旧 Off 只阻止插帧，NvPresent 仍会在每次拷贝提交后，先让 CPU 等待 GPU fence 完成，再调用下游 Present。该等待阻断 CPU 为下一帧工作的机会，造成额外帧时。DX11/DX12 可以保留原有 GPU 顺序并移除精确调用点的 CPU 等待；Vulkan 必须额外补齐原生跨队列 GPU 依赖，否则第 3 帧附近卡死。

最新成对复测：DX11 启动前 Off 62.64 FPS、中途 Off 58.82 FPS，仍损失 6.10%；DX12 为 58.88 / 58.15 FPS，损失 1.24%；Vulkan 为 61.83 / 57.43 FPS，损失 7.11%。三种 API 的原 CPU copy wait 修正已生效，但保留初始化环境的中途 Off 仍不能等同启动前 Off。以下早期实验属于定位记录，当前性能差距以末尾“清理后成对复测”为准。

后续隔离实验（见末尾“剩余开销的优化实验”）没有筛出可部署的新优化：Vulkan 缩小等待范围和改用渲染队列均无稳定收益；DX11 不安全地绕过源图像互斥同步只回收约 0.67 FPS；三种 API 清零 FGX 内部开关或跳过其 update 也没有明显改善。现有部署文件保持不变，不能将这些实验称为修复。

游戏原场景尚未重测，因此不能宣称游戏中的 58→50 FPS 已经实测恢复。原日志没有同场景的启动前 Off 基线，也没有覆盖这段 NvPresent 外层等待。下面是已完成的本机因果定位与修正结果。

## 同负载结果

所有性能进程串行运行。DX12、2560×1440、3 个 frame allocator；每帧 2 ms CPU 工作和 65536 个线程各 700000 次迭代的固定 compute 工作。测试持续 20 秒，Off/On/Off/On 各 5 秒。排除每阶段第一个约 1 秒窗口，后续窗口取平均。

| 状态（第 3 阶段，同一负载） | FPS | 整帧耗时 |
| --- | ---: | ---: |
| 不调用 NVP_Init_D3D 的基线 | 58.72 | 17.031 ms |
| 旧实现，开启后关闭 | 51.30 | 19.495 ms |
| 修正后，开启后关闭 | 58.86 | 16.988 ms |

旧实现在此负载中损失约 2.46 ms；修正收回约 2.51 ms。用户报告的 58→50 对应约 2.76 ms。两者量级一致，但本机 fixture 不能替代游戏原场景验证。

另一组负载（3 ms CPU / 600000 次 GPU 迭代）结果为：基线 67.18 FPS，旧 Off 54.55 FPS，修正 Off 66.96 FPS。差值随 CPU 工作量变化，符合 CPU/GPU 重叠被阻断的表现。

原始文件：

- build/fixture-baseline-700000.txt
- build/fixture-before-700000.txt
- build/fixture-final-fixed-700000.txt
- build/sm-comparison.json，由 python build/summarize_sm.py 生成
- 旧实现定位计时：build/probe-callers-current-cpu3000.txt
- 精确调用点绕过实验：build/probe-skip-output-cpu3000.txt

## 确认的调用链

本报告所有 RVA 只适用于已校验的 NvPresent64.dll：

SHA256 0bda80be76070a9d22d6bdcf6daffaa6916e64a0b8bfef29da74fcf30f3fc7e4，大小 7962856 字节。

1. +0x11DE0 调用 feature update，然后判断 Enabled。Off 的 EnabledHook 让插帧数保持 1，但不退出整个呈现流程。
2. +0x340E0 的单帧分支同步执行 +0x32B90。
3. +0x47AE0 在 direct queue 上录制、提交 CopyResource，并对 copy fence 发 Signal。
4. +0x32CF2 调用返回对象的 vtable slot 5，目标 +0x41890，返回地址 +0x32CF5。
5. +0x41890 调用 fence SetEventOnCompletion（vtable +0x48），再经 +0x21090 等事件。
6. 等待返回后才调用 +0x4A840，进入下游 Present。

实测旧 Off 的 +0x32CF5 调用者等待约 15 ms/帧（600000 迭代负载），拷贝命令录制约 0.04–0.06 ms，下游 Present 约 0.2–0.3 ms。15 ms 中大部分是原本就存在的 GPU 工作，不能把它全部当作新增成本；实际损失由完整帧时间对照确定。

仅绕过 source 资源复用等待 +0x47B60 没有恢复性能。仅绕过 +0x32CF2 后的 copy fence CPU 等待则恢复性能。清零 FGX 内部 enabled/setting 的独立实验也没有取消该等待。因此修复不通过修改启动配置或 FGX setting 实现。

反汇编证据：build/sm-pacer-loop.asm、build/sm-resource-impl.asm、build/sm-event-wait.asm、build/sm-copy-end.asm。

## 实现范围

src/smooth_motion/runtime.cpp 使用三种 API 的 fence hook 和公共呈现循环 hook，以线程局部作用域定位指定调用点。只有满足全部条件才跳过该 CPU 等待：

- 已验证的 621.47 DLL，且目标调用点字节匹配。
- 当前 wrapper 由本适配器控制，模式为 Off。
- 同步呈现路径，且本次输出数量为 1。
- DX12 队列、DX11 immediate context 或 Vulkan 呈现队列与当前 wrapper 一致。
- 等待调用的返回地址精确等于 +0x32CF5。
- Vulkan 还要校验原生输出图像、binary semaphore 和 source timeline 接口，并成功提交渲染队列的 GPU 等待。失败时保留原 CPU 等待。

保留拷贝、资源 barrier、GPU queue wait/signal、allocator/资源复用等待。On、Driver、异步工作线程、其他等待调用者均不走 bypass。无需卸载驱动 DLL，也不修改磁盘上的驱动文件。

定位期间临时记录了外层循环、NvPresent CPU fence wait 和 Off copy wait bypass。修正版本机日志中 Off 两段分别记录 292 和 294 次 bypass，On 两段为 0。正式版本已移除这组计时 Hook 和 TRACE 采样。

## 验证

- release addon、DX12 fixture、DX11 fixture 和 runtime regression 构建通过。
- runtime regression 覆盖未受控 wrapper、On/Driver、异步路径、多个输出、错误队列、越界/异常 frame 表、作用域恢复和资源复用等待保留。
- DX12 Off/On/Off/On 输出数量通过，详见 build/fixture-fixed-680000.txt。
- DX12 独立画面读回：Off 稳态约 30 个不同画面/秒，On 约 60 个不同画面/秒，重开正常。详见 build/fixture-dx12-readback-after.txt。读回会强制同步，因此只用于内容正确性检查，不用于性能结论。
- DX11 画面读回和重开通过，详见 build/fixture-dx11-after.txt。
- git diff --check 通过。

持续 GPU 负载和两次开关检查已通过。复杂游戏场景、交换链重建、游戏内 Reflex 和其他插件组合仍需原场景验证。

## 游戏旧日志

原始副本：build/sm-game-20261213-0944.log。

09:45:11.995 关闭 SM；09:45:24.019 面板记录约 50.6 FPS / 19.75 ms。Off 的 Apply 平均约 0.004–0.005 ms；NR queue wait 和 NR CPU fence wait 均为 0。旧的 downstream Present 计时位于 NvPresent 包装层下方，不能排除本次定位到的外层等待。

## 复现命令

在仓库根目录初始化 VS x64 环境后构建并运行回归测试。使用 `--baseline` 时关闭对应测试程序的驱动 Smooth Motion，其他测试需先在驱动配置中开启，再启动程序。

    cmake --build --preset release --target uplift_addon uplift_smooth_motion_dx12 uplift_smooth_motion_dx11 uplift_smooth_motion_runtime_regression
    build/release/uplift_smooth_motion_runtime_regression.exe
    build/release/uplift_smooth_motion_dx12.exe --uncapped --1440p --pipeline=3 --cpu=2000 --work=700000 --baseline
    build/release/uplift_smooth_motion_dx12.exe --uncapped --1440p --pipeline=3 --cpu=2000 --work=700000
    build/release/uplift_smooth_motion_dx12.exe --readback --pipeline=3

旧版本对照使用 build/make_sm_before.py 仅移除本次新增的同步 hook，其他适配器逻辑保持一致；build/build_sm_before.cmd 单独链接为 build/sm_probe_before.exe。

## 跨 API 复测与 Vulkan 原生接口

此前的测试版本通过自定义 Vulkan Layer 手动初始化 NvPresent。正式实现已改为写入游戏的 DRS 配置，由 NVIDIA 驱动在启动时原生加载。下文中的 Layer 测试和文件哈希仅对应当时的实验版本。

DX11 使用原生 fence wait +0x40230，在公共调用点 +0x32CF5 保留 immediate context 提交顺序并取消 CPU 等待。wrapper +0x1620 指向 context 对象，其 +0xC8 才是 native immediate context，不能把 +0x1620 本身当作队列。

Vulkan 的原生调用链：

1. +0x56020 在 copy/present queue 提交拷贝，同时 signal copy timeline 和 per-image binary semaphore。
2. +0x32CD9 调用 source fence slot 1，向同一 copy/present queue 提交 source timeline value 2。
3. +0x596C0 是 host `vkWaitSemaphores`。旧实现依靠这次 CPU 等待，间接阻止 render queue 的下一次 source signal 越过 copy queue。
4. +0x56F40 的原生 `vkQueuePresentKHR` 已经等待步骤 1 的 binary semaphore。额外创建 binary 桥接并无必要，候选桥接已撤销。
5. 新实现调用 source timeline 的 slot 2（+0x59960），在 wrapper +0x1FD8 的 render queue 上提交 current source value 的 GPU 等待，再跳过步骤 3。`false` 表示当前值，`true` 会等待未来值。

卡死证据在 build/cross-vk-submit-all.txt：直接跳过 host wait 时，render queue 的 source signal 3 没有等待 copy queue 的 signal 2，第 3 帧 acquire fence 返回 VK_TIMEOUT。修正后的 build/cross-vk-native-release-light.txt 中，signal 2 与 signal 3 之间明确出现 render queue wait 2，25 秒 Off/On/Off/On/Driver 全部完成。等待 copy timeline 本身不够，因为它先于 source signal 2；必须等 source completion。

## 早期跨 API 性能结果（历史记录）

每帧固定 CPU 2 ms、65536 线程各 700000 次 sin 迭代。DX11/Vulkan 窗口为 960×640 附近；DX12 为 2560×1440。各 API 内对照负载一致，不能跨 API 直接比较绝对 FPS。各阶段 5 秒，取 stage 2，排除其首个混合窗口，平均其余 4 个窗口。

| API | 未初始化基线 | 旧中途 Off | 修正后中途 Off | 修正后距基线 |
| --- | ---: | ---: | ---: | ---: |
| DX11 | 59.42 FPS | 51.60 FPS | 58.63 FPS | 约 0.23 ms |
| DX12 | 58.72 FPS | 51.30 FPS | 58.42 FPS（本轮回归） | 约 0.09 ms |
| Vulkan | 61.71 FPS | 51.11 FPS | 57.20 FPS | 约 1.27 ms |

Vulkan 另测 acquire semaphore 与 GPU 时间戳路径：剩余差距未随 CPU 工作量扩大，不能归因于同一个 host copy wait；时间戳组会改变测量负载，不与上表混算。原始结果见 build/cross-*.txt，build/summarize_sm_cross.py 生成 build/sm-cross-comparison.json。

## 画面与同步验证边界

- DX11 独立读回：两次 Off 稳态约 30 个不同画面/秒，两次 On 约 60，重开通过（build/cross-dx11-readback-final.txt）。
- DX12 独立读回及重开通过（build/cross-dx12-readback-final.txt）；重负载回归 Off 58.42 FPS。
- Vulkan 新版本多次完成 25 秒切换；CPU fence acquire、GPU semaphore acquire、交换链替换均完成。Off 约 30 native outputs/秒，On/Driver 约 60。
- Vulkan 桌面可见渲染区域在首次 Off 的 2.0/2.2/2.4/2.6 秒、中途 Off 的 12.0/12.2/12.4/12.6 秒连续变化。避开被其他窗口遮挡区域后，每对图像在 180×240 区域内有 27840–32640 个像素变化（build/cross-vk-motion.json，PNG/GIF 同目录）。窗口级 PrintWindow 捕获会返回缓存 Vulkan 表面，不能用其不变判定 GPU 卡死；本次采用桌面渲染区域采样。
- regression 覆盖 DX11 context、Vulkan queue/source/binary semaphore、当前值等待、原生等待失败回退、TLS 恢复，以及既有 DX12/On/Driver 隔离。
- 开启 Khronos 同步验证层时，新旧版本均能跑完模式切换，但退出码均为 10：都存在相同类别的私有 VkImage/布局、LatencySleep 与呈现线程、析构中 semaphore in-use 报告。详细对照为 build/cross-vk-before-validation.txt 与 cross-vk-native-validation.txt。不能宣称验证层全通过，也不能把所有报告直接归因于本次 patch；需要能正确跟踪驱动私有扩展的验证环境进一步判断。未启用验证层的正常测试明确记录 validation disabled。

## 清理后成对复测

本轮使用 release 产物，性能测试不加 --timing、不加读回。每 API 内的参数相同：CPU 2000 us、work 700000；DX12 为 1440p / pipeline 3，Vulkan 为 pipeline 3，DX11 为原生 immediate context。各 API 的渲染实现和尺寸不同，表中只比较各自的两种关闭方式。

每 API 两组配对，次序为 baseline → Off → Off → baseline；每个进程 20 秒（Vulkan 25 秒），取 stage 2，剔除第一个切换混合窗口，平均余下 4 个窗口。每种状态共 8 个窗口。baseline 完全不初始化 NvPresent，D3D/Vulkan 均检查 NvPresent 没有被加载；中途 Off 取先经过 On 后的第二段 Off。所有 GPU 进程串行。

| API | 启动前关闭 | 开启后中途关闭 | 中途关闭少多少 | 额外平均帧时 |
| --- | ---: | ---: | ---: | ---: |
| DX11 | 62.64 FPS | 58.82 FPS | 3.82 FPS / 6.10% | 1.037 ms |
| DX12 | 58.88 FPS | 58.15 FPS | 0.73 FPS / 1.24% | 0.216 ms |
| Vulkan | 61.83 FPS | 57.43 FPS | 4.40 FPS / 7.11% | 1.226 ms |

Vulkan 初始第一组基线出现 37.96–62.47 FPS 的大幅波动，因此完整保留并排除最初两组 Vulkan 配对（run 1/2），改用重新串行运行的 run 3/4；未只挑选单个高 FPS 窗口。DX11 两次 baseline 为 62.73/62.56、Off 为 59.08/58.57；DX12 为 58.93/58.84 和 58.41/57.89；Vulkan 为 61.73/61.93 和 57.22/57.64。

早期 DX11 59.42 FPS 基线没有在本轮无计时配对中重现，不能再引用早期约 0.8 FPS 差距作为当前结论。DX11/Vulkan 剩余差距尚未分解到具体包装、拷贝或调度操作，不能宣称已经完全修好。

原始结果为 build/cleanup-{dx11,dx12}-{baseline,off}-{1,2}.txt，以及 build/cleanup-vulkan-{baseline,off}-{3,4}.txt。build/run_sm_cleanup_comparison.py、repeat_sm_vulkan_comparison.py 负责串行运行；summarize_sm_cleanup.py 生成 sm-cleanup-comparison.json，保留每个有效窗口及完整命令行。

本轮清理仅限本任务代码：

- 公共呈现 hook 直接返回已校验的 API，删除对同一个 Off wrapper 的第二次加锁查表；三个 TLS 状态合为一个作用域状态，保留嵌套恢复。
- 合并重复的 Off 模式判定；Vulkan fixture 合并两轮重复参数遍历。
- 删除 Vulkan fixture 从未使用的 rendered fence、每帧被覆盖的独立 command buffer，以及非 GPU 计时模式下的属性读取；GPU acquire 不再创建无用的 CPU acquire fence。
- 删除无计时模式下无效的空 diagnostics sink 分支；baseline 不再执行无效的双倍输出判定。DX11 不读回时不再创建读回 CSV；DX12 baseline 结束时不再调用无作用的 Off Apply。
- 未删除驱动版本、接口、调用点、队列、图像及 semaphore 校验，也保留原生队列等待失败后的 CPU 等待回退。

清理后验证：release addon/layer/三种 fixture 和 runtime regression 构建成功，/W4 无新增编译警告，git diff --check 通过。真实 runtime 回归覆盖三种 API 的隔离、Vulkan current source 等待、失败回退及嵌套 TLS 恢复。DX11/DX12 独立读回均通过 Off/On/Off/On，不同画面约 30/60/30/60 个每秒。独立计时日志中 Off 有 bypass，On 为 0。Vulkan CPU acquire、GPU acquire、swapchain replacement 和 Driver 模式均通过。

Vulkan 可见区域在首次 Off 与中途 Off 各采 4 张，连续帧变化 25200–31920 像素 / 43200 像素，确认当前窗口持续运动。证据为 build/cleanup-vulkan-motion.json、PNG/GIF。此次正常测试未启用验证层；前述 Khronos 私有接口/同步验证报告仍未解决，不能称验证层全通过。

## 部署记录

部署到 F:/Optiscaler 的当前文件为清理后的 release 产物：

- gitc-uplift.addon64：faf096e2fed0f1404759775707531b9a7e77a8f2cb10bec31842374f6b4d72fe
- gitc-smooth-motion-vulkan.dll：6d96488f2cfd2e2aa7ff646f7dee90ee4f60b4d4d0477b1690c7cd1ac17ab6d1

更早一轮（含 Vulkan Layer 实验版）部署的是 addon e82780f7330efe76016d6559361397a04d716fb0b4bda6ecdaa762a71852b3da、layer c40c732c1b063904e4309ab879036bc2964b2ab40ca34f97de93075f4e8ae512。两轮均已逐文件校验安装后 SHA256 与 release 产物一致。原文件备份与结果分别在 build/sm-cross-api-20261213 和 build/sm-off-cleanup-20261213；各自 before 子目录保存替换前的文件，manifest.json 记录新旧哈希、部署路径与已知限制。所有 fixture 已正常退出，没有留下挂住的测试进程。原有配置不需要更改。

## 剩余开销的优化实验（2026-12-13，未部署）

所有候选在 build/sm-opt-20261213 的独立 runtime 源文件中生成，没有修改生产 runtime.cpp。GPU 测试串行运行；性能实验无 readback、无 timing，使用原 CPU/GPU 负载。每种成对实验按 current/candidate/candidate/current 顺序运行，仍取第 3 阶段 Off，排除第一个混合窗口。此处 current 与 candidate 是本轮同期比较，不能混用上轮基线算改善率。

| 归因实验 | 同期 current | candidate | 差值 | 判定 |
| --- | ---: | ---: | ---: | --- |
| Vulkan：额外 timeline wait 从 TOP_OF_PIPE 改为 BOTTOM_OF_PIPE | 56.962 | 57.019 | +0.058 FPS | 无稳定收益，且尚未证明缩小范围后同步完整 |
| Vulkan：受控 Off 的 copy/present 改用 render queue，去掉新增回程 wait | 57.180 | 57.123 | -0.057 FPS | 无稳定收益；队列族与私有驱动状态也未充分验证 |
| DX11：只在受控 Off 的 copy 调用点让源图像 keyed mutex lookup 返回空 | 58.610 | 59.275 | +0.666 FPS | 约回收 0.192 ms；破坏跨设备同步，禁止部署 |

Vulkan 两种候选都完成 Off/On/Off/On/Driver 与交换链替换，正常退出；通过计数检查不代表验证层干净，也不构成候选同步正确性的证明。DX11 候选完成计数检查，但没有将绕过互斥后的图像读回或跨设备同步验证为正确。原始配对日志、每秒 GPU 频率、汇总见 ab.json、same-queue.json、summary.json。

额外归因结果：

- 现有日志中，初始化后尚未开启过的首段 Off 已有近似损失：DX11 58.571、中途 Off 59.078；DX12 58.401 / 58.412；Vulkan 57.152 / 57.219。并非只有先开启才积累此成本。
- DX11 实际读取确认 wrapper +0x1618 与 +0x1620 对应两个不同设备和 immediate context。+0x477A0 的源图像 keyed mutex AcquireSync/ReleaseSync 在独立计时中平均约 0.0135 / 0.0057 ms。接口调用的 CPU 时间很小；不安全绕过获得的约 0.192 ms 也远少于原剩余 1.037 ms。不能把全部损失归因到此锁。
- 将 FGX feature +0x68 在 Off 时置零并于重开恢复，三种 API 的中途 Off 分别为 58.597 / 57.865 / 56.706 FPS，未见改善。进一步在受控 Off 跳过 feature update，分别为 57.940 / 58.036 / 56.533 FPS，也未见改善。这些是单次排查，不作精确收益估计。internal.json、skip-update.json 保留结果。
- Vulkan 独立 GPU timestamp 实验：基线第 3 阶段约 15.898 ms，current Off 16.925 ms；基线有明显波动，且使用 GPU acquire、timestamp，不能当作原表的替代结果。它提示剩余成本可能涉及 GPU 执行/调度，尚不足以区分算力竞争、跨队列调度和图像路径。原始日志和 diagnostics.json 保留波动窗口。
- DX12 current 独立计时确认 Off bypass 仍生效；资源/allocator 复用等待保留。其等待包含原有 GPU 工作，不能将累计等待时间直接当成可回收损失。一次 baseline + --timing 因没有 native timing hook 而退出 10（timing_windows=0），属于无效诊断，不纳入性能对照；不解释为产品故障。
- 隔离目录的 Vulkan 首次运行因 loader 选择已有同名 layer 而未取得 wrapper，退出 11；后续候选在原 release 路径按进程串行临时替换并在 finally 中恢复，测试正常。一次 DX11 字段探针直接解引用失败，退出 0xC0000005；已改为 ReadProcessMemory 后重跑确认两设备。以上失败均不作为有效性能样本。

后续应优先调查：DX11 在渲染设备侧完成真实 backbuffer 拷贝，减少跨设备共享路径；Vulkan 减少虚拟/真实交换链图像往返与额外提交，并用队列执行跟踪分解成本。两者都涉及已创建资源的所有权与重新开启状态，不能只改 Present 返回或删除 wait。DX12 仅剩约 0.216 ms，应先用同条件重复采样和 GPU 队列执行跟踪确认可归因成本，再决定是否修改资源路径。

已重新运行 runtime regression，通过；diff --check 通过。所有测试进程已退出。release Vulkan fixture/layer 已恢复控制版本，F:/Optiscaler 两个文件哈希与上节一致，生产 runtime 源文件与清理部署快照相同。本轮没有新增已验证、可部署的优化。
