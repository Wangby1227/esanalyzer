#include "analyze.hpp"
#include "sei.hpp"

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstring>
#include <thread>

namespace esx {
namespace {

constexpr size_t kMaxFrameRows = 2'000'000;

std::string fmt_u(uint64_t v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%" PRIu64, v);
    std::string s(buf);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
    return s;
}

std::string fmt_size(double bytes) {
    char buf[64];
    if (bytes >= 1024.0 * 1024 * 1024)
        std::snprintf(buf, sizeof(buf), "%.2f GiB", bytes / (1024.0 * 1024 * 1024));
    else if (bytes >= 1024.0 * 1024)
        std::snprintf(buf, sizeof(buf), "%.2f MiB", bytes / (1024.0 * 1024));
    else if (bytes >= 1024.0)
        std::snprintf(buf, sizeof(buf), "%.2f KiB", bytes / 1024.0);
    else
        std::snprintf(buf, sizeof(buf), "%.0f B", bytes);
    return std::string(buf);
}

bool is_vcl(Codec c, int type) {
    if (c == Codec::H264) return type >= 1 && type <= 5;
    if (c == Codec::H265) return type >= 0 && type <= 31;
    return false;
}

// 只看 slice header 前几个字段拿 pps_id，避免重复解析
int peek_h264_pps_id(const uint8_t* nal, size_t n) {
    if (!nal || n < 2) return -1;
    std::vector<uint8_t> b = rbsp_unescape(nal + 1, std::min<size_t>(n - 1, 16));
    if (b.empty()) return -1;
    BitReader br(b.data(), b.size());
    br.ue();
    br.ue();
    int id = static_cast<int>(br.ue());
    return br.ok() ? id : -1;
}

int peek_h265_pps_id(const uint8_t* nal, size_t n, bool irap, bool& first_seg) {
    if (!nal || n < 3) return -1;
    std::vector<uint8_t> b = rbsp_unescape(nal + 2, std::min<size_t>(n - 2, 16));
    if (b.empty()) return -1;
    BitReader br(b.data(), b.size());
    first_seg = br.u(1) != 0;
    if (irap) br.u(1);
    int id = static_cast<int>(br.ue());
    return br.ok() ? id : -1;
}

} // namespace

void Analysis::reset() {
    mf.close();
    es_buf.clear();
    es_buf.shrink_to_fit();
    base = nullptr;
    base_size = 0;
    container = Container::Raw;
    codec = Codec::Unknown;
    file_size = 0;
    table = NalTable{};
    sps_list.clear();
    pps_list.clear();
    seq_detail.clear();
    per_type.clear();
    frames.clear();
    frame_truncated = 0;
    i_frames = p_frames = b_frames = other_frames = 0;
    gop_min = gop_max = gop_sum = gop_cnt = 0;
    sei_list.clear();
    seq_step = 0;
    frame_gaps = 0;
    gap_frames.clear();
    res_changes = 0;
    res_change_desc.clear();
    warnings.clear();
}

bool Analysis::run() {
    reset();
    std::string err;
    if (!mf.open(opt.path, err)) {
        std::fprintf(stderr, "error: %s (%s)\n", err.c_str(), opt.path.c_str());
        return false;
    }
    file_size = mf.size;
    base = mf.data;
    base_size = mf.size;
    container = probe_container(mf.data, mf.size);

    const uint8_t* d = mf.data;
    size_t dsize = mf.size;
    bool indexed = false;
    double ts_demux_ms = 0.0;

    if (container == Container::Mp4) {
        const auto t0 = std::chrono::steady_clock::now();
        Codec c = Codec::Unknown;
        if (!demux_mp4(mf.data, mf.size, table, c, err)) {
            std::fprintf(stderr, "error: %s (MP4)\n", err.c_str());
            return false;
        }
        codec = c;
        table.codec = codec;
        table.scanned_bytes = mf.size;
        table.scan_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - t0).count();
        indexed = true;
    } else if (container == Container::MpegTs) {
        const auto t0 = std::chrono::steady_clock::now();
        Codec c = Codec::Unknown;
        if (!demux_ts(mf.data, mf.size, es_buf, c, err)) {
            std::fprintf(stderr, "error: %s (MPEG-TS)\n", err.c_str());
            return false;
        }
        codec = c;
        d = es_buf.data();
        dsize = es_buf.size();
        base = d;
        base_size = dsize;
        ts_demux_ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    } else if (container == Container::MpegPs) {
        const auto t0 = std::chrono::steady_clock::now();
        Codec c = Codec::Unknown;
        if (!demux_ps(mf.data, mf.size, es_buf, c, err)) {
            std::fprintf(stderr, "error: %s (MPEG-PS)\n", err.c_str());
            return false;
        }
        codec = c;
        d = es_buf.data();
        dsize = es_buf.size();
        base = d;
        base_size = dsize;
        ts_demux_ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0).count();
    } else if (container == Container::Matroska) {
        const auto t0 = std::chrono::steady_clock::now();
        Codec c = Codec::Unknown;
        if (!demux_matroska(mf.data, mf.size, table, c, err)) {
            std::fprintf(stderr, "error: %s (Matroska)\n", err.c_str());
            return false;
        }
        codec = c;
        table.codec = codec;
        table.scanned_bytes = mf.size;
        table.scan_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - t0).count();
        indexed = true;
    }

    if (codec == Codec::Unknown) {
        codec = opt.force_codec;
        if (codec == Codec::Unknown) codec = guess_codec(d, dsize);
    }
    if (codec == Codec::Unknown) {
        warnings.push_back("codec auto-detect failed, assuming H.264");
        codec = Codec::H264;
    }

    if (!indexed) {
        ScanOptions so;
        so.threads = opt.threads;
        so.force_annexb = (opt.force_format == 0 && !opt.no_probe);
        so.force_avcc = (opt.force_format == 1);
        if (!scan_stream(d, dsize, codec, table, so)) {
            std::fprintf(stderr, "error: no valid NAL/OBU units found\n");
            return false;
        }
    }
    table.scan_ms += ts_demux_ms;      // TS 场景把解封装耗时算进去

    if (table.junk_head_bytes > 0)
        warnings.push_back("garbage before first start code: " + fmt_u(table.junk_head_bytes) + " bytes");
    if (table.fake_sc_count > 0)
        warnings.push_back("discarded " + fmt_u(table.fake_sc_count) +
                           " bogus start codes (invalid NAL header, payload without emulation prevention?)");

    // ---------------------------------------------------------------- pass 1: 参数集
    H264Sps sps264[32]{};
    bool    has264[32] = {false};
    int     cnt264[32] = {0};
    H264Pps pps264[256]{};
    bool    haspps264[256] = {false};

    H265Sps sps265[16]{};
    bool    has265[16] = {false};
    int     cnt265[16] = {0};
    H265Vps vps265[16]{};
    bool    hasvps265[16] = {false};
    H265Pps pps265[64]{};
    bool    haspps265[64] = {false};
    double  fps265 = 0.0;

    int sei_scanned = 0;
    for (const auto& u : table.nals) {
        const uint8_t* p = d + u.off;

        // SEI 只扫前若干条，避免逐条解析拖慢大文件
        if (is_sei_nal(codec, u.type) && sei_scanned < 200) {
            ++sei_scanned;
            std::vector<SeiPayload> payloads;
            const int hl = (codec == Codec::H264) ? 1 : 2;
            if (parse_sei(codec, p, u.size, hl, payloads)) {
                for (const auto& sp : payloads) {
                    SeiEntry* e = nullptr;
                    for (auto& s : sei_list) {
                        if (s.type == sp.type) { e = &s; break; }
                    }
                    if (!e) {
                        sei_list.push_back(SeiEntry{});
                        e = &sei_list.back();
                        e->type = sp.type;
                        e->name = sp.name;
                    }
                    e->count += 1;
                    e->bytes += static_cast<uint64_t>(sp.size);
                    if (e->sample.empty()) {
                        const std::string& src = !sp.text.empty() ? sp.text : sp.detail;
                        if (!src.empty()) {
                            e->sample = src.substr(0, 300);
                            if (src.size() > 300) e->sample += "...";
                        }
                    }
                }
            }
        }

        if (codec == Codec::H264) {
            if (u.type == 7) {
                H264Sps s;
                if (parse_h264_sps(p, u.size, s) && s.sps_id >= 0 && s.sps_id < 32) {
                    if (!has264[s.sps_id]) {
                        sps264[s.sps_id] = s;
                        has264[s.sps_id] = true;
                    } else if (sps264[s.sps_id].width != s.width || sps264[s.sps_id].height != s.height) {
                        if (res_changes == 0) {
                            char b[128];
                            std::snprintf(b, sizeof(b), "%dx%d -> %dx%d",
                                          sps264[s.sps_id].width, sps264[s.sps_id].height,
                                          s.width, s.height);
                            res_change_desc = b;
                        }
                        ++res_changes;
                    }
                    ++cnt264[s.sps_id];
                }
            } else if (u.type == 8) {
                H264Pps ps;
                if (parse_h264_pps(p, u.size, ps) && ps.pps_id >= 0 && ps.pps_id < 256) {
                    if (!haspps264[ps.pps_id]) { pps264[ps.pps_id] = ps; haspps264[ps.pps_id] = true; }
                }
            }
        } else {
            if (u.type == 32) {
                H265Vps v;
                if (parse_h265_vps(p, u.size, v) && v.vps_id >= 0 && v.vps_id < 16 && v.ok) {
                    if (!hasvps265[v.vps_id]) { vps265[v.vps_id] = v; hasvps265[v.vps_id] = true; }
                    if (v.fps > 0) fps265 = v.fps;
                }
            } else if (u.type == 33) {
                H265Sps s;
                if (parse_h265_sps(p, u.size, s) && s.sps_id >= 0 && s.sps_id < 16) {
                    if (!has265[s.sps_id]) {
                        sps265[s.sps_id] = s;
                        has265[s.sps_id] = true;
                    } else if (sps265[s.sps_id].width != s.width || sps265[s.sps_id].height != s.height) {
                        if (res_changes == 0) {
                            char b[128];
                            std::snprintf(b, sizeof(b), "%dx%d -> %dx%d",
                                          sps265[s.sps_id].width, sps265[s.sps_id].height,
                                          s.width, s.height);
                            res_change_desc = b;
                        }
                        ++res_changes;
                    }
                    ++cnt265[s.sps_id];
                }
            } else if (u.type == 34) {
                H265Pps ps;
                if (parse_h265_pps(p, u.size, ps) && ps.pps_id >= 0 && ps.pps_id < 64) {
                    if (!haspps265[ps.pps_id]) { pps265[ps.pps_id] = ps; haspps265[ps.pps_id] = true; }
                }
            }
        }
    }

    // 汇总参数集
    if (codec == Codec::H264) {
        for (int i = 0; i < 32; ++i) {
            if (!has264[i]) continue;
            const H264Sps& s = sps264[i];
            PsEntry e;
            e.id = i;
            e.width = s.width;
            e.height = s.height;
            e.fps = s.fps;
            e.count = cnt264[i];
            char buf[256];
            std::snprintf(buf, sizeof(buf), "%s@%.1f chroma=%d depth=%d/%d refs=%d poc_type=%d%s",
                          h264_profile_name(s.profile_idc), s.level_idc / 10.0,
                          s.chroma_format_idc, s.bit_depth_luma, s.bit_depth_chroma,
                          s.max_num_ref_frames, s.pic_order_cnt_type,
                          s.frame_mbs_only ? "" : " interlaced");
            e.detail = buf;
            sps_list.push_back(e);
        }
        for (int i = 0; i < 256; ++i) {
            if (!haspps264[i]) continue;
            PsEntry e;
            e.id = i;
            e.count = 1;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "sps=%d entropy=%s slice_groups=%d",
                          pps264[i].sps_id, pps264[i].entropy_coding_mode ? "CABAC" : "CAVLC",
                          pps264[i].num_slice_groups_minus1 + 1);
            e.detail = buf;
            pps_list.push_back(e);
        }
    } else if (codec == Codec::H265) {
        for (int i = 0; i < 16; ++i) {
            if (!has265[i]) continue;
            const H265Sps& s = sps265[i];
            PsEntry e;
            e.id = i;
            e.width = s.width;
            e.height = s.height;
            e.fps = (s.fps > 0) ? s.fps : fps265;
            e.count = cnt265[i];
            char buf[256];
            std::snprintf(buf, sizeof(buf), "profile=%d level=%.1f chroma=%d depth=%d/%d ctb_log2=%d",
                          s.profile_idc, s.level_idc / 30.0, s.chroma_format_idc,
                          s.bit_depth_luma, s.bit_depth_chroma, s.ctb_log2);
            e.detail = buf;
            sps_list.push_back(e);
        }
        for (int i = 0; i < 64; ++i) {
            if (!haspps265[i]) continue;
            PsEntry e;
            e.id = i;
            e.count = 1;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "sps=%d dep_slices=%d extra_hdr_bits=%d",
                          pps265[i].sps_id, pps265[i].dependent_slice_segments_enabled ? 1 : 0,
                          pps265[i].num_extra_slice_header_bits);
            e.detail = buf;
            pps_list.push_back(e);
        }
        if (sps_list.empty()) {
            warnings.push_back("no H.265 SPS found");
        } else {
            bool any_fps = false;
            for (const auto& e : sps_list) if (e.fps > 0) any_fps = true;
            if (!any_fps) warnings.push_back("no timing info in VPS or SPS VUI, fps unknown");
        }
    }
    (void)hasvps265;

    if (res_changes)
        warnings.push_back(fmt_u(res_changes) + " parameter set change(s): " + res_change_desc);

    // ---------------------------------------------------------------- pass 2: 统计 + 帧
    for (const auto& u : table.nals) {
        per_type[u.type].count += 1;
        per_type[u.type].bytes += u.size;
    }

    uint64_t frame_start_nal = 0;
    uint64_t frame_bytes = 0;
    uint32_t frame_nals = 0;
    bool     frame_open = false;
    bool     frame_has_slice = false;
    FrameRow cur{};

    uint64_t frame_seq = 0;      // 已关闭的帧数 == 当前帧序号
    uint64_t idr_seq = 0;
    bool     have_idr = false;

    auto close_frame = [&]() {
        if (!frame_open || !frame_has_slice) return;
        cur.nal_idx = frame_start_nal;
        cur.bytes = frame_bytes;
        cur.nal_count = frame_nals;
        if (cur.type == 'I') ++i_frames;
        else if (cur.type == 'P' || cur.type == 'S') ++p_frames;
        else if (cur.type == 'B') ++b_frames;
        else ++other_frames;
        if (frames.size() < kMaxFrameRows) frames.push_back(cur);
        else ++frame_truncated;
        ++frame_seq;
    };

    auto open_frame = [&](size_t i) {
        frame_open = true;
        frame_start_nal = i;
        frame_bytes = 0;
        frame_nals = 0;
        cur = FrameRow{};
        frame_has_slice = false;
    };

    // ---------------------------------------------------------- 并行预解析
    // 每个 slice header 的解析互相独立（只读 SPS/PPS），先并行算出来，
    // 再串行按 first_slice 切 AU —— 大流上这一段能省掉一半以上的时间
    struct SlicePre {
        uint8_t first_slice = 0;
        char    type = 0;
        int32_t frame_num = -1;
        int32_t poc = -1;
    };
    std::vector<SlicePre> pre(table.nals.size());

    if (codec == Codec::H264 || codec == Codec::H265) {
        const size_t total = table.nals.size();
        int nth = static_cast<int>(std::thread::hardware_concurrency());
        if (nth <= 0) nth = 1;
        if (nth > 8) nth = 8;
        if (total < 30000) nth = 1;          // 小流起线程反而亏

        auto work = [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const NalUnit& u = table.nals[i];
                if (!is_vcl(codec, u.type)) continue;
                const uint8_t* p = d + u.off;
                SlicePre& sp = pre[i];

                if (codec == Codec::H264) {
                    const int pps_id = peek_h264_pps_id(p, u.size);
                    H264Slice si;
                    if (pps_id >= 0 && pps_id < 256 && haspps264[pps_id]) {
                        const H264Pps& ps = pps264[pps_id];
                        const int sid = ps.sps_id;
                        if (sid >= 0 && sid < 32 && has264[sid] &&
                            parse_h264_slice(p, u.size, sps264[sid], ps, si)) {
                            sp.first_slice = (si.first_mb_in_slice == 0) ? 1 : 0;
                            const int t = si.slice_type % 5;
                            char ft = (t == 2 || t == 4) ? 'I' : (t == 1 ? 'B' : (t == 3 ? 'S' : 'P'));
                            if (u.type == 5) ft = 'I';
                            sp.type = ft;
                            sp.frame_num = si.frame_num;
                            sp.poc = si.poc_lsb;
                        }
                    }
                } else {
                    bool first_seg = true;
                    const int pps_id = peek_h265_pps_id(p, u.size, h265_is_irap(u.type), first_seg);
                    sp.first_slice = first_seg ? 1 : 0;
                    H265Slice si;
                    if (pps_id >= 0 && pps_id < 64 && haspps265[pps_id]) {
                        const H265Pps& ps = pps265[pps_id];
                        const int sid = ps.sps_id;
                        if (sid >= 0 && sid < 16 && has265[sid] &&
                            parse_h265_slice(p, u.size, sps265[sid], ps, si)) {
                            sp.first_slice = si.first_slice_segment ? 1 : 0;
                            sp.type = (si.slice_type == 2) ? 'I' : (si.slice_type == 0 ? 'B' : 'P');
                            sp.poc = si.poc_lsb;
                        }
                    }
                    if (h265_is_irap(u.type)) sp.type = 'I';
                }
            }
        };

        if (nth <= 1) {
            work(0, total);
        } else {
            const size_t chunk = (total + static_cast<size_t>(nth) - 1) / static_cast<size_t>(nth);
            std::vector<std::thread> pool;
            pool.reserve(static_cast<size_t>(nth));
            for (int t = 0; t < nth; ++t) {
                const size_t begin = static_cast<size_t>(t) * chunk;
                const size_t end = std::min(total, begin + chunk);
                if (begin >= end) break;
                pool.emplace_back(work, begin, end);
            }
            for (auto& th : pool) th.join();
        }
    }

    for (size_t i = 0; i < table.nals.size(); ++i) {
        const NalUnit& u = table.nals[i];
        const bool vcl = is_vcl(codec, u.type);

        if (!vcl) {
            // 非 VCL（AUD/SPS/PPS/SEI）出现在 slice 之后 → 上一个 AU 结束
            if (frame_open && frame_has_slice) {
                close_frame();
                frame_open = false;
            }
            if (!frame_open) open_frame(i);
            frame_bytes += u.size;
            ++frame_nals;
            continue;
        }

        // 用并行阶段算好的 slice 信息，这里只做 AU 切分
        const SlicePre& sp = pre[i];
        const bool first_slice = sp.first_slice != 0;
        const char ftype = sp.type;
        const int  fnum = sp.frame_num;
        const int  fpoc = sp.poc;

        if (!frame_open) {
            open_frame(i);
        } else if (first_slice && frame_has_slice) {
            close_frame();
            open_frame(i);
        }

        if (!frame_has_slice) {
            cur.type = ftype;
            cur.frame_num = fnum;
            cur.poc = fpoc;

            const bool idr_here = (codec == Codec::H264) ? (u.type == 5) : h265_is_irap(u.type);
            if (idr_here) {
                if (have_idr) {
                    const uint64_t g = frame_seq - idr_seq;
                    gop_sum += g;
                    ++gop_cnt;
                    if (gop_cnt == 1 || g < gop_min) gop_min = g;
                    if (g > gop_max) gop_max = g;
                }
                idr_seq = frame_seq;
                have_idr = true;
            }
        }

        frame_bytes += u.size;
        ++frame_nals;
        frame_has_slice = true;
    }
    close_frame();

    // ---------------------------------------------------------------- 帧连续性
    {
        if (codec == Codec::H264 && frames.size() > 8) {
            // H.264 有 frame_num：正常逐帧 +1，B 帧复用后一个参考帧的值所以允许重复。
            // 跳 >= 2 就是中间丢了帧。比 POC 可靠 —— POC 位数不足时会在 GOP 内回绕，
            // 回绕后的重复值会把缺口掩盖掉（x264 60 帧 GOP 只给 6 bit 就会这样）。
            int max_fn = 1 << 16;
            for (int i = 0; i < 32; ++i)
                if (has264[i]) { max_fn = 1 << sps264[i].log2_max_frame_num; break; }

            int prev = -1;
            for (size_t i = 0; i < frames.size(); ++i) {
                const FrameRow& f = frames[i];
                if (f.frame_num < 0) continue;
                if (f.type == 'I') { prev = f.frame_num; continue; }   // IDR 重置
                if (prev >= 0) {
                    int d = f.frame_num - prev;
                    if (d < 0) d += max_fn;                           // frame_num 回绕
                    if (d > 1 && d < max_fn / 2) {
                        ++frame_gaps;
                        if (gap_frames.size() < 32) gap_frames.push_back(static_cast<uint32_t>(i));
                    }
                }
                prev = f.frame_num;
            }
            seq_step = 1;
            if (frame_gaps)
                warnings.push_back(fmt_u(frame_gaps) + " frame gap(s) detected via frame_num");
        } else if (codec == Codec::H265 && frames.size() > 8) {
            // H.265 没有 frame_num，只能按 GOP 分组、POC 排序后看步长
            int poc_bits = 0;
            for (int i = 0; i < 16; ++i)
                if (has265[i]) { poc_bits = sps265[i].log2_max_poc_lsb; break; }

            if (poc_bits > 0 && poc_bits <= 16) {
                const int lsb_max = 1 << poc_bits;
                const int wrap_guard = lsb_max / 2;
                auto for_each_gop = [&](auto&& fn) {
                    size_t start = 0;
                    for (size_t i = 0; i <= frames.size(); ++i) {
                        const bool boundary = (i == frames.size()) ||
                                              (i > start && frames[i].type == 'I');
                        if (!boundary) continue;
                        fn(start, i);
                        start = i;
                    }
                };
                auto sorted_pocs = [&](size_t s, size_t e) {
                    std::vector<int> v;
                    v.reserve(e - s);
                    for (size_t k = s; k < e; ++k)
                        if (frames[k].poc >= 0) v.push_back(frames[k].poc);
                    std::sort(v.begin(), v.end());
                    return v;
                };

                std::map<int, int> hist;
                for_each_gop([&](size_t s, size_t e) {
                    const std::vector<int> v = sorted_pocs(s, e);
                    for (size_t k = 1; k < v.size(); ++k) {
                        const int d = v[k] - v[k - 1];
                        if (d <= 0 || d > wrap_guard) continue;
                        ++hist[d];
                    }
                });
                int mode = 0, best = 0;
                for (const auto& kv : hist)
                    if (kv.second > best) { best = kv.second; mode = kv.first; }

                if (best > 0) {
                    seq_step = static_cast<uint64_t>(mode);
                    for_each_gop([&](size_t s, size_t e) {
                        const std::vector<int> v = sorted_pocs(s, e);
                        for (size_t k = 1; k < v.size(); ++k) {
                            const int d = v[k] - v[k - 1];
                            if (d <= 0 || d > wrap_guard) continue;
                            if (d != mode) {
                                ++frame_gaps;
                                if (gap_frames.size() < 32) {
                                    for (size_t j = s; j < e; ++j)
                                        if (frames[j].poc == v[k]) {
                                            gap_frames.push_back(static_cast<uint32_t>(j));
                                            break;
                                        }
                                }
                            }
                        }
                    });
                    if (frame_gaps)
                        warnings.push_back(fmt_u(frame_gaps) + " POC gap(s) detected");
                }
            }
        }
    }

    if (!have_idr && !frames.empty())
        warnings.push_back("no IDR/IRAP found in stream");
    if (sps_list.empty())
        warnings.push_back("no SPS found, slice headers were not parsed");

    // 超大 NAL
    uint64_t huge = 0;
    uint32_t max_nal = 0;
    for (const auto& u : table.nals) {
        if (u.size > max_nal) max_nal = u.size;
        if (u.size > (4u << 20)) ++huge;
    }
    if (huge)
        warnings.push_back(fmt_u(huge) + " NAL units larger than 4 MiB (max " + fmt_size(max_nal) +
                           "), check for broken emulation prevention or huge SEI");

    return true;
}

