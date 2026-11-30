#include "esx.hpp"

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace esx {

size_t peak_private_bytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return static_cast<size_t>(pmc.PeakPagefileUsage);
    return 0;
#else
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (!f) return 0;
    char line[256];
    size_t kb = 0;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::strncmp(line, "VmHWM:", 6) == 0) {
            kb = static_cast<size_t>(std::strtoull(line + 6, nullptr, 10));
            break;
        }
    }
    std::fclose(f);
    return kb * 1024;
#endif
}

const char* codec_name(Codec c) {
    switch (c) {
        case Codec::H264: return "H.264/AVC";
        case Codec::H265: return "H.265/HEVC";
        default:          return "unknown";
    }
}

const char* format_name(StreamFormat f) {
    return (f == StreamFormat::Avcc) ? "AVCC (length-prefixed)" : "Annex-B (start codes)";
}

// ------------------------------------------------------------------ NAL names
static const char* kNalH264[32] = {
    "UNSPEC",    "SLICE_NIDR", "SLICE_PART_A", "SLICE_PART_B", "SLICE_PART_C",
    "SLICE_IDR", "SEI",        "SPS",          "PPS",          "AUD",
    "END_SEQ",   "END_STREAM", "FILLER",       "SPS_EXT",      "PREFIX_NAL",
    "SUBSET_SPS","DEPTH_PS",   "RSV_17",       "RSV_18",       "SLICE_AUX",
    "SLICE_EXT", "SLICE_EXT_D", "RSV_22",      "RSV_23",       "RSV_24",
    "RSV_25",    "RSV_26",     "RSV_27",       "RSV_28",       "RSV_29",
    "RSV_30",    "RSV_31",
};

static const char* kNalH265[64] = {
    "TRAIL_N",   "TRAIL_R",   "TSA_N",      "TSA_R",       "STSA_N",
    "STSA_R",    "RADL_N",    "RADL_R",     "RASL_N",      "RASL_R",
    "RSV_VCL_10","RSV_VCL_11","RSV_VCL_12", "RSV_VCL_13",  "RSV_VCL_14",
    "RSV_VCL_15","BLA_W_LP",  "BLA_W_RADL", "BLA_N_LP",    "IDR_W_RADL",
    "IDR_N_LP",  "CRA_NUT",   "RSV_IRAP_22","RSV_IRAP_23", "RSV_IRAP_24",
    "RSV_IRAP_25","RSV_VCL_26","RSV_VCL_27","RSV_VCL_28",  "RSV_VCL_29",
    "RSV_VCL_30","RSV_VCL_31","VPS",        "SPS",         "PPS",
    "AUD",       "EOS",       "EOB",        "PREFIX_SEI",  "SUFFIX_SEI",
    "RSV_NVCL_41","RSV_NVCL_42","RSV_NVCL_43","RSV_NVCL_44","RSV_NVCL_45",
    "RSV_NVCL_46","RSV_NVCL_47","UNSPEC_48","UNSPEC_49",   "UNSPEC_50",
    "UNSPEC_51","UNSPEC_52",  "UNSPEC_53",  "UNSPEC_54",   "UNSPEC_55",
    "UNSPEC_56","UNSPEC_57",  "UNSPEC_58",  "UNSPEC_59",   "UNSPEC_60",
    "UNSPEC_61","UNSPEC_62",  "UNSPEC_63",
};

const char* nal_name(Codec c, int type) {
    if (c == Codec::H264) return (type >= 0 && type < 32) ? kNalH264[type] : "UNKNOWN";
    if (c == Codec::H265) return (type >= 0 && type < 64) ? kNalH265[type] : "UNKNOWN";
    return "UNKNOWN";
}

const char* h264_slice_type_name(int t) {
    static const char* n[5] = {"P", "B", "I", "SP", "SI"};
    int m = t % 5;
    return (m >= 0 && m < 5) ? n[m] : "?";
}

const char* h265_slice_type_name(int t) {
    static const char* n[3] = {"B", "P", "I"};
    return (t >= 0 && t < 3) ? n[t] : "?";
}

