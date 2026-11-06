<!-- DOCSYNC_DOC
type=reference
status=living
as_of=2026-10-18
-->

# Kernel config 快照目录

本目录保存从目标设备导出的运行态内核配置快照。当前 `kernel.config` 的文件头标识为 `Linux/arm 4.4.143 Kernel Configuration`，包含 `CONFIG_ARCH_ROCKCHIP=y`、`CONFIG_CPU_RK3288=y`、`CONFIG_IKCONFIG=y` 与 `CONFIG_IKCONFIG_PROC=y`。

`../defconfig/rk3288_defconfig` 是从该快照提取的 44 项文档审计子集，当前逐项匹配；它不是厂商 BSP 源码中的原始 defconfig。运行态配置也不能单独证明设备型号、Android 构建、驱动补丁来源或硬件功能已验收。

## 当前快照校验值

```text
SHA256(kernel.config)                    = ece871a9d6ef78936efa89259419256d98d83b011a25171046a621cf26e33dd6
SHA256(../defconfig/rk3288_defconfig)    = bd2409f323f39d09af4ed37f75259d1a3b3e34ab19312546fee9b98828f4121f
```

> ⚠️ 2026-11-06 订正：此前登记的值（`0299DE19…` / `D6213B09…`）是按 **CRLF 行尾**算出的，
> 与仓库的 LF 字节不符（`.gitattributes`：`* text=auto eol=lf`）。Windows 上若本地行尾被改成 CRLF，
> 会复现旧值；完整性核对请以 LF 检出为准，或直接对 `git cat-file blob HEAD:<路径>` 计算。

## 重新导出

设备允许 root 且提供 `/proc/config.gz` 时：

```bash
adb root
adb shell ls -l /proc/config.gz
adb shell "zcat /proc/config.gz > /data/local/tmp/kernel.config || gzip -d -c /proc/config.gz > /data/local/tmp/kernel.config"
adb pull /data/local/tmp/kernel.config docs/bsp/kernel-config/kernel.config
```

导出后必须确认文件头、`CONFIG_CPU_RK3288=y` 和关键配置项，重新生成审计子集并核对每项值，再同步更新本文件与 [BSP证据登记](../BSP_EVIDENCE_STATUS.md) 中的 SHA-256。采集记录应脱敏，不保存设备序列号、账号或内部地址；若 `/proc/config.gz` 不存在，应从对应厂商 BSP 构建产物获取 `.config`，并明确标注来源而不是伪装成运行态快照。