void Analysis::print(std::FILE* f) const {
    std::fprintf(f, "===============================================================================\n");
    std::fprintf(f, " File      : %s\n", opt.path.c_str());
    std::fprintf(f, " Size      : %s (%s bytes)\n", fmt_size(static_cast<double>(file_size)).c_str(),
                 fmt_u(file_size).c_str());
    std::fprintf(f, " Container : %s\n", container_name(container));
    if (container != Container::Raw)
        std::fprintf(f, " Stream    : %s elementary stream extracted\n",
                     fmt_size(static_cast<double>(base_size)).c_str());
    std::fprintf(f, " Codec     : %s\n", codec_name(codec));
    if (table.format == StreamFormat::Avcc)
        std::fprintf(f, " Format    : %s, length field %d bytes\n", format_name(table.format),
                     table.avcc_length_size);
    else
        std::fprintf(f, " Format    : %s\n", format_name(table.format));
    std::fprintf(f, " NAL units : %s\n", fmt_u(table.nals.size()).c_str());
    {
        double mb = static_cast<double>(file_size) / (1024.0 * 1024.0);
        double tput = table.scan_ms > 0 ? mb / (table.scan_ms / 1000.0) : 0.0;
        std::fprintf(f, " Scan      : %.1f ms  (%.0f MiB/s)\n", table.scan_ms, tput);
    }
    {
        std::fprintf(f, " Memory    : private commit %s   index %s   frames %s\n",
                     fmt_size(static_cast<double>(peak_private_bytes())).c_str(),
                     fmt_size(static_cast<double>(table.nals.size() * sizeof(NalUnit))).c_str(),
                     fmt_size(static_cast<double>(frames.size() * sizeof(FrameRow))).c_str());
    }

    // 类型分布
    std::fprintf(f, "-------------------------------------------------------------------------------\n");
    std::fprintf(f, " %-4s %-16s %12s %16s %8s\n", "type", "name", "count", "bytes", "share");
    for (const auto& kv : per_type) {
        double share = file_size ? 100.0 * static_cast<double>(kv.second.bytes) / static_cast<double>(file_size) : 0.0;
        std::fprintf(f, " %-4d %-16s %12s %16s %7.1f%%\n", kv.first, nal_name(codec, kv.first),
                     fmt_u(kv.second.count).c_str(), fmt_u(kv.second.bytes).c_str(), share);
    }

    // 参数集
    if (!sps_list.empty() || !pps_list.empty()) {
        std::fprintf(f, "-------------------------------------------------------------------------------\n");
        std::fprintf(f, " Parameter sets\n");
        for (const auto& e : sps_list)
            std::fprintf(f, "  SPS#%-2d  %dx%d  %s  x%d\n", e.id, e.width, e.height, e.detail.c_str(), e.count);
        for (const auto& e : pps_list)
            std::fprintf(f, "  PPS#%-2d  %s\n", e.id, e.detail.c_str());
    }

    // SEI
    if (!sei_list.empty()) {
        std::fprintf(f, "-------------------------------------------------------------------------------\n");
        std::fprintf(f, " SEI payloads\n");
        for (const auto& e : sei_list) {
            std::fprintf(f, "  type %-4d %-34s x%-7llu %s\n", e.type, e.name.c_str(),
                         static_cast<unsigned long long>(e.count),
                         fmt_size(static_cast<double>(e.bytes)).c_str());
            if (!e.sample.empty()) std::fprintf(f, "        %s\n", e.sample.c_str());
        }
    }

    // 帧统计
    if (!frames.empty() || frame_truncated) {
        uint64_t total = i_frames + p_frames + b_frames + other_frames + frame_truncated;
        double avg = total ? static_cast<double>(file_size) / static_cast<double>(total) : 0.0;
        std::fprintf(f, "-------------------------------------------------------------------------------\n");
        std::fprintf(f, " Frames    : %s   I=%s P=%s B=%s other=%s\n", fmt_u(total).c_str(),
                     fmt_u(i_frames).c_str(), fmt_u(p_frames).c_str(), fmt_u(b_frames).c_str(),
                     fmt_u(other_frames).c_str());
        std::fprintf(f, " Avg size  : %s\n", fmt_size(avg).c_str());
        if (gop_cnt)
            std::fprintf(f, " GOP       : min %s  avg %.1f  max %s  (measured %s GOPs)\n",
                         fmt_u(gop_min).c_str(), static_cast<double>(gop_sum) / static_cast<double>(gop_cnt),
                         fmt_u(gop_max).c_str(), fmt_u(gop_cnt).c_str());
        if (seq_step) {
            if (frame_gaps)
                std::fprintf(f, " Continuity: %s gap(s) detected (normal step %llu)\n",
                             fmt_u(frame_gaps).c_str(),
                             static_cast<unsigned long long>(seq_step));
            else
                std::fprintf(f, " Continuity: continuous (step %llu)\n",
                             static_cast<unsigned long long>(seq_step));
        }
        double fps = !sps_list.empty() ? sps_list[0].fps : 0.0;
        if (fps > 0) {
            double seconds = static_cast<double>(total) / fps;
            double kbps = seconds > 0 ? static_cast<double>(file_size) * 8.0 / seconds / 1000.0 : 0.0;
            std::fprintf(f, " Duration  : %.2f s @ %.3f fps   avg bitrate %.0f kbps\n", seconds, fps, kbps);
        }
    }

    // 帧大小分布
    if (frames.size() > 8) {
        static const char* kBucket[] = {"<1KiB", "1-4KiB", "4-16KiB", "16-64KiB",
                                        "64-256KiB", "256K-1M", "1-4MiB", ">4MiB"};
        uint64_t cnt[8] = {0};
        for (const auto& fr : frames) {
            uint32_t s = static_cast<uint32_t>(fr.bytes);
            int b = s < 1024 ? 0 : s < 4096 ? 1 : s < 16384 ? 2 : s < 65536 ? 3
                  : s < 262144 ? 4 : s < 1048576 ? 5 : s < 4194304 ? 6 : 7;
            ++cnt[b];
        }
        uint64_t mx = 0;
        for (uint64_t c : cnt) mx = std::max(mx, c);
        std::fprintf(f, "-------------------------------------------------------------------------------\n");
        std::fprintf(f, " Frame size distribution\n");
        for (int i = 0; i < 8; ++i) {
            int bar = mx ? static_cast<int>(40.0 * static_cast<double>(cnt[i]) / static_cast<double>(mx)) : 0;
            std::string s(static_cast<size_t>(bar), '#');
            std::fprintf(f, "  %-10s %10s |%s\n", kBucket[i], fmt_u(cnt[i]).c_str(), s.c_str());
        }
    }

    if (!warnings.empty()) {
        std::fprintf(f, "-------------------------------------------------------------------------------\n");
        std::fprintf(f, " Warnings\n");
        for (const auto& w : warnings) std::fprintf(f, "  ! %s\n", w.c_str());
    }
    std::fprintf(f, "===============================================================================\n");
}

