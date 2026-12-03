# 文档

项目怎么启动、怎么升级、单双槽和防变砖，写在仓库根的 [README.md](../README.md)。

以前的 Markdown 在 [`loader/doc/`](../loader/doc/README.md)，没有单独的 `docs/` 目录。那些是排障记录，路径和细节以当时的代码为准；和根 README 不一致时，以代码和根 README 为准。

```markdown
| 文档 | 内容 |
|------|------|
| [01-startup-code-issues.md](../loader/doc/01-startup-code-issues.md) | 启动代码、链接脚本里修过的问题 |
| [02-pyocd-usage.md](../loader/doc/02-pyocd-usage.md) | pyOCD 烧录和在线调试 |
| [03-debug-process.md](../loader/doc/03-debug-process.md) | 烧录后没反应的排查过程 |
| [04-ymodem-app-upgrade.md](../loader/doc/04-ymodem-app-upgrade.md) | 早期 YMODEM 只刷 APP1 的修复记录 |
| [05-serialterm-dtr-reset.md](../loader/doc/05-serialterm-dtr-reset.md) | 串口工具关开会误复位 |
| [06-boot-architecture.md](../loader/doc/06-boot-architecture.md) | 搬运式启动的长文，文内部分路径仍写着旧的 `bootloader/` |
| [07-dts-partition-table.md](../loader/doc/07-dts-partition-table.md) | 设备树分区和烧 dtb |
| [tools/README.md](../tools/README.md) | xfer、pyOCD、编译数据库 |
```
