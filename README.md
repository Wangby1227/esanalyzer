# esanalyzer

[![build](https://github.com/Wangby1227/esanalyzer/actions/workflows/build.yml/badge.svg)](https://github.com/Wangby1227/esanalyzer/actions/workflows/build.yml)

H.264 / H.265 码流分析器。**一个 exe，双击就能用**，不需要安装任何东西。

![icon](docs/icon.png)

## 下载

不想自己编译的话，去 [Releases](https://github.com/Wangby1227/esanalyzer/releases) 下载
`esanalyzer-gui.exe`，或者点 [Actions](https://github.com/Wangby1227/esanalyzer/actions)
里最新一次构建的 artifact。

## 能打开什么

| 文件类型 | 说明 |
|---|---|
| `.h264` `.264` `.avc` `.h265` `.265` `.hevc` | 裸流，Annex-B 起始码或 AVCC 长度前缀都能自动识别 |
| `.mp4` | MP4 / ISO-BMFF |
| `.ts` | MPEG-TS（传输流，直播/摄像机录像常见） |
| `.mkv` | Matroska / WebM |
| `.mpg` `.mpeg` `.vob` `.ps` | MPEG-PS（节目流，DVD / 老式录像） |

容器格式自动判断，不用选。

## 怎么打开

三种方式随便挑一个：

1. 把文件**拖进窗口**
2. 点左上角 **打开文件**，或按 **Ctrl+O**
3. 命令行：`esanalyzer-gui.exe D:\test\a.h264`

大文件（几个 GB）在后台扫描，界面会显示进度，扫完自动出来。

## 界面

```
┌──────────────────────────────────────────────────────────┐
│ [打开文件]  a.h264  1.2 GiB                    [导出]     │
│ 编码 H.264/AVC  分辨率 1920x1080  帧率 30.000 fps  …      │
├────────────────────┬─┬───────────────────────────────────┤
│ #  偏移   大小 帧类型│↔│  十六进制 │ 参数集 │ 帧           │
│ 0  4      27B  SPS  │ │                                   │
│ 1  35      5B  PPS  │ │                                   │
│ 2  43    679B  SEI  │ │                                   │
│ 3  725  36.1K  I    │ │                                   │
│ 4  37698 23.6K P    │ │                                   │
├────────────────────┴─┴───────────────────────────────────┤
│ 扫描 221 ms  私有内存 15.8 MiB  索引 1.8 MiB              │
└──────────────────────────────────────────────────────────┘
```

**左边列表**

- `帧类型` 列：`I` 红 / `P` 绿 / `B` 蓝；参数集显示 `SPS` `PPS` `VPS`，SEI 显示 `SEI`
- 鼠标悬停在 slice 上会提示原始 NAL 名（如 `SLICE_NIDR`）
- 顶部下拉可以只看某种类型
- 中间的竖线**可以拖动**，左右比例随你

## 三个页签

### 十六进制

选中左边任意一个 NAL，右边显示它的原始字节。

- 地址列是**文件里的真实偏移**，第一行从 `00 00 00 01` 开始（AVCC 流是长度字段）
- 选中 SEI 时，顶部会直接把内容解析出来（比如 x264/x265 的编码参数、HDR 信息）

### 参数集

- SPS / PPS / VPS 的详细信息（分辨率、profile、level、位深、fps）
- 告警：缺 timing、参数集中途变化、伪起始码、帧断点等
- 帧连续性检查
- NAL 类型分布统计
- **导出按钮**（见下）

### 帧

- **帧大小波形**：点任意位置弹出该帧信息
- **POC 曲线**：看参考结构是否正常
- 帧表：点一行跳到对应的 NAL

用 **← →** 可以逐帧步进，选中会跟着走。

## 导出

点右上角 **导出** 会跳到参数集页，底部有四个按钮：

| 按钮 | 作用 |
|---|---|
| 当前帧 | 把选中的 NAL 所属的那一帧存成 `.h264` / `.h265`，带 SPS/PPS，ffmpeg 能直接解码 |
| 整个码流（Annex-B） | 把 MP4/TS/MKV 里的流还原成标准裸流存盘 |
| NAL 索引 CSV | 偏移、大小、类型、帧号的表格，方便用脚本处理 |
| 按帧切分（前 500 帧） | 每帧一个文件，输出到源文件旁边的 `<文件名>_frames/` 目录 |

## 快捷键

| 按键 | 作用 |
|---|---|
| `Ctrl+O` | 打开文件 |

## 运行环境

| 项 | 要求 |
|---|---|
| 系统 | 64 位 Windows |
| Windows 10 / 11 | 直接跑 |
| Windows 8.1 | 直接跑 |
| Windows 7 SP1 | 需要 `d3dcompiler_47.dll`（装 KB4019990，或把该 DLL 放到 exe 旁边） |
| 显卡 | 没独显也能跑，会自动用软件渲染 |

不用装 VC++ 运行库、.NET、DirectX，也没有安装程序。

## 从源码编译

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++.exe
cmake --build build
```

产物是 `build/esanalyzer-gui.exe`，单文件约 1.7 MB，可以直接拷给别人。

需要 MinGW-w64（g++ 13 以上）。想额外要命令行工具就加 `-DBUILD_CLI=ON`。

## 说明

- 内存占用跟**文件大小无关**：2 GB 的流也只占十几 MB，因为文件是内存映射的，不整个读进来
- 大文件扫描是多线程的，速度取决于磁盘
- 参数集只保留每个 id 的第一份，中途变化会告警但不会覆盖