bool Analysis::write_csv(const std::string& path) const {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fprintf(f, "idx,offset,size,type,type_name\n");
    for (size_t i = 0; i < table.nals.size(); ++i) {
        const NalUnit& u = table.nals[i];
        std::fprintf(f, "%zu,%" PRIu64 ",%u,%u,%s\n", i, u.off, u.size,
                     static_cast<unsigned>(u.type), nal_name(codec, u.type));
    }
    std::fclose(f);
    return true;
}

int diff_analysis(const Analysis& a, const Analysis& b, std::FILE* f, int head) {    auto base = [](const std::string& p) {
        const size_t i = p.find_last_of("/\\");
        return (i == std::string::npos) ? p : p.substr(i + 1);
    };
    auto row = [f](const char* label, const std::string& va, const std::string& vb) {
        std::fprintf(f, " %-13s %-32s %-32s%s\n", label, va.c_str(), vb.c_str(),
                     va == vb ? "" : "   <-- diff");
    };
    auto frame_stats = [](const Analysis& x, char* buf, size_t n) {
        std::snprintf(buf, n, "I %llu  P %llu  B %llu",
                      static_cast<unsigned long long>(x.i_frames),
                      static_cast<unsigned long long>(x.p_frames),
                      static_cast<unsigned long long>(x.b_frames));
    };
    auto gop_avg = [](const Analysis& x, char* buf, size_t n) {
        if (x.gop_cnt)
            std::snprintf(buf, n, "%.1f (%llu GOPs)", static_cast<double>(x.gop_sum) / static_cast<double>(x.gop_cnt),
                          static_cast<unsigned long long>(x.gop_cnt));
        else
            std::snprintf(buf, n, "n/a");
    };

    std::fprintf(f, "===============================================================================\n");
    std::fprintf(f, " %-13s %-32s %-32s\n", "", "A", "B");
    row("file", base(a.opt.path), base(b.opt.path));
    row("codec", codec_name(a.codec), codec_name(b.codec));
    row("format", format_name(a.table.format), format_name(b.table.format));
    row("size", fmt_u(a.file_size), fmt_u(b.file_size));

    char va[64], vb[64];
    const int aw = a.sps_list.empty() ? 0 : a.sps_list[0].width;
    const int ah = a.sps_list.empty() ? 0 : a.sps_list[0].height;
    const int bw = b.sps_list.empty() ? 0 : b.sps_list[0].width;
    const int bh = b.sps_list.empty() ? 0 : b.sps_list[0].height;
    std::snprintf(va, sizeof(va), "%dx%d", aw, ah);
    std::snprintf(vb, sizeof(vb), "%dx%d", bw, bh);
    row("resolution", va, vb);

    const double afps = a.sps_list.empty() ? 0.0 : a.sps_list[0].fps;
    const double bfps = b.sps_list.empty() ? 0.0 : b.sps_list[0].fps;
    std::snprintf(va, sizeof(va), "%.3f", afps);
    std::snprintf(vb, sizeof(vb), "%.3f", bfps);
    row("fps", va, vb);

    row("NAL units", fmt_u(a.table.nals.size()), fmt_u(b.table.nals.size()));

    const uint64_t af = a.i_frames + a.p_frames + a.b_frames + a.other_frames;
    const uint64_t bf = b.i_frames + b.p_frames + b.b_frames + b.other_frames;
    row("frames", fmt_u(af), fmt_u(bf));
    frame_stats(a, va, sizeof(va));
    frame_stats(b, vb, sizeof(vb));
    row("I/P/B", va, vb);
    gop_avg(a, va, sizeof(va));
    gop_avg(b, vb, sizeof(vb));
    row("GOP avg", va, vb);

    // 逐帧比较
    const size_t n = std::min(a.frames.size(), b.frames.size());
    size_t ndiff = 0, first_diff = static_cast<size_t>(-1);
    for (size_t i = 0; i < n; ++i) {
        if (a.frames[i].type != b.frames[i].type || a.frames[i].bytes != b.frames[i].bytes) {
            if (first_diff == static_cast<size_t>(-1)) first_diff = i;
            ++ndiff;
        }
    }

    std::fprintf(f, "-------------------------------------------------------------------------------\n");
    if (n == 0) {
        std::fprintf(f, " no frame data to compare\n");
    } else if (ndiff == 0 && a.frames.size() == b.frames.size()) {
        std::fprintf(f, " frame sequence identical (%zu frames)\n", n);
    } else {
        std::fprintf(f, " first difference at frame %zu\n", first_diff);
        std::fprintf(f, " %-7s %-18s %-18s %s\n", "frame", "A", "B", "delta");
        int shown = 0;
        for (size_t i = 0; i < n && shown < head; ++i) {
            const FrameRow& fa = a.frames[i];
            const FrameRow& fb = b.frames[i];
            if (fa.type == fb.type && fa.bytes == fb.bytes) continue;
            char la[48], lb[48];
            std::snprintf(la, sizeof(la), "%c %s", fa.type, fmt_size(static_cast<double>(fa.bytes)).c_str());
            std::snprintf(lb, sizeof(lb), "%c %s", fb.type, fmt_size(static_cast<double>(fb.bytes)).c_str());
            const double pct = fa.bytes
                ? 100.0 * static_cast<double>(static_cast<int64_t>(fb.bytes) - static_cast<int64_t>(fa.bytes)) /
                      static_cast<double>(fa.bytes)
                : 0.0;
            std::fprintf(f, " %-7zu %-18s %-18s %+.1f%%\n", i, la, lb, pct);
            ++shown;
        }
        if (ndiff > static_cast<size_t>(shown))
            std::fprintf(f, " ... %zu more differing frames\n", ndiff - static_cast<size_t>(shown));
        std::fprintf(f, " %zu / %zu frames identical, %zu differ\n", n - ndiff, n, ndiff);
        if (a.frames.size() != b.frames.size())
            std::fprintf(f, " frame count differs: %zu vs %zu\n", a.frames.size(), b.frames.size());
    }
    std::fprintf(f, "===============================================================================\n");
    return static_cast<int>(ndiff);
}

bool export_frame(const Analysis& an, size_t idx, const std::string& utf8_path, std::string& err) {
    if (idx >= an.frames.size()) { err = "frame index out of range"; return false; }
    const FrameRow& fr = an.frames[idx];

    std::FILE* f = open_write_utf8(utf8_path);
    if (!f) { err = "cannot create output file"; return false; }

    static const uint8_t sc[4] = {0x00, 0x00, 0x00, 0x01};
    bool ok = true;
    for (uint32_t k = 0; k < fr.nal_count; ++k) {
        const size_t ni = static_cast<size_t>(fr.nal_idx) + k;
        if (ni >= an.table.nals.size()) break;
        const NalUnit& u = an.table.nals[ni];
        if (std::fwrite(sc, 1, 4, f) != 4) { ok = false; break; }
        if (std::fwrite(an.base + u.off, 1, u.size, f) != u.size) { ok = false; break; }
    }
    if (std::fclose(f) != 0) ok = false;
    if (!ok) err = "write failed";
    return ok;
}

} // namespace esx
