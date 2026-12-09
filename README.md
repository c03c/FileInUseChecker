# FileInUseChecker（文件占用检查器）

一个轻量级的 Windows 单文件工具：查询指定文件或文件夹被哪些进程占用，并可选择一键结束这些进程。基于 Windows **Restart Manager** API 实现，无需安装、无第三方运行时依赖。

## 功能

| 能力 | 说明 |
| --- | --- |
| 占用检测 | 通过 Restart Manager 列出占用目标文件的进程 |
| 进程信息 | 显示进程名称、进程 ID（PID）和完整路径，支持中文与带空格的路径 |
| 文件夹支持 | 递归扫描文件夹内所有文件，按 PID 去重汇总 |
| 结束进程 | 结果使用「是 / 否」确认框，选「是」即强制结束列表中全部进程 |
| 结束后的复查 | 自动重新检测，提示目标文件是否已释放 |
| 调用方式 | 拖放到 exe 图标、右键菜单、命令行传参 |

> **结束进程不做任何过滤**：列表中的系统关键进程（如 `csrss.exe`、`lsass.exe`）与程序自身同样会被终止。确认框默认焦点在「否」，但误操作仍可能造成数据丢失或系统服务异常，请确认进程列表后再选择「是」。

## 使用方法

1. **拖放**：把文件或文件夹直接拖到 `FileInUseChecker.exe` 图标上。
2. **右键菜单**：导入 `导入右键菜单.reg` 后，在文件、文件夹或文件夹空白处右键选择「查看文件占用」。
3. **命令行**：`FileInUseChecker.exe "C:\path\to\file"`。

程序为 Windows GUI 子系统程序，通过弹窗输出结果：

- 检测到占用：列出所有进程，并询问「是否结束这些进程？」。选「是」后显示成功 / 失败数量与失败原因，并给出复查结论；选「否」则直接退出。
- 未检测到占用：提示「没有进程正在使用此文件」。
- 路径无效或 Restart Manager 调用失败：显示具体原因和错误码，不再笼统误报为"没有进程"。

无参数启动时会给出使用提示。拖放对象必须是**文件或文件夹本体**：快捷方式（`.lnk`）或从任务栏拖动的窗口不会传入有效路径，此时程序会提示「找不到指定路径」。

## 编译

环境：MinGW-w64（x86_64），生成 64 位 Windows GUI 程序。

```bash
g++ FileInUseChecker.cpp -o FileInUseChecker.exe \
    -mwindows -static -static-libgcc -static-libstdc++ \
    -lrstrtmgr -lpsapi
```

| 选项 | 作用 |
| --- | --- |
| `-mwindows` | 生成 Windows GUI 子系统程序，不显示控制台窗口 |
| `-static -static-libgcc -static-libstdc++` | 静态链接 C/C++ 运行时，**不可省略** |
| `-lrstrtmgr` | 链接 Restart Manager（`RstrtMgr.dll`） |
| `-lpsapi` | 链接进程状态 API |

**为什么必须静态链接**：拖放时程序由资源管理器启动，若 `libstdc++-6.dll`、`libgcc_s_seh-1.dll` 不在系统 PATH 或 exe 同目录，进程会以 `0xC0000135 (STATUS_DLL_NOT_FOUND)` 直接启动失败，表现为"拖放没反应"；而在配置了 MinGW 路径的终端中却能正常运行。静态链接后，exe 只依赖系统自带的 KERNEL32 / USER32 / ADVAPI32 / SHELL32 / RstrtMgr / UCRT。

### 可选：自动请求管理员权限

读取受保护进程的完整路径通常需要管理员权限。仓库提供 `admin.manifest`（`requireAdministrator`），新建 `admin.rc`，内容为：

```
1 24 "admin.manifest"
```

然后执行：

```bash
windres admin.rc -O coff -o admin.res
g++ FileInUseChecker.cpp admin.res -o FileInUseChecker.exe \
    -mwindows -static -static-libgcc -static-libstdc++ -lrstrtmgr -lpsapi
```

嵌入清单后每次启动都会触发 UAC 提示。默认构建**不嵌入**该清单；需要时右键选择「以管理员身份运行」即可。

## 安装与右键菜单

1. 将 `FileInUseChecker.exe` 放到固定目录。
2. `导入右键菜单.reg` 中的 exe 路径硬编码为 `C:\Program Files\FileInUseChecker\FileInUseChecker.exe`。若安装目录不同，需先修改文件中的路径再双击导入。
3. 该注册表文件为 UTF-16LE 编码，修改时请保持编码，不要另存为 UTF-8。

卸载时删除程序目录，并移除以下注册表项：

```
HKEY_CLASSES_ROOT\*\shell\FileInUseCheck
HKEY_CLASSES_ROOT\Directory\shell\FileInUseCheck
HKEY_CLASSES_ROOT\Directory\Background\shell\FileInUseCheck
```

## 实现说明

- 占用检测使用 `RmStartSession` → `RmRegisterResources` → `RmGetList`；当返回 `ERROR_MORE_DATA` 时按所需数量扩容后重试。
- 进程路径优先通过 `QueryFullProcessImageNameW`（`PROCESS_QUERY_LIMITED_INFORMATION`）获取 DOS 路径；失败时回退 `GetProcessImageFileNameW`，并把 NT 设备路径（如 `\Device\HarddiskVolume3\...`）转换为盘符路径。
- 命令行由 `CommandLineToArgvW` 解析，自动处理引号与空格；`GetFullPathNameW` 负责路径规范化。
- 结束进程使用 `OpenProcess(PROCESS_TERMINATE)` + `TerminateProcess`，逐个汇总结果，失败时附带 `GetLastError()` 错误码。
- 全程使用 Unicode 宽字符 API，完整支持中文路径。

## 注意事项

1. 结束进程不可逆且无过滤，请确认进程列表后再点「是」；被结束程序中的未保存数据会丢失。
2. 部分系统进程或其他用户进程的路径读取需要管理员权限，权限不足时程序会给出明确提示。
3. 检测文件夹时会递归遍历其下所有文件并逐个建立 Restart Manager 会话，包含大量文件的目录耗时较长。
4. 仓库附带的 exe 为 x86-64 构建，不能运行在 32 位 Windows 上。
5. 系统要求：Windows 7 及以上（Restart Manager 自 Vista / Windows 7 起提供）。

## 仓库文件

| 文件 | 说明 |
| --- | --- |
| `FileInUseChecker.cpp` | 全部源码，单文件实现 |
| `FileInUseChecker.exe` | 已编译的 x86-64 可执行文件（MinGW-w64 静态链接） |
| `admin.manifest` | 可选的 `requireAdministrator` 清单文件 |
| `导入右键菜单.reg` | 右键菜单注册表导入文件（UTF-16LE） |
| `README.md` | 本文档 |

## 许可证

MIT（仓库暂未附 `LICENSE` 文件）。

## 反馈

请在 GitHub 仓库提交 Issue 或 Pull Request。
