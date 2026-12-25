# UniXNU liuqin macOS 开机诊断

基线：fengyuany857-beep/UniXNU-liuqin-ipados27，15b05191130b007b095031b674ac14d412505577。未推送、未执行设备刷写。

## 安装与报告

在 macOS 上以 root 执行 `sudo bash diagnostics/install.sh /`，然后执行
`sudo launchctl bootstrap system /Library/LaunchDaemons/org.unixnu.boot-diag.plist`。
RunAtLoad 在每次启动加载时运行一次；没有 KeepAlive，不会因探针失败无限重启。
卸载：`sudo launchctl bootout system/org.unixnu.boot-diag`，再删除安装的两个文件。

报告目录 `/private/var/log/unixnu-diag/<UTC>-<PID>/`，含 metadata.txt、status.tsv 和各子系统文本。
status.tsv 是结构化索引，列为 section、exit、timeout、truncated、file。
每个探针最多 1 MiB，10–45 秒超时；不支持的工具、权限错误保留输出及退出码。
完成时原子重命名目录；中断运行留下隐藏的 .partial 目录。保留最近十份完整报告，partial 不自动清理。
显示、触控、Wi-Fi、蓝牙、音频、电池、USB、GPU/Metal、网络接口和路由、内核日志及 panic 均有独立采集项。
system_profiler 的 Metal 字段仅代表系统声明的能力，不是实际渲染测试；ioreg 枚举不证明触控正常。
panic 索引覆盖最近七天的 panic/ips，内容仅取 panic 文件尾部；IPS 列表也可能包含普通崩溃。
启动期间服务可能尚未就绪；可在系统稳定后手动 `sudo bash /Library/UnixNU/Diagnostics/boot-diag.sh` 补采。

## Data seed 预置研究

本仓库 codemagic.yaml 的 macOS Prepare Data seed 步骤调用外部核心仓库
`scripts/make-macos-data-seed.py`，且优先复用 `$HOME/cm-cache/liuqin-macos-data.dbr`。
该核心脚本不在当前仓库，不能声称已验证其参数、内部挂载变量或 payload 自动合并接口。
本地 scripts/build-liuqin-data-seed.py 是 iPadOS 路径，调用 make-data-seed.py，不能替代 macOS 流程。

推荐接入点：核心 make-macos-data-seed 流程创建并挂载 APFS Data 后、卸载和 DBR 打包前，执行
`sudo bash /path/to/device/diagnostics/install.sh "$DATA_MOUNT"`。
这里 DATA_MOUNT 必须是真正的 Data 卷根目录，不能是只读 OS 卷，也不能是 DBR 文件路径。
最终路径应为 Data:/Library/LaunchDaemons/... 和 Data:/Library/UnixNU/Diagnostics/...；
macOS firmlink 将其呈现为运行系统的 /Library。无需修改密封 System 卷。
必须在打包之后重新生成大小/hash 元数据；不得用新建 Data UUID 静默替换已绑定内核的 UUID。
缓存命中会绕过构建：需对同一 UUID 的 seed 解包、挂载、安装后重新打包并更新缓存，或显式重建并重新绑定。
当前补丁提供安装器，而不猜测外部核心脚本的 API 或自动修改 CI。

payload 方式：创建空 staging 目录，以 root 对它执行 install.sh，再由核心 payload 安装机制将其内容
按相对路径合并到 Data 根目录，保留 root:wheel、目录 0755、脚本 0755 和 plist 0644。
本仓库未发现可验证的通用 Data payload 合并入口，因此仅复制文件到构建产物不代表已安装。
不得把 Data 的 LaunchDaemon 与内核 /private/var/ngpu/daemons 的 System overlay 混为一谈。

## 外部读回与验证边界

运行中的设备：通过已经可用的 SSH/SFTP 以授权 root 身份读回上述目录；本补丁不开放网络服务。
离线：正常关机后通过已有存储导出机制，将实际启动使用的 APFS Data 卷只读挂载，读取
`<Data挂载点>/private/var/log/unixnu-diag/`。FileVault 卷需先合法解锁。
报告包含网络标识、硬件信息及日志，默认 root-only；不要公开上传原始报告。
DBR seed 是启动输入，不保证运行时修改会回写：若 Data 仅驻留内存，重新读取原始 seed 得不到报告。
这种配置必须在关机前通过已存在的网络/存储通道导出。当前 package/BootDiagExport.c 是 stub，不能视为已实现的报告导出通道。

验证：在 Linux 执行 bash 语法检查、plistlib 解析、补丁可应用性检查；未在 macOS 或真机启动验证。
实际验收需检查 launchctl print system/org.unixnu.boot-diag，重启后新报告时间戳、status.tsv 和外部读回字节数。