// ------------------------------------------------------------------ MappedFile
bool MappedFile::open(const std::string& path, std::string& err) {
    close();
#ifdef _WIN32
    int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (wlen <= 0) { err = "path conversion failed"; return false; }
    std::wstring wp(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wp[0], wlen);

    HANDLE h = CreateFileW(wp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "open failed, GetLastError=" + std::to_string(GetLastError());
        return false;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz)) {
        err = "GetFileSizeEx failed";
        CloseHandle(h);
        return false;
    }
    if (sz.QuadPart <= 0) {
        err = "empty file";
        CloseHandle(h);
        return false;
    }
    HANDLE m = CreateFileMappingW(h, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!m) {
        err = "CreateFileMapping failed, GetLastError=" + std::to_string(GetLastError());
        CloseHandle(h);
        return false;
    }
    void* p = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0);
    if (!p) {
        err = "MapViewOfFile failed, GetLastError=" + std::to_string(GetLastError());
        CloseHandle(m);
        CloseHandle(h);
        return false;
    }
    data = static_cast<const uint8_t*>(p);
    size = static_cast<size_t>(sz.QuadPart);
    fh = h;
    mh = m;
    return true;
#else
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) { err = "open failed"; return false; }
    struct stat st{};
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        err = "stat/empty file";
        ::close(fd);
        return false;
    }
    void* p = mmap(nullptr, static_cast<size_t>(st.st_size), PROT_READ, MAP_PRIVATE, fd, 0);
    if (p == MAP_FAILED) {
        err = "mmap failed";
        ::close(fd);
        return false;
    }
    data = static_cast<const uint8_t*>(p);
    size = static_cast<size_t>(st.st_size);
    fh = reinterpret_cast<void*>(static_cast<intptr_t>(fd));
    return true;
#endif
}

void MappedFile::close() {
#ifdef _WIN32
    if (data) UnmapViewOfFile(data);
    if (mh) CloseHandle(static_cast<HANDLE>(mh));
    if (fh) CloseHandle(static_cast<HANDLE>(fh));
#else
    if (data) munmap(const_cast<uint8_t*>(data), size);
    if (fh) ::close(static_cast<int>(reinterpret_cast<intptr_t>(fh)));
#endif
    data = nullptr;
    size = 0;
    fh = nullptr;
    mh = nullptr;
}

// ------------------------------------------------------------------ codec 嗅探
Codec guess_codec(const uint8_t* d, size_t n) {
    if (!d || n < 8) return Codec::Unknown;
    size_t limit = std::min<size_t>(n, 1u << 20);   // 1MB 内找足够证据
    int h264_score = 0, h265_score = 0, checked = 0;

    for (size_t i = 0; i + 3 < limit && checked < 16; ++i) {
        if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
        size_t h = i + 3;
        if (h >= limit) break;
        uint8_t b0 = d[h];
        ++checked;

        // H.264: forbidden_zero_bit == 0, type 1..23 常见
        if ((b0 & 0x80) == 0) {
            int t = b0 & 0x1F;
            if (t == 7 || t == 8 || t == 5 || t == 1 || t == 6) ++h264_score;
            else if (t >= 1 && t <= 12) ++h264_score;
        }
        // H.265: forbidden_zero_bit == 0, tid != 0
        if ((b0 & 0x80) == 0 && h + 1 < limit) {
            int t = (b0 >> 1) & 0x3F;
            int tid = d[h + 1] & 0x07;
            if (tid != 0 && (t == 32 || t == 33 || t == 34 || t == 19 || t == 20 ||
                             t == 21 || t == 1 || t == 0 || t == 39 || t == 35))
                h265_score += 2;
        }
        // 跳过这个 NAL 的 payload，避免被内部数据干扰
        while (i + 3 < limit && !(d[i] == 0 && d[i + 1] == 0 && d[i + 2] == 1)) ++i;
        i = (i > 3) ? i - 4 : 0;
    }
    if (h265_score > h264_score) return Codec::H265;
    if (h264_score > 0) return Codec::H264;
    return Codec::Unknown;
}

