# esanalyzer

H.264 / H.265 码流分析器。**一个 exe，双击就能用**，不用装任何运行库。
支持裸流和 MP4 / MPEG-TS 容器。

## 为什么 H264BSAnalyzer 处理大文件会出问题

对着 `H264BSAnalyzer.exe` 的 PE 头看出来的：

| 事实 | 证据 |
|---|---|
| 32 位程序 | PE `Machine = 0x014C` (i386) |
| 静态链入 FFmpeg | 镜像里有 42 处 `avcodec` 字符串，5.37 MB |
| MFC 单文档 | 19 个 section，GUI 子系统，链接器 10.0 |

32 位进程默认用户态地址空间只有 2 GB。它把整个码流读进内存，再为每个 NAL 建一个
`CListCtrl` 行（非虚拟列表），两个开销叠在一起：文件几百 MB 到 1 GB 就开始吃力，
再大就是直接失败。这不是"算法不够快"，是地址空间和 UI 模型的问题。

## 支持范围

| 输入 | H.264 | H.265 |
|---|---|---|
| 裸流 Annex-B（起始码） | ✓ | ✓ |
| 裸流 AVCC（长度前缀，4/2/1 字节） | ✓ | ✓ |
| MP4 / ISO-BMFF | ✓ | ✓ |
| MPEG-TS | ✓ | ✓ |
| Matroska / WebM | ✓ | ✓ |

容器自动探测：`ftyp/moov` box、`0x47` 同步字节、EBML 魔数。

- **MP4**：按 sample table 零拷贝建索引，参数集从 `avcC`/`hvcC` 取
- **TS**：解 PAT/PMT 找视频 PID，剥 PES 头拼 ES（必须拷贝，但只拷视频数据）
- **Matroska**：EBML 解析，从 `CodecPrivate` 取参数集，按 `SimpleBlock` 提取帧；零拷贝

## 设计取舍

| 问题 | 做法 |
|---|---|
| 文件太大 | `CreateFileMapping` / `mmap` 只读映射，**永不整文件读入**，访问靠指针偏移 |
| NAL 条目太多 | 索引定长 16 字节/条（`static_assert` 卡住），100 万 NAL = 16 MB |
| 扫描慢 | 多线程 + `memchr('0x01')` 反向验证，而不是逐字节比较三字节模式 |
| 解析开销 | 参数集全解，slice header 只解到 POC 需要的字段，绝不碰负载 |
| UI 卡死 | ImGui + `ImGuiListClipper` 虚拟滚动，只渲染可见行，几百万条也不掉帧 |
| 大文件打开假死 | 扫描放在后台线程，界面显示进度，扫描期间不读结果对象 |
| 容器 | MP4 走 sample table 零拷贝索引；TS 必须拷贝（PES 头要剥），但只拷视频 ES |

扫描的关键实现是**不去搜 `00 00 01`**：码流里 `0x01` 的出现频率远低于 `0x00`，
用 CRT 里 SIMD 优化的 `memchr` 找 `0x01`，再回查前两个字节是不是 `00`。命中率低，
实际吞吐接近内存带宽。

多线程切块时用 `0x01` 的**下标**判归属（`pos ∈ [start, end)`），每块向右多读 2 字节
用于验证，这样跨块边界的起始码不会漏也不会重复。

## 目录

```
src/esx.hpp       公共类型：MappedFile / NalUnit / NalTable / BitReader
src/scanner.cpp   映射、格式探测（Annex-B / AVCC）、并行扫描、导出
src/h264.hpp/.cpp H.264 SPS / PPS / slice header（到 POC）
src/h265.hpp/.cpp H.265 VPS / SPS / PPS / slice segment header、PTL、RPS 跳过、VUI timing
src/sei.hpp/.cpp  SEI payload 解析、user_data、HDR 元数据
src/demux.hpp/.cpp MP4（零拷贝）与 MPEG-TS 解封装
src/analyze.hpp/.cpp  参数集汇总、AU 切分、GOP/连续性统计、报告、diff、导出
src/main.cpp      CLI
src/gui/          Win32 + DX11 外壳（main_gui.cpp）+ 界面逻辑（app.cpp）+ 图标资源
third_party/imgui ImGui v1.91.5
```

