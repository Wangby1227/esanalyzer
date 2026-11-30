#pragma once
#include "esx.hpp"
#include "h264.hpp"
#include "h265.hpp"
#include "demux.hpp"

#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace esx {

struct Options {
    std::string path;
    std::string csv_path;
    std::string export_es;        // 导出为标准 Annex-B
    std::string split_frames;     // 按帧切分导出的目录
    std::string diff_path;        // 与另一个码流做结构对比
    bool  dump_nals   = false;
    bool  dump_frames = false;
    bool  list_sei    = false;
    int   dump_idx    = -1;       // 十六进制查看指定 NAL
    bool  no_probe    = false;
    int   threads     = 0;
    int   head        = 20;       // 明细只打前 N 条
    int   force_format = -1;      // -1 自动，0 Annex-B，1 AVCC
    Codec force_codec = Codec::Unknown;
};

struct FrameRow {
    uint64_t nal_idx   = 0;
    uint64_t bytes     = 0;
    uint32_t nal_count = 0;
    int32_t  frame_num = -1;
    int32_t  poc       = -1;
    char     type      = '?';
};

// 只用第一份参数集做解析（码流中途切换分辨率会记 warning）
struct PsEntry {
    int  id = -1;
    int  width = 0, height = 0;
    double fps = 0.0;
    int  count = 0;
    std::string detail;
};

struct SeiEntry {
    int type = 0;
    std::string name;
    uint64_t count = 0;
    uint64_t bytes = 0;
    std::string sample;      // 第一份内容的可读摘要
};

struct Analysis {
    Options opt;
    MappedFile mf;            // 保持映射，GUI 直接按偏移读负载
    std::vector<uint8_t> es_buf;   // TS demux 出来的 ES（其余容器为空）
    const uint8_t* base = nullptr; // NAL 偏移的基准：mf.data 或 es_buf.data()
    size_t  base_size = 0;
    Container container = Container::Raw;
    Codec   codec = Codec::Unknown;
    uint64_t file_size = 0;
    NalTable table;

    std::vector<PsEntry> sps_list;
    std::vector<PsEntry> pps_list;
    std::string seq_detail;       // profile/level 等细节

    struct Tally { uint64_t count = 0; uint64_t bytes = 0; };
    std::map<int, Tally> per_type;

    std::vector<FrameRow> frames;
    uint64_t frame_truncated = 0;
    uint64_t i_frames = 0, p_frames = 0, b_frames = 0, other_frames = 0;
    uint64_t gop_min = 0, gop_max = 0, gop_sum = 0, gop_cnt = 0;

    // SEI
    std::vector<SeiEntry> sei_list;

    // 参数集在流里变化（分辨率切换）
    uint64_t res_changes = 0;
    std::string res_change_desc;

    // 帧连续性检查（H.264 走 frame_num，H.265 走 POC 排序）
    uint64_t seq_step = 0;          // 正常步长
    uint64_t frame_gaps = 0;        // 检测到的断点数量
    std::vector<uint32_t> gap_frames;

    std::vector<std::string> warnings;

    bool run();
    void reset();                 // 重新分析前清空（MappedFile 不可拷贝，不能整体赋值）
    void print(std::FILE* f) const;
    bool write_csv(const std::string& path) const;
    const std::vector<FrameRow>& frame_list() const { return frames; }
};

// 两个码流的结构对比（参数集 + 逐帧类型/大小），返回差异帧数
int diff_analysis(const Analysis& a, const Analysis& b, std::FILE* f, int head = 20);

// 把第 idx 帧（一个 AU）写成独立的 Annex-B 文件
bool export_frame(const Analysis& an, size_t idx, const std::string& utf8_path, std::string& err);

} // namespace esx
