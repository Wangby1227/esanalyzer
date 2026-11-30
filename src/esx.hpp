// esx.hpp - Elementary stream analyzer core types
// 设计目标：GB 级码流零拷贝、不做逐 NAL 内存分配、索引与负载分离
#pragma once
#ifndef ESX_ESX_HPP
#define ESX_ESX_HPP

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>

namespace esx {

enum class Codec { Unknown = 0, H264 = 1, H265 = 2 };

// 裸流封装形式：Annex-B 起始码，或 AVCC 长度前缀
enum class StreamFormat { AnnexB = 0, Avcc = 1 };

const char* codec_name(Codec c);
const char* format_name(StreamFormat f);
// 返回 NAL 类型名（H.264/H.265 各自表），未知返回 "UNKNOWN"
const char* nal_name(Codec c, int type);

// ---------------------------------------------------------------- mmap 封装
struct MappedFile {
    const uint8_t* data = nullptr;
    size_t size = 0;
    void*  fh = nullptr;   // Win: HANDLE, Posix: fd (as pointer)
    void*  mh = nullptr;   // Win: mapping HANDLE

    bool open(const std::string& utf8_path, std::string& err);
    void close();
    ~MappedFile() { close(); }
    MappedFile() = default;
    MappedFile(const MappedFile&) = delete;
    MappedFile& operator=(const MappedFile&) = delete;
};

// ---------------------------------------------------------------- NAL 索引
// 16 字节/条：1M 个 NAL = 16MB，10M 个 = 160MB（可接受）
struct NalUnit {
    uint64_t off;      // NAL header 首字节偏移（start code 之后）
    uint32_t size;     // 含 header，不含 start code / trailing zeros
    uint8_t  type;     // nal_unit_type
    uint8_t  h0;       // header byte0
    uint8_t  h1;       // header byte1（H.264 填 0）
    uint8_t  sc_len;   // 本条 start code 长度 3 或 4
};
static_assert(sizeof(NalUnit) == 16, "NalUnit must stay 16 bytes");

struct NalTable {
    Codec  codec = Codec::Unknown;
    StreamFormat format = StreamFormat::AnnexB;
    int    avcc_length_size = 4;    // format==Avcc 时有效：长度字段字节数
    std::vector<NalUnit> nals;
    uint64_t scanned_bytes = 0;
    uint64_t junk_head_bytes = 0;   // 首个 start code 之前的垃圾
    uint64_t fake_sc_count = 0;     // 被判定为伪起始码而丢弃
    uint64_t trailing_bytes = 0;    // 末尾没能成帧的残余
    double   scan_ms = 0.0;
};

struct ScanOptions {
    int  threads = 0;          // 0 = hardware_concurrency
    int  avcc_len = 0;         // 0 = 自动试 4/2/1
    bool force_annexb = false;
    bool force_avcc = false;
};

// 嗅探码流类型：扫前若干起始码，看 NAL type 分布
Codec guess_codec(const uint8_t* d, size_t n);

// 自动判断 Annex-B / AVCC 后建索引。失败返回 false
bool scan_stream(const uint8_t* d, size_t n, Codec codec, NalTable& out, const ScanOptions& so);

// 并行扫描 Annex-B（单独暴露，便于强制指定）
bool scan_annexb(const uint8_t* d, size_t n, Codec codec, NalTable& out, int threads);

// 导出为标准 Annex-B（4 字节起始码），用于 AVCC -> Annex-B 转换
bool export_annexb(const uint8_t* d, const NalTable& t, const std::string& utf8_path,
                   uint64_t& written, std::string& err);

// UTF-8 路径打开写文件（Windows 走 _wfopen，中文路径不会丢）
std::FILE* open_write_utf8(const std::string& path);

// ---------------------------------------------------------------- BitReader
class BitReader {
public:
    BitReader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    bool   ok()  const { return !err_; }
    size_t bits() const { return pos_; }

    uint32_t u(int bits);
    uint32_t ue();
    int32_t  se();
    void     skip(int bits);
    // 跳过前导零再读 1，用于 unknown 结构体的兜底
    void     align_zero();

private:
    const uint8_t* p_ = nullptr;
    size_t n_ = 0;
    size_t pos_ = 0;
    bool   err_ = false;
};

// 去掉 emulation prevention：00 00 03 -> 00 00
std::vector<uint8_t> rbsp_unescape(const uint8_t* p, size_t n);

const char* h264_slice_type_name(int t);
const char* h265_slice_type_name(int t);

// 进程私有提交内存峰值。不含 mmap 的文件页（那部分是可回收的共享内存，
// 任务管理器的 WorkingSet 会把它算进去，容易误判成"吃内存"）
size_t peak_private_bytes();

} // namespace esx

#endif // ESX_ESX_HPP