## 编译

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=g++.exe
cmake --build build
```

产物：**`esanalyzer-gui.exe`（~1.68 MB）**，就这一个文件。
MinGW 下用 `-static` 全静态链接，**不需要装任何运行库**。

> 只写 `-static-libgcc -static-libstdc++` 是不够的：代码里用了 `std::thread`（后台扫描），
> 会把 `libwinpthread-1.dll` 留在外面。必须用完整的 `-static` 才干净。

## 运行环境

| 项 | 要求 |
|---|---|
| 系统 | 64 位 Windows（exe 是 x86-64，32 位系统跑不了） |
| Win10 / 11 | 开箱即用 |
| Win8.1 | 开箱即用（`d3dcompiler_47.dll` 自带） |
| Win7 SP1 | GUI 需要 `d3dcompiler_47.dll`（KB4019990，或装 DirectX End-User Runtime） |
| 显卡 | 走 D3D11；没有可用驱动时自动退回 WARP 软渲染 |
| 字体 | 微软雅黑 + Consolas（Vista 之后自带）；精简系统缺了中文会显示成方块 |

不需要 VC++ 运行库、.NET、DirectX SDK，也没有安装程序。

实际导入表（`objdump -p`）：

```
comdlg32.dll  d3d11.dll  D3DCOMPILER_47.dll  dwmapi.dll
GDI32.dll  KERNEL32.dll  msvcrt.dll  SHELL32.dll  USER32.dll
```

全是系统自带的。

## CLI（可选，默认不编译）

交付物只有 GUI，命令行工具默认不构建。需要批量处理 / 脚本化时加一个开关：

```bash
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_CLI=ON
cmake --build build
```

功能：

```
esanalyzer <file> [options]

  --csv <path>          NAL 索引导出 CSV
  --export-es <p>       导出规范化 Annex-B（AVCC -> Annex-B）
  --split-frames <dir>  把前 --head 帧切成独立文件（每帧一个 AU）
  --diff <file>         与另一个码流做结构对比
  --nals                列 NAL（前 --head 条）
  --frames              列帧/AU（前 --head 条）
  --dump <idx>          以十六进制查看指定 NAL
  --head <n>            明细条数，默认 20
  --threads <n>         扫描线程数
  --avcc / --annexb     强制解析格式
  --h264 / --h265       强制编码类型
