# XeMFG 构建输入

核对日期：2026-12-11。本文描述仓库获取和提取依赖的行为，不查询或声明上游当前版本。实际构建版本以 third_party/_deps/mfgunlocker/release-info.json 与构建目录 xmx-inputs/input-provenance.json 为准。

## 获取与校验

- tools/prepare_xemfg_inputs.py 不指定 --asi 时查询 GitHub 最新稳定版；build.cmd release 通过 fetch_deps.cmd 做相同检查。缓存中已有 DLL 也会查询，不再跳过更新。
- ZIP 校验同时对照 GitHub asset digest 和发布的 SHA256SUMS.txt，DLL 对照发布校验值。取得对应提交的源码文件，只解析字面量和接口声明，不运行上游 Python 或 DLL。
- manifest、shader 和 fatbin 的预期摘要来自本次发布源码；删除了本地锁定 v1.6.0 DLL 和旧 fatbin 摘要的获取逻辑。
- 比较本地与上游的参数布局、内核索引、17 层映射、常量掩码和派发几何；复核后也比较 Layer 字段顺序、Family 枚举、DispatchShapeOk/FillLaunch 函数体。未来发布若更改调用约定，会明确报错，要求适配 host；不会静默使用旧包，也不会跳过兼容验证。
- 每次使用缓存都复核 DLL 和源码摘要。网络失败会报错；显式离线模式才复用缓存，不宣称缓存一定最新。
- 依赖目录的 release-info.json 与构建目录的 xmx-inputs/input-provenance.json 记录实际版本、提交、来源和摘要。资源更新会显式触发相关 C++ 消费者重编译，避免本机中文 MSVC 包含信息导致 Ninja 漏更新。
- 游戏启动日志记录实际嵌入的 XeMFG payload 版本和 CUDA fatbin SHA-256；游戏运行过程中不查询或下载更新。

在线获取并提取：

```powershell
python tools/prepare_xemfg_inputs.py --output build/release/xmx-inputs
```

只更新依赖缓存：

```powershell
python tools/prepare_xemfg_inputs.py --fetch-only
```

离线构建已获取的版本：

```powershell
$env:NEXUS_XEMFG_OFFLINE = '1'
& .\build.cmd release
Remove-Item Env:NEXUS_XEMFG_OFFLINE
```

显式传入 --asi 路径时，在相邻 release-info.json 和 source/ 的见证下提取，不联网。普通构建使用此方式读取刚经过 fetch_deps.cmd 检查的缓存，避免一次构建重复下载。

离线开关只控制 XeMFG 发布包获取；NGX、Streamline、ReShade、ImGui、MinHook、XeSS 的固定依赖也必须已在缓存中。首次配置仍需要网络。

## 已核对资源（2026-12-07）

当日验证 MFG-Unlocker v1.7.3，源码提交 753953773d4925bece82f92f191d0747b9973105。DLL SHA-256 为 ae31d1d40ad47c017e7a61c94b40ee828475ebc544bf4a84711c70b7fa46db7c；fatbin SHA-256 为 2ffae52e7878ae7e374ff953b864204f079c3199dc904b2ce7ecf8b37ee130f7。提取的 54 个程序、清单、七个 shader 和 fatbin 与上一轮资源逐字节一致。此项是版本兼容证据，不是新内核、模型或画质升级。

当日 Python 获取校验、Release 构建、CUDA/native NR 回归及完整 2x/6x、全图/atlas 输出比较通过；计时有波动，未证明游戏 FPS 或延迟改善。测量方法和限制统一见 [离线实验](xmx-benchmark-20261207.md)。

获取逻辑修改后，从仓库根目录运行：

```bat
python -m unittest discover -s tools -p test_xemfg_inputs.py
```

实现入口为 tools/fetch_xemfg_release.py 和 tools/prepare_xemfg_inputs.py；源码契约变化应适配后再获取。历史验证记录不能替代后续发布的校验结果。