// ------------------------------------------------------------------ Annex-B 扫描
namespace {

// 0x01 的下标 pos：起始码首字节位置（处理 4 字节起始码）
inline size_t startcode_begin(const uint8_t* d, size_t pos) {
    if (pos >= 3 && d[pos - 3] == 0) return pos - 3;
    return pos - 2;
}

struct HitPart { std::vector<uint64_t> hits; };

inline void find_hits(const uint8_t* d, size_t n, size_t s, size_t e, std::vector<uint64_t>& out) {
    if (s >= n) return;
    if (e > n) e = n;
    // 搜索窗口向右多留 2 字节，保证 pos 落在 [s,e) 的 0x01 都能被验证
    size_t wend = std::min(n, e + 2);
    const uint8_t* p = d + s;
    const uint8_t* end = d + wend;
    while (p < end) {
        const uint8_t* q = static_cast<const uint8_t*>(
            memchr(p, 0x01, static_cast<size_t>(end - p)));
        if (!q) break;
        size_t pos = static_cast<size_t>(q - d);
        if (pos >= e) break;                      // 属于后一个分块
        if (pos >= 2 && q[-1] == 0 && q[-2] == 0) out.push_back(pos);
        p = q + 1;
    }
}

// AVCC：长度前缀。要求整条流被完整切分，否则不算命中（防止误判）
bool try_avcc(const uint8_t* d, size_t n, Codec codec, int len_size, NalTable& out) {
    if (!d || n < 16 || len_size < 1 || len_size > 4) return false;

    size_t off = 0;
    std::vector<NalUnit> tmp;
    tmp.reserve(n / 2048 + 16);

    while (off + static_cast<size_t>(len_size) <= n) {
        uint32_t len = 0;
        for (int i = 0; i < len_size; ++i) len = (len << 8) | d[off + i];
        off += static_cast<size_t>(len_size);
        if (len == 0 || len > (n - off)) return false;
        if ((d[off] & 0x80) != 0) return false;

        const uint8_t b0 = d[off];
        const int type = (codec == Codec::H264) ? (b0 & 0x1F) : ((b0 >> 1) & 0x3F);
        uint8_t b1 = 0;
        if (codec == Codec::H265) {
            if (len < 2) return false;
            b1 = d[off + 1];
            if ((b1 & 0x07) == 0) return false;    // nuh_temporal_id_plus1 不能是 0
        }

        NalUnit u{};
        u.off = off;
        u.size = len;
        u.type = static_cast<uint8_t>(type);
        u.h0 = b0;
        u.h1 = b1;
        u.sc_len = static_cast<uint8_t>(len_size);   // AVCC 下表示长度字段宽度
        tmp.push_back(u);
        off += len;
    }

    if (tmp.size() < 3) return false;
    if (off != n && (n - off) > 4) return false;     // 没走到文件尾 → 不是这格式

    out.nals = std::move(tmp);
    return true;
}

} // namespace

