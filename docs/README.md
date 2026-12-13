# 文档索引

维护日期：2026-12-13。当前行为按本地源码核对；带日期的实验只描述当时版本、硬件和输入。历史日志、图像和比较快照不随仓库分发，旧测量不代表当前游戏 FPS 或延迟。

## 使用与开发

- [安装和使用](../README.md)：运行要求、面板热键、自动蒙版和故障排查。
- [贡献指南](../CONTRIBUTING.md)：翻译、构建依赖、面板预览和基本检查。
- [部署功能与配置](deploy-feature-port.md)：模型编号、配置兼容规则、NVFP4 / FP8 维护和回归目标总表。
- [FG Off 与 UI 校正](fg-off-ui-correction.md)：持久化值、HUD 路由、合成、资源寿命和 GPU 诊断。
- [原生 NR 模式与验证](native-nr-replacement-testing.md)：Parameters / After / Replace、严格输入策略、Streamline ABI 及验证命令。
- [XMX 运行说明](xmx-runtime.md)：运行库要求、DLSS-G 参数、输入尺寸、CUDA/DXIL 路径、移植决策及验证入口。
- [Smooth Motion](../README.md#smooth-motion) 介绍 DRS 启动配置、实时开关和旧版 Vulkan Layer 的卸载方式。
- [XeMFG 构建输入](xmx-build-inputs.md)：获取、校验、离线缓存和构建来源记录。

## 维护决策与实验

- [XeFG 离线实验](xmx-benchmark-20261207.md)：2026-12-07 的图像比较、流程优化实验、复测方法与限制。

第三方归属与许可文本见 [第三方通知](../THIRD_PARTY_NOTICES.md) 和 [LICENSES](../LICENSES)。