```

AVCC 的判定要求**整条流被完整切分且每条长度字段都落在合法 NAL header 上**，
所以不会把普通的 Annex-B 流误判成 AVCC。

`--export-es` 全部写成 4 字节起始码，NAL 载荷逐字节保留（回环验证：187 个 NAL
载荷完全一致，文件大小差 4 字节就是几个 3 字节起始码被规范成 4 字节）。

`--split-frames` 切出来的单帧文件可以被 ffmpeg 直接解码（已验证）。

## GUI

`esanalyzer-gui.exe [file] [--tab hex|params|frames]`，支持拖文件进窗口。

界面布局：

```
┌──────────────────────────────────────────────────────────────┐
│ [打开文件]  test.mp4  3.95 MiB                                │
│ 编码 H.264/AVC  分辨率 1920x1080  帧率 30.000 fps  NAL 189 ...│
├──────────────────────┬─┬─────────────────────────────────────┤
│ #  偏移   大小  类型  │↔│ [十六进制] 参数集  帧                │
│ 0  4138326 27B  SPS  │ │                                     │
│ 1  4138356  5B  PPS  │ │  选中 NAL 的 hex + ASCII            │
│ 2  92     679B  SEI  │ │  选中 SEI 时自动解析 payload         │
│ 5  775   36.1K SLICE │ │                                     │
│  ... 虚拟滚动 ...     │ │                                     │
├──────────────────────┴─┴─────────────────────────────────────┤
│ 扫描 1.4 ms  2892 MiB/s  私有内存 106 MiB  索引 2.9 KiB  已加载│
└──────────────────────────────────────────────────────────────┘
```

- **可拖动的分栏**：中间那条竖线可以拖，比例会记住
- **顶部信息条**：文件名+大小一行，`编码 / 分辨率 / 帧率 / NAL 数 / 帧数 / 容器`
  一行，标签灰、值着色
- **NAL 列表**：数字右对齐、大小自动 KiB/MiB；**slice 显示帧类型 I/P/B**（红/绿/蓝），
  参数集和 SEI 显示 SPS/PPS/SEI（蓝/黄）——`SLICE_NIDR` 这种名字对排查没意义，
  鼠标悬停才提示原始 NAL 名；按类型过滤
- 未打开文件时是居中的欢迎页，不显示空表格
- 程序图标：深色圆角底 + 五根柱状波（中间红柱 = I 帧），同时用作 exe 图标和窗口图标
- **十六进制页**：等宽字体，hex + ASCII 列，地址列是**文件绝对偏移**；
  按**完整记录**显示——包含 NAL 前面的起始码（AVCC 下是长度字段），
  跟文件里的字节对得上；选中 SEI 直接在顶部解析出 payload
- **参数集页**：SPS/PPS 详情、SEI 汇总、帧连续性、告警、类型分布
- **帧页**：帧大小波形（带网格和刻度）+ POC 曲线 + 帧表，点波形任意位置弹出该帧信息
- **导出**：顶部"导出"按钮跳到参数集页，底部四个按钮——导出当前帧（需先选 NAL）、
  整个码流（Annex-B）、NAL 索引 CSV、按帧切分（前 500 帧，输出到源文件旁的 `<名字>_frames/`）
- 快捷键 `Ctrl+O` 打开文件

### 中文字形

`GetGlyphRangesChineseSimplifiedCommon()` 只有 2500 常用字，"帧""裸"这类字缺字形会
渲染成 `?`。直接用完整字表 `ChineseFull()` 又会让字体图集多占 80 MB。

折中做法：Common 打底 + 用 `test/extract_glyphs.py` 扫 `src/` 下所有字符串字面量，
把界面实际用到的字补进 `builder.AddText()`。**改了界面文案就重跑一次脚本**，
别手工维护——这个坑已经踩过两次（先是"帧"，后是"裸"）。

## 实测

用 ffmpeg 造样本：

```bash
ffmpeg -f lavfi -i testsrc2=size=1920x1080:rate=30 -t 6 -c:v libx264 -g 60 -bf 2 -an test264.h264
ffmpeg -f lavfi -i testsrc2=size=1280x720:rate=25 -t 4 -c:v libx265 -x265-params keyint=50 -an test265.h265
ffmpeg -i test264.h264 -c copy test.mp4
ffmpeg -f lavfi -i testsrc2=size=1280x720:rate=25 -t 4 -c:v libx264 -f mpegts test.ts
```

| 样本 | 结果 |
|---|---|
| 2.39 GiB Annex-B（1080p 拼 620 份） | 115,940 NAL，扫描 221 ms，私有内存 15.85 MiB |
| H.264 Annex-B | 187 NAL / 180 帧，I=3 P=98 B=79，GOP 60 |
| H.265 Annex-B | 108 NAL / 100 帧，I=2 P=25 B=73 |
| MP4（H.264） | 189 NAL（187 + avcC 提取的 2 个参数集）/ 180 帧 |
| MP4（H.265） | 111 NAL / 100 帧 |
| TS（H.264） | 1.30 MiB -> 1.25 MiB ES，100 帧 |
| TS（H.265） | 607 KB -> 561 KB ES，75 帧 |
| MKV（H.264） | 103 NAL / 100 帧，I=2 P=47 B=51，GOP 50 |
| MKV（H.265） | 78 NAL / 75 帧，I=2 P=18 B=55 |
| 分辨率切换流 | 报 `2 parameter set change(s): 1280x720 -> 640x480` |
| 删一帧的流 | 报 `1 frame gap(s) detected via frame_num` |
| 4 slices/帧的 H.265 | 308 NAL 正确合并成 75 帧 |

GUI 打开同一个 2.39 GiB 文件：启动 0.11 s，扫描 229 ms，私有内存 124 MiB
（大头是字体图集和 DX11 资源，与文件大小无关）。

吞吐数字偏乐观（文件刚写完还在页缓存里），冷缓存下受磁盘带宽限制。
`Memory` 报的是**私有提交**，不是任务管理器的 WorkingSet：mmap 的文件页会算进
WorkingSet（2.39 GiB 全算），但那是可回收的共享内存。

## 已实现

- [x] H.264 / H.265 扫描 + 索引（Annex-B、AVCC）
- [x] 参数集解析：SPS/PPS/VPS（分辨率、profile/level、位深、fps、CTB 尺寸）
- [x] slice header 到 POC，AU 切分，I/P/B 统计，GOP 统计
- [x] SEI 解析：payload 类型、`user_data_unregistered` 文本、HDR 元数据
- [x] MP4（零拷贝 sample table）、MPEG-TS、Matroska（EBML）解封装
- [x] 帧连续性检测：H.264 走 frame_num，H.265 走 POC 排序
- [x] 异常检测：伪起始码、首部垃圾、超大 NAL、无关键帧、无 timing、帧断点、参数集变化
- [x] GUI 内导出：当前帧、整个码流（Annex-B）、NAL 索引 CSV、按帧切分
- [x] 双流结构对比（参数集 + 逐帧类型/大小）—— 走 CLI
- [x] GUI：可拖动分栏、虚拟列表、类型着色、hex、SEI 内联解析、帧波形 + POC

## 待办

暂无。有需要再加：
- TS 多节目选择（现在取第一个视频流）
- Matroska 的 lacing（一帧多 block 的封装方式，视频流基本不用）

## 已知边界

- 伪起始码判定：header 的 `forbidden_zero_bit` 非 0，或 H.265 的
  `nuh_temporal_id_plus1 == 0` 时丢弃该位置。做了 emulation prevention 的码流不会触发。
- **丢帧检测**：H.264 走 `frame_num`（步长 0/1，跳变即丢帧），可靠。H.265 没有
  frame_num，只能按 GOP 分组把 POC 排序看步长——当 POC 位数不足（x264 60 帧 GOP 只给
  6 bit）会在 GOP 内回绕，重复值会把缺口掩盖，这种情况下可能漏检。
- 参数集只保留每个 id 的**第一份**，中途变化只做告警。
- TS 取**第一个**视频流；多节目只认第一个含视频的节目。
- Matroska 不处理 lacing（视频流一般不用）；带 lacing 的块会被跳过。
- H.265 的多 slice 帧按 `first_slice_segment_in_pic_flag` 合并（4 slices/帧实测正确），
  没有单独区分 dependent slice segment。
- GUI 需要 D3D11；`d3dcompiler_47.dll` 在 Win10 自带，更老的系统需要单独装。