bool scan_annexb(const uint8_t* d, size_t n, Codec codec, NalTable& out, int threads) {
    using clk = std::chrono::steady_clock;
    auto t0 = clk::now();

    out = NalTable{};
    out.codec = codec;
    out.format = StreamFormat::AnnexB;
    if (!d || n < 4) return false;

    if (threads <= 0) threads = static_cast<int>(std::thread::hardware_concurrency());
    if (threads <= 0) threads = 1;
    // 太小的文件不值得开线程
    if (n < (1u << 20)) threads = 1;
    if (static_cast<size_t>(threads) > (n / (1u << 20)) + 1)
        threads = static_cast<int>(n / (1u << 20)) + 1;
    if (threads < 1) threads = 1;

    const size_t chunk = (n + static_cast<size_t>(threads) - 1) / static_cast<size_t>(threads);
    std::vector<HitPart> parts(static_cast<size_t>(threads));

    if (threads == 1) {
        find_hits(d, n, 0, n, parts[0].hits);
    } else {
        std::vector<std::thread> pool;
        pool.reserve(static_cast<size_t>(threads));
        for (int t = 0; t < threads; ++t) {
            size_t s = static_cast<size_t>(t) * chunk;
            size_t e = std::min(n, s + chunk);
            pool.emplace_back([&, t, s, e]() { find_hits(d, n, s, e, parts[static_cast<size_t>(t)].hits); });
        }
        for (auto& th : pool) th.join();
    }

    size_t total_hits = 0;
    for (const auto& p : parts) total_hits += p.hits.size();

    std::vector<uint64_t> hits;
    hits.reserve(total_hits);
    for (auto& p : parts) {
        hits.insert(hits.end(), p.hits.begin(), p.hits.end());
        std::vector<uint64_t>().swap(p.hits);
    }
    if (!std::is_sorted(hits.begin(), hits.end()))
        std::sort(hits.begin(), hits.end());

    if (hits.empty()) {
        out.scanned_bytes = n;
        out.scan_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
        return false;
    }

    out.junk_head_bytes = hits.empty() ? 0 : startcode_begin(d, static_cast<size_t>(hits[0]));
    out.nals.reserve(hits.size());

    const size_t k = hits.size();
    for (size_t i = 0; i < k; ++i) {
        const size_t pos = static_cast<size_t>(hits[i]);
        const size_t scb = startcode_begin(d, pos);
        const size_t hdr = pos + 1;
        if (hdr >= n) break;

        size_t next = (i + 1 < k) ? startcode_begin(d, static_cast<size_t>(hits[i + 1])) : n;
        if (next <= hdr) continue;

        // 头部合法性：伪起始码过滤（payload 里没做 emulation prevention 时会出现）
        uint8_t b0 = d[hdr];
        bool valid = (b0 & 0x80) == 0;
        int type = 0;
        uint8_t b1 = 0;
        if (codec == Codec::H264) {
            type = b0 & 0x1F;
        } else if (codec == Codec::H265) {
            if (hdr + 1 >= n) break;
            b1 = d[hdr + 1];
            type = (b0 >> 1) & 0x3F;
            int tid = b1 & 0x07;
            if (tid == 0) valid = false;          // nuh_temporal_id_plus1 不能为 0
            if (codec == Codec::H265 && type > 40 && type < 48) valid = valid && true;
        }
        if (!valid) {
            ++out.fake_sc_count;
            continue;
        }

        uint32_t sz = static_cast<uint32_t>(next - hdr);
        if (sz == 0) continue;

        NalUnit u{};
        u.off = hdr;
        u.size = sz;
        u.type = static_cast<uint8_t>(type);
        u.h0 = b0;
        u.h1 = b1;
        u.sc_len = static_cast<uint8_t>(pos - scb + 1);
        out.nals.push_back(u);
    }

    out.scanned_bytes = n;
    out.scan_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
    return !out.nals.empty();
}

// ------------------------------------------------------------------ BitReader
uint32_t BitReader::u(int bits) {
    if (bits <= 0 || err_) return 0;
    if (bits > 32) bits = 32;
    uint32_t v = 0;
    for (int i = 0; i < bits; ++i) {
        size_t byte = pos_ >> 3;
        if (byte >= n_) { err_ = true; return 0; }
        int bit = 7 - static_cast<int>(pos_ & 7);
        v = (v << 1) | ((p_[byte] >> bit) & 1u);
        ++pos_;
    }
    return v;
}

void BitReader::skip(int bits) {
    if (bits <= 0) return;
    pos_ += static_cast<size_t>(bits);
    if ((pos_ >> 3) > n_) { err_ = true; pos_ = n_ << 3; }
}

uint32_t BitReader::ue() {
    int zeros = 0;
    while (!err_) {
        if ((pos_ >> 3) >= n_) { err_ = true; return 0; }
        int bit = 7 - static_cast<int>(pos_ & 7);
        uint32_t b = (p_[pos_ >> 3] >> bit) & 1u;
        ++pos_;
        if (b) break;
        if (++zeros > 31) { err_ = true; return 0; }
    }
    if (zeros == 0) return 0;
    uint32_t rest = u(zeros);
    if (err_) return 0;
    return ((1u << zeros) - 1) + rest;
}

