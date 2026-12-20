# U 盘设备识别助手

> 插上就认，绝不误判 —— 只列可移动 U 盘，固定硬盘/内置 SSD 一个都不列。

纯 C / Win32 原生实现的设备枚举 Demo，接单筛选验证用。**不含格式化功能**，只做识别与展示。

## 功能

- 枚举本机全部 USB 可移动磁盘，列表展示：**盘符 / VID / PID / 序列号 / 容量 / 文件系统 / 卷标 / 状态**
- **双条件过滤**：只列出 `BusType == USB` 且 `RemovableMedia == true` 的设备；内置硬盘、固定 SSD 一律不列
- **VID/PID 白名单**：同目录建 `whitelist.txt`，每行一条 `VID:PID`，只认指定型号
- **热插拔实时刷新**：插入/拔出 U 盘自动更新列表
- **导出报告**：一键导出 CSV（含全部字段）
- 支持同时接入 10+ U 盘

## 界面

浅色工程仪表盘风格：顶部标题条、三张统计卡片（在线设备 / 已过滤固定盘 / 白名单状态）、清晰的设备列表、状态色标。

## 编译

需要 MinGW-w64（GCC）工具链。装好后：

```bat
build.bat
```

产物：`U盘设备识别助手.exe`。程序运行时自动申请管理员权限（无需 manifest，不依赖外部资源文件）。

手动编译：

```bat
gcc -O2 -municode -mwindows usb_detector.c -o U盘设备识别助手.exe -lsetupapi -lcomctl32 -lshell32 -luser32 -lgdi32 -lkernel32 -ladvapi32
```

`--no-elevate` 参数仅供自动化测试跳过提权，正式运行不带此参数。

## 使用

1. 双击 `U盘设备识别助手.exe`（会弹 UAC 申请管理员权限，点"是"）；
2. 插入 U 盘，列表自动刷新；
3. 需要白名单时，在 exe 同目录建 `whitelist.txt`：

```
0781:5581
1234:5678
```

4. 点"导出报告"保存 CSV。

## 技术实现

| 需求 | 实现 |
|------|------|
| 设备枚举 | `SetupDiGetClassDevsW(GUID_DEVINTERFACE_DISK)` |
| 区分可移动/固定盘 | `IOCTL_STORAGE_QUERY_PROPERTY` 读 `BusType` + `RemovableMedia` 双条件 |
| VID/PID | `SetupDiGetClassDevsW(GUID_DEVINTERFACE_USB_DEVICE)` 解析设备路径 + 序列号关联 |
| 序列号 | `STORAGE_DEVICE_DESCRIPTOR.SerialNumberOffset` / 设备实例 ID |
| 容量 | `IOCTL_DISK_GET_DRIVE_GEOMETRY_EX` |
| 盘符映射 | `IOCTL_STORAGE_GET_DEVICE_NUMBER` + 遍历逻辑盘符匹配 |
| 热插拔 | `RegisterDeviceNotificationW(GUID_DEVINTERFACE_USB_DEVICE)` + `WM_DEVICECHANGE` |
| 提权 | 运行时检测管理员权限，`ShellExecuteW("runas")` 自我提权 |
| 界面 | Win32 GDI 自绘 + ListView 原生控件 |

## 安全说明

- 本 Demo **不含任何格式化/写盘操作**，全程只读。
- 固定盘、系统盘在枚举阶段就被排除，不会出现在列表里。
- 白名单是第二层保护，产线可只放行自家 VID/PID。

## 文件

```
UsbDetector/
├── usb_detector.c    # 全部源码
├── app.manifest      # manifest 备选（当前用运行时提权，未嵌入）
├── build.bat         # 编译脚本
└── README.md
```

## 许可

本项目采用 [PolyForm Noncommercial License 1.0.0](LICENSE)（`PolyForm-NC-1.0.0`）。

- **个人非商业用途免费**：研究、学习、实验、测试、爱好、私人娱乐等，可自由使用、修改和分发；分发时须附带协议文本与版权声明。
- **非营利组织免费**：慈善机构、学校、公共研究机构、公共安全/卫生组织、环保组织、政府机关，不论资金来源。
- **商业用途需另行授权**：营利性使用、将本软件集成进付费产品或对外提供服务等。通过 GitHub 私信 [softwareSkycmd](https://github.com/softwareSkycmd)，或在本仓库提 Issue 说明使用场景与规模。

这是源码可见（source-available）协议，不是开源协议。