int32_t BitReader::se() {
    uint32_t v = ue();
    if (err_) return 0;
    if (v & 1) return static_cast<int32_t>((v >> 1) + 1);
    return -static_cast<int32_t>(v >> 1);
}

void BitReader::align_zero() {
    while ((pos_ & 7) && !err_) u(1);
}

std::vector<uint8_t> rbsp_unescape(const uint8_t* p, size_t n) {
    std::vector<uint8_t> out;
    out.reserve(n);
    int zeros = 0;
    for (size_t i = 0; i < n; ++i) {
        uint8_t b = p[i];
        if (zeros >= 2 && b == 0x03) {
            zeros = 0;
            continue;                 // 丢弃 emulation prevention byte
        }
        out.push_back(b);
        zeros = (b == 0) ? zeros + 1 : 0;
    }
    // 去掉 trailing_zero_8bits
    while (!out.empty() && out.back() == 0) out.pop_back();
    return out;
}

// ------------------------------------------------------------------ 格式判定
bool scan_stream(const uint8_t* d, size_t n, Codec codec, NalTable& out, const ScanOptions& so) {
    using clk = std::chrono::steady_clock;
    const auto t0 = clk::now();
    out = NalTable{};
    out.codec = codec;

    auto finish = [&](NalTable& src) {
        out = std::move(src);
        out.codec = codec;
        out.scanned_bytes = n;
        out.scan_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
        return true;
    };

    if (!so.force_avcc) {
        NalTable ab;
        const bool ok = scan_annexb(d, n, codec, ab, so.threads);
        if (ok) {
            uint64_t covered = 0;
            for (const auto& u : ab.nals) covered += u.size;
            const double ratio = n ? static_cast<double>(covered) / static_cast<double>(n) : 0.0;
            // 覆盖率高说明确实是起始码流；太低则可能在解析 AVCC 里的伪起始码
            if (so.force_annexb || ratio > 0.5) {
                out = std::move(ab);
                out.codec = codec;
                out.format = StreamFormat::AnnexB;
                out.scanned_bytes = n;
                out.scan_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
                return true;
            }
        }
        if (so.force_annexb) {
            if (!ok) return false;
            out = std::move(ab);
            out.codec = codec;
            out.format = StreamFormat::AnnexB;
            out.scanned_bytes = n;
            out.scan_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
            return true;
        }
    }

    const int lens_all[3] = {4, 2, 1};
    int lens[3] = {4, 2, 1};
    int cnt = 3;
    if (so.avcc_len > 0) { lens[0] = so.avcc_len; cnt = 1; }
    (void)lens_all;

    for (int i = 0; i < cnt; ++i) {
        NalTable av;
        if (try_avcc(d, n, codec, lens[i], av)) {
            av.format = StreamFormat::Avcc;
            av.avcc_length_size = lens[i];
            av.junk_head_bytes = 0;
            return finish(av);
        }
    }
    return false;
}

// ------------------------------------------------------------------ 导出
std::FILE* open_write_utf8(const std::string& path) {
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return nullptr;
    std::wstring wp(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wp[0], wlen);
    return _wfopen(wp.c_str(), L"wb");
#else
    return std::fopen(path.c_str(), "wb");
#endif
}

bool export_annexb(const uint8_t* d, const NalTable& t, const std::string& utf8_path,
                   uint64_t& written, std::string& err) {
    written = 0;
    if (t.nals.empty()) { err = "empty NAL table"; return false; }

    std::FILE* f = open_write_utf8(utf8_path);
    if (!f) { err = "cannot create output file"; return false; }

    static char iobuf[1 << 20];
    std::setvbuf(f, iobuf, _IOFBF, sizeof(iobuf));

    const uint8_t sc[4] = {0x00, 0x00, 0x00, 0x01};
    bool ok = true;
    for (const auto& u : t.nals) {
        if (std::fwrite(sc, 1, 4, f) != 4) { ok = false; break; }
        if (std::fwrite(d + u.off, 1, u.size, f) != u.size) { ok = false; break; }
        written += 4 + u.size;
    }
    if (std::fclose(f) != 0) ok = false;
    if (!ok) err = "write failed (disk full?)";
    return ok;
}

} // namespace esx
