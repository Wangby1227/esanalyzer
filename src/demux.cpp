#include "demux.hpp"

#include <algorithm>
#include <cstring>

namespace esx {
namespace {

inline uint32_t be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}
inline uint64_t be64(const uint8_t* p) {
    return (static_cast<uint64_t>(be32(p)) << 32) | be32(p + 4);
}
inline uint32_t fourcc(const char* s) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(s[0])) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 8) |
           static_cast<uint8_t>(s[3]);
}

struct Box {
    uint32_t type = 0;
    const uint8_t* p = nullptr;
    uint64_t size = 0;
};

bool next_box(const uint8_t*& cur, const uint8_t* end, Box& b) {
    if (end - cur < 8) return false;
    uint64_t size = be32(cur);
    b.type = be32(cur + 4);
    uint64_t hdr = 8;
    if (size == 1) {
        if (end - cur < 16) return false;
        size = be64(cur + 8);
        hdr = 16;
    } else if (size == 0) {
        size = static_cast<uint64_t>(end - cur);
    }
    if (size < hdr || static_cast<uint64_t>(end - cur) < size) return false;
    b.p = cur + hdr;
    b.size = size - hdr;
    cur += size;
    return true;
}

bool find_box(const uint8_t* p, const uint8_t* end, uint32_t type, Box& out) {
    while (p < end) {
        Box b;
        if (!next_box(p, end, b)) return false;
        if (b.type == type) { out = b; return true; }
    }
    return false;
}

bool find_path(const uint8_t* p, const uint8_t* end, const uint32_t* path, int n, Box& out) {
    const uint8_t* q = p;
    const uint8_t* e = end;
    Box cur{};
    for (int i = 0; i < n; ++i) {
        if (!find_box(q, e, path[i], cur)) return false;
        q = cur.p;
        e = cur.p + cur.size;
    }
    out = cur;
    return true;
}

} // namespace

const char* container_name(Container c) {
    switch (c) {
        case Container::Mp4:    return "MP4 / ISO-BMFF";
        case Container::MpegTs: return "MPEG-TS";
        case Container::Matroska: return "Matroska";
        case Container::MpegPs: return "MPEG-PS";
        default: return "raw elementary stream";
    }
}

Container probe_container(const uint8_t* d, size_t n) {
    if (!d || n < 12) return Container::Raw;
    const uint32_t t = be32(d + 4);
    if (t == fourcc("ftyp") || t == fourcc("moov") || t == fourcc("mdat") ||
        t == fourcc("styp") || t == fourcc("wide"))
        return Container::Mp4;
    if (d[0] == 0x47 && n >= 189 && d[188] == 0x47) return Container::MpegTs;
    if (d[0] == 0x1A && d[1] == 0x45 && d[2] == 0xDF && d[3] == 0xA3)
        return Container::Matroska;
    // MPEG-PS：pack header 00 00 01 BA，或者直接以视频 PES(0xE0-0xEF) 开头。
    // 后者不会和裸流混淆——0xE0 起头的 NAL 的 forbidden_zero_bit 是 1，本来就非法
    if (d[0] == 0x00 && d[1] == 0x00 && d[2] == 0x01) {
        const uint8_t sid = d[3];
        if (sid == 0xBA) return Container::MpegPs;
        if (sid >= 0xE0 && sid <= 0xEF && n >= 9 && (d[6] & 0xC0) == 0x80)
            return Container::MpegPs;
    }
    return Container::Raw;
}

// ---------------------------------------------------------------------- MP4
bool demux_mp4(const uint8_t* d, size_t n, NalTable& out, Codec& codec, std::string& err) {
    codec = Codec::Unknown;
    const uint8_t* file_end = d + n;

    Box moov;
    if (!find_box(d, file_end, fourcc("moov"), moov)) { err = "moov box not found"; return false; }

    // 找 handler_type == 'vide' 的 trak
    Box stbl{};
    bool found = false;
    {
        const uint8_t* p = moov.p;
        const uint8_t* end = moov.p + moov.size;
        while (p < end) {
            Box b;
            if (!next_box(p, end, b)) break;
            if (b.type != fourcc("trak")) continue;

            const uint32_t hdlr_path[] = {fourcc("mdia"), fourcc("hdlr")};
            Box hdlr;
            if (!find_path(b.p, b.p + b.size, hdlr_path, 2, hdlr)) continue;
            if (hdlr.size < 12) continue;
            if (be32(hdlr.p + 8) != fourcc("vide")) continue;

            const uint32_t stbl_path[] = {fourcc("mdia"), fourcc("minf"), fourcc("stbl")};
            Box sb;
            if (!find_path(b.p, b.p + b.size, stbl_path, 3, sb)) continue;
            stbl = sb;
            found = true;
            break;
        }
    }
    if (!found) { err = "no video track found"; return false; }

    // ---- stsd：拿 avcC / hvcC ----
    Box stsd;
    if (!find_box(stbl.p, stbl.p + stbl.size, fourcc("stsd"), stsd) || stsd.size < 8) {
        err = "stsd missing";
        return false;
    }
    const uint8_t* se = stsd.p + 8;                    // 第一个 sample entry
    const uint8_t* stsd_end = stsd.p + stsd.size;
    if (stsd_end - se < 8) { err = "bad sample entry"; return false; }
    const uint64_t se_size = be32(se);
    if (se_size < 86 || static_cast<uint64_t>(stsd_end - se) < se_size) {
        err = "bad visual sample entry";
        return false;
    }
    const uint8_t* child = se + 8 + 78;                // 跳过 VisualSampleEntry 固定部分
    const uint8_t* child_end = se + se_size;

    int length_size = 4;
    const uint8_t* sps_data = nullptr;
    uint32_t sps_len = 0;
    const uint8_t* pps_data = nullptr;
    uint32_t pps_len = 0;
    const uint8_t* vps_data = nullptr;
    uint32_t vps_len = 0;

    Box cfg;
    if (find_box(child, child_end, fourcc("avcC"), cfg) && cfg.size >= 7) {
        codec = Codec::H264;
        length_size = (cfg.p[4] & 0x03) + 1;
        const int num_sps = cfg.p[5] & 0x1F;
        size_t q = 6;
        for (int i = 0; i < num_sps && q + 2 <= cfg.size; ++i) {
            const uint32_t len = (cfg.p[q] << 8) | cfg.p[q + 1];
            q += 2;
            if (q + len > cfg.size) break;
            if (!sps_data) { sps_data = cfg.p + q; sps_len = len; }
            q += len;
        }
        if (q < cfg.size) {
            const int num_pps = cfg.p[q++];
            for (int i = 0; i < num_pps && q + 2 <= cfg.size; ++i) {
                const uint32_t len = (cfg.p[q] << 8) | cfg.p[q + 1];
                q += 2;
                if (q + len > cfg.size) break;
                if (!pps_data) { pps_data = cfg.p + q; pps_len = len; }
                q += len;
            }
        }
    } else if (find_box(child, child_end, fourcc("hvcC"), cfg) && cfg.size >= 23) {
        codec = Codec::H265;
        length_size = (cfg.p[21] & 0x03) + 1;
        const int num_arrays = cfg.p[22];
        size_t q = 23;
        for (int i = 0; i < num_arrays && q + 3 <= cfg.size; ++i) {
            const int nal_type = cfg.p[q] & 0x3F;
            const int num = (cfg.p[q + 1] << 8) | cfg.p[q + 2];
            q += 3;
            for (int j = 0; j < num && q + 2 <= cfg.size; ++j) {
                const uint32_t len = (cfg.p[q] << 8) | cfg.p[q + 1];
                q += 2;
                if (q + len > cfg.size) break;
                if (nal_type == 32 && !vps_data) { vps_data = cfg.p + q; vps_len = len; }
                else if (nal_type == 33 && !sps_data) { sps_data = cfg.p + q; sps_len = len; }
                else if (nal_type == 34 && !pps_data) { pps_data = cfg.p + q; pps_len = len; }
                q += len;
            }
        }
    } else {
        err = "unsupported codec in MP4 (need avcC / hvcC)";
        return false;
    }

    auto add_virtual = [&](const uint8_t* p, uint32_t len, int type, uint8_t h1) {
        if (!p || !len) return;
        NalUnit u{};
        u.off = static_cast<uint64_t>(p - d);
        u.size = len;
        u.type = static_cast<uint8_t>(type);
        u.h0 = p[0];
        u.h1 = h1;
        u.sc_len = 4;
        out.nals.push_back(u);
    };
    if (codec == Codec::H265) add_virtual(vps_data, vps_len, 32, vps_len > 1 ? vps_data[1] : 0);
    add_virtual(sps_data, sps_len, codec == Codec::H264 ? 7 : 33, sps_len > 1 ? sps_data[1] : 0);
    add_virtual(pps_data, pps_len, codec == Codec::H264 ? 8 : 34, pps_len > 1 ? pps_data[1] : 0);

    // ---- sample table ----
    Box stsz, stco, co64, stsc;
    if (!find_box(stbl.p, stbl.p + stbl.size, fourcc("stsz"), stsz) || stsz.size < 12) {
        err = "stsz missing";
        return false;
    }
    const bool has_co64 = find_box(stbl.p, stbl.p + stbl.size, fourcc("co64"), co64);
    const Box& co = has_co64 ? co64 : stco;
    if (!has_co64 && !find_box(stbl.p, stbl.p + stbl.size, fourcc("stco"), stco)) {
        err = "stco/co64 missing";
        return false;
    }
    if (!find_box(stbl.p, stbl.p + stbl.size, fourcc("stsc"), stsc) || stsc.size < 8) {
        err = "stsc missing";
        return false;
    }

    const uint32_t fixed_size = be32(stsz.p + 4);
    const uint32_t sample_count = be32(stsz.p + 8);
    std::vector<uint32_t> sizes(sample_count, 0);
    if (fixed_size) {
        std::fill(sizes.begin(), sizes.end(), fixed_size);
    } else {
        for (uint32_t i = 0; i < sample_count; ++i) {
            const size_t o = 12 + static_cast<size_t>(i) * 4;
            if (o + 4 > stsz.size) break;
            sizes[i] = be32(stsz.p + o);
        }
    }

    std::vector<uint64_t> chunk_off;
    {
        const uint32_t cnt = be32(co.p + 4);
        const int step = has_co64 ? 8 : 4;
        for (uint32_t i = 0; i < cnt; ++i) {
            const size_t o = 8 + static_cast<size_t>(i) * step;
            if (o + step > co.size) break;
            chunk_off.push_back(has_co64 ? be64(co.p + o) : be32(co.p + o));
        }
    }

    struct StscEnt { uint32_t first_chunk, spc; };
    std::vector<StscEnt> stsc_tab;
    {
        const uint32_t cnt = be32(stsc.p + 4);
        for (uint32_t i = 0; i < cnt; ++i) {
            const size_t o = 8 + static_cast<size_t>(i) * 12;
            if (o + 12 > stsc.size) break;
            stsc_tab.push_back({be32(stsc.p + o), be32(stsc.p + o + 4)});
        }
    }

    uint32_t si = 0;
    for (size_t ci = 0; ci < chunk_off.size() && si < sample_count; ++ci) {
        uint32_t spc = 1;
        for (const auto& e : stsc_tab)
            if (e.first_chunk <= ci + 1) spc = e.spc;
        uint64_t off = chunk_off[ci];
        for (uint32_t k = 0; k < spc && si < sample_count; ++k, ++si) {
            const uint32_t sz = sizes[si];
            if (off + sz > n) break;
            size_t q = static_cast<size_t>(off);
            const size_t qe = static_cast<size_t>(off) + sz;
            while (q + static_cast<size_t>(length_size) <= qe) {
                uint32_t nl = 0;
                for (int b = 0; b < length_size; ++b) nl = (nl << 8) | d[q + b];
                q += static_cast<size_t>(length_size);
                if (nl == 0 || q + nl > qe) break;
                NalUnit u{};
                u.off = q;
                u.size = nl;
                u.h0 = d[q];
                if (codec == Codec::H264) {
                    u.type = d[q] & 0x1F;
                } else {
                    if (nl < 2) break;
                    u.h1 = d[q + 1];
                    u.type = (d[q] >> 1) & 0x3F;
                }
                u.sc_len = static_cast<uint8_t>(length_size);
                out.nals.push_back(u);
                q += nl;
            }
            off += sz;
        }
    }

    if (out.nals.empty()) { err = "MP4 has no NAL units"; return false; }
    out.format = StreamFormat::Avcc;
    out.avcc_length_size = length_size;
    return true;
}

// ------------------------------------------------------------------ MPEG-TS
bool demux_ts(const uint8_t* d, size_t n, std::vector<uint8_t>& es, Codec& codec, std::string& err) {
    constexpr size_t kPkt = 188;
    if (n < kPkt * 2 || d[0] != 0x47) { err = "not a TS stream"; return false; }

    codec = Codec::Unknown;
    es.clear();
    es.reserve(n / 2 + 1024);

    int pmt_pid = -1;
    int video_pid = -1;
    int packets = 0;
    int bad_sync = 0;

    for (size_t off = 0; off + kPkt <= n; off += kPkt) {
        const uint8_t* p = d + off;
        if (p[0] != 0x47) { ++bad_sync; continue; }
        ++packets;

        const bool pusi = (p[1] & 0x40) != 0;
        const int pid = ((p[1] & 0x1F) << 8) | p[2];
        const int afc = (p[3] >> 4) & 0x03;
        if (!(afc & 0x01)) continue;                    // 没有 payload

        size_t payload = 4;
        if (afc & 0x02) payload += 1 + p[4];
        if (payload >= kPkt) continue;
        const uint8_t* q = p + payload;
        const uint8_t* qe = p + kPkt;

        if (pid == 0x1FFF) continue;                    // null packet

        if (pid == 0 && pusi && pmt_pid < 0) {
            const uint8_t* s = q + 1;                   // pointer_field
            if (s + 12 > qe || s[0] != 0x00) continue;
            const int sec_len = ((s[1] & 0x0F) << 8) | s[2];
            const uint8_t* prog = s + 8;
            const uint8_t* prog_end = s + 3 + sec_len - 4;
            while (prog + 4 <= prog_end && prog + 4 <= qe) {
                const uint16_t pnum = (prog[0] << 8) | prog[1];
                const int ppid = ((prog[2] & 0x1F) << 8) | prog[3];
                if (pnum != 0) { pmt_pid = ppid; break; }
                prog += 4;
            }
        } else if (pmt_pid > 0 && pid == pmt_pid && pusi) {
            const uint8_t* s = q + 1;
            if (s + 12 > qe || s[0] != 0x02) continue;
            const int sec_len = ((s[1] & 0x0F) << 8) | s[2];
            const int prog_info_len = ((s[10] & 0x0F) << 8) | s[11];
            const uint8_t* st = s + 12 + prog_info_len;
            const uint8_t* st_end = s + 3 + sec_len - 4;
            if (st_end > qe) st_end = qe;
            while (st + 5 <= st_end) {
                const int stype = st[0];
                const int epid = ((st[1] & 0x1F) << 8) | st[2];
                const int es_info_len = ((st[3] & 0x0F) << 8) | st[4];
                if (stype == 0x1B) { video_pid = epid; codec = Codec::H264; }
                else if (stype == 0x24) { video_pid = epid; codec = Codec::H265; }
                if (video_pid >= 0) break;
                st += 5 + es_info_len;
            }
        } else if (video_pid >= 0 && pid == video_pid) {
            if (pusi) {
                if (q + 9 > qe) continue;
                if (q[0] != 0 || q[1] != 0 || q[2] != 1) continue;   // PES start code
                const size_t hdr_len = q[8];
                const uint8_t* data = q + 9 + hdr_len;
                if (data < qe) es.insert(es.end(), data, qe);
            } else {
                es.insert(es.end(), q, qe);
            }
        }
    }

    if (codec == Codec::Unknown || video_pid < 0) { err = "no video stream in TS"; return false; }
    if (es.empty()) { err = "video PID has no payload"; return false; }
    (void)packets;
    (void)bad_sync;
    return true;
}

// ---------------------------------------------------------------- Matroska
namespace {

constexpr uint64_t ID_EBML          = 0x1A45DFA3ull;
constexpr uint64_t ID_SEGMENT       = 0x18538067ull;
constexpr uint64_t ID_TRACKS        = 0x1654AE6Bull;
constexpr uint64_t ID_TRACKENTRY    = 0xAEull;
constexpr uint64_t ID_TRACKNUM      = 0xD7ull;
constexpr uint64_t ID_TRACKTYPE     = 0x83ull;
constexpr uint64_t ID_CODECID       = 0x86ull;
constexpr uint64_t ID_CODECPRIVATE  = 0x63A2ull;
constexpr uint64_t ID_CLUSTER       = 0x1F43B675ull;
constexpr uint64_t ID_SIMPLEBLOCK   = 0xA3ull;
constexpr uint64_t ID_BLOCKGROUP    = 0xA0ull;
constexpr uint64_t ID_BLOCK         = 0xA1ull;

// EBML 变长整数：长度由首字节前导零个数决定。ID 保留 marker，长度去掉 marker
uint64_t ebml_vint(const uint8_t* p, size_t n, int* len, bool keep_marker) {
    *len = 0;
    if (!p || n == 0 || p[0] == 0) return 0;
    int l = 1;
    uint8_t mask = 0x80;
    while (l <= 8 && !(p[0] & mask)) { mask >>= 1; ++l; }
    if (l > 8) return 0;
    uint64_t v = keep_marker ? p[0] : static_cast<uint64_t>(p[0] & (mask - 1));
    for (int i = 1; i < l; ++i) {
        if (static_cast<size_t>(i) >= n) return 0;
        v = (v << 8) | p[i];
    }
    *len = l;
    return v;
}

struct Ebml {
    uint64_t id = 0;
    uint64_t size = 0;
    size_t   data = 0;
};

bool next_elem(const uint8_t* d, size_t limit, size_t& pos, Ebml& e) {
    if (pos >= limit) return false;
    int il = 0;
    const uint64_t id = ebml_vint(d + pos, limit - pos, &il, true);
    if (il == 0) return false;
    int sl = 0;
    const uint64_t size = ebml_vint(d + pos + il, limit - pos - il, &sl, false);
    if (sl == 0) return false;

    const size_t data = pos + static_cast<size_t>(il + sl);
    if (data > limit) return false;
    const uint64_t unknown = (1ull << (7 * sl)) - 1;   // 全 1 = 未知长度
    e.id = id;
    e.data = data;
    if (size == unknown) {
        e.size = limit - data;                          // 直播流常见：吃到父容器末尾
        pos = limit;
    } else {
        e.size = (size > limit - data) ? (limit - data) : size;
        pos = data + static_cast<size_t>(e.size);
    }
    return true;
}

uint64_t be_n(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v = (v << 8) | p[i];
    return v;
}

// SimpleBlock / Block 的负载是 AVCC 长度前缀的 NAL
void mkv_block_nals(const uint8_t* d, size_t blk_off, size_t blk_size, int track,
                    int length_size, Codec codec, NalTable& out, int& skipped_lacing) {
    if (blk_size < 4) return;
    int il = 0;
    const uint64_t tn = ebml_vint(d + blk_off, blk_size, &il, false);
    if (il == 0 || static_cast<int>(tn) != track) return;

    size_t p = blk_off + static_cast<size_t>(il) + 2;   // 跳过 track number 和 2 字节时码
    if (p >= blk_off + blk_size) return;
    const uint8_t flags = d[p++];
    if ((flags & 0x06) != 0) { ++skipped_lacing; return; }   // 带 lacing 的块先跳过

    const size_t end = blk_off + blk_size;
    while (p + static_cast<size_t>(length_size) <= end) {
        uint32_t nl = 0;
        for (int b = 0; b < length_size; ++b) nl = (nl << 8) | d[p + b];
        p += static_cast<size_t>(length_size);
        if (nl == 0 || p + nl > end) break;
        NalUnit u{};
        u.off = p;
        u.size = nl;
        u.h0 = d[p];
        if (codec == Codec::H264) {
            u.type = d[p] & 0x1F;
        } else {
            if (nl < 2) break;
            u.h1 = d[p + 1];
            u.type = (d[p] >> 1) & 0x3F;
        }
        u.sc_len = static_cast<uint8_t>(length_size);
        out.nals.push_back(u);
        p += nl;
    }
}

} // namespace

bool demux_matroska(const uint8_t* d, size_t n, NalTable& out, Codec& codec, std::string& err) {
    codec = Codec::Unknown;
    size_t pos = 0;
    Ebml e;

    if (!next_elem(d, n, pos, e) || e.id != ID_EBML) {
        err = "not an EBML/Matroska file";
        return false;
    }

    // 顶层找 Segment
    pos = e.data + static_cast<size_t>(e.size);
    Ebml seg{};
    bool have_seg = false;
    while (pos < n) {
        if (!next_elem(d, n, pos, e)) break;
        if (e.id == ID_SEGMENT) { seg = e; have_seg = true; break; }
    }
    if (!have_seg) { err = "Segment element not found"; return false; }

    const size_t seg_end = seg.data + static_cast<size_t>(seg.size);

    // 第一遍：找视频轨，取 CodecPrivate（avcC / hvcC）
    int track = -1;
    const uint8_t* cfg = nullptr;
    size_t cfg_len = 0;
    {
        size_t p = seg.data;
        while (p < seg_end && track < 0) {
            Ebml ch;
            if (!next_elem(d, seg_end, p, ch)) break;
            if (ch.id != ID_TRACKS) continue;

            size_t tp = ch.data;
            const size_t tend = ch.data + static_cast<size_t>(ch.size);
            while (tp < tend) {
                Ebml te;
                if (!next_elem(d, tend, tp, te)) break;
                if (te.id != ID_TRACKENTRY) continue;

                int tnum = -1, ttype = 0;
                Codec c = Codec::Unknown;
                const uint8_t* cp = nullptr;
                size_t cplen = 0;
                size_t fp = te.data;
                const size_t fend = te.data + static_cast<size_t>(te.size);
                while (fp < fend) {
                    Ebml f;
                    if (!next_elem(d, fend, fp, f)) break;
                    if (f.id == ID_TRACKNUM) {
                        tnum = static_cast<int>(be_n(d + f.data, static_cast<int>(f.size)));
                    } else if (f.id == ID_TRACKTYPE) {
                        ttype = static_cast<int>(be_n(d + f.data, static_cast<int>(f.size)));
                    } else if (f.id == ID_CODECID) {
                        const std::string idstr(reinterpret_cast<const char*>(d + f.data), static_cast<size_t>(f.size));
                        if (idstr == "V_MPEG4/ISO/AVC") c = Codec::H264;
                        else if (idstr == "V_MPEGH/ISO/HEVC") c = Codec::H265;
                    } else if (f.id == ID_CODECPRIVATE) {
                        cp = d + f.data;
                        cplen = static_cast<size_t>(f.size);
                    }
                }
                if (ttype == 1 && c != Codec::Unknown) {
                    track = tnum;
                    codec = c;
                    cfg = cp;
                    cfg_len = cplen;
                    break;
                }
            }
        }
    }
    if (track < 0) { err = "no H.264/H.265 video track in Matroska"; return false; }

    // 从 CodecPrivate 里取参数集，插到索引最前面
    int length_size = 4;
    if (cfg && cfg_len >= 7) {
        if (codec == Codec::H264) {
            length_size = (cfg[4] & 0x03) + 1;
            const int num_sps = cfg[5] & 0x1F;
            size_t q = 6;
            auto add = [&](const uint8_t* p, uint32_t len, int type) {
                if (!p || !len) return;
                NalUnit u{};
                u.off = static_cast<uint64_t>(p - d);
                u.size = len;
                u.type = static_cast<uint8_t>(type);
                u.h0 = p[0];
                u.h1 = len > 1 ? p[1] : 0;
                u.sc_len = 4;
                out.nals.push_back(u);
            };
            for (int i = 0; i < num_sps && q + 2 <= cfg_len; ++i) {
                const uint32_t len = (cfg[q] << 8) | cfg[q + 1];
                q += 2;
                if (q + len > cfg_len) break;
                add(cfg + q, len, 7);
                q += len;
            }
            if (q < cfg_len) {
                const int num_pps = cfg[q++];
                for (int i = 0; i < num_pps && q + 2 <= cfg_len; ++i) {
                    const uint32_t len = (cfg[q] << 8) | cfg[q + 1];
                    q += 2;
                    if (q + len > cfg_len) break;
                    add(cfg + q, len, 8);
                    q += len;
                }
            }
        } else if (cfg_len >= 23) {
            length_size = (cfg[21] & 0x03) + 1;
            const int num_arrays = cfg[22];
            size_t q = 23;
            for (int i = 0; i < num_arrays && q + 3 <= cfg_len; ++i) {
                const int nal_type = cfg[q] & 0x3F;
                const int num = (cfg[q + 1] << 8) | cfg[q + 2];
                q += 3;
                for (int j = 0; j < num && q + 2 <= cfg_len; ++j) {
                    const uint32_t len = (cfg[q] << 8) | cfg[q + 1];
                    q += 2;
                    if (q + len > cfg_len) break;
                    if (nal_type == 32 || nal_type == 33 || nal_type == 34) {
                        NalUnit u{};
                        u.off = static_cast<uint64_t>((cfg + q) - d);
                        u.size = len;
                        u.type = static_cast<uint8_t>(nal_type);
                        u.h0 = cfg[q];
                        u.h1 = len > 1 ? cfg[q + 1] : 0;
                        u.sc_len = 4;
                        out.nals.push_back(u);
                    }
                    q += len;
                }
            }
        }
    }

    // 第二遍：遍历 Cluster 里的块
    int skipped_lacing = 0;
    size_t p = seg.data;
    while (p < seg_end) {
        Ebml ch;
        if (!next_elem(d, seg_end, p, ch)) break;
        if (ch.id != ID_CLUSTER) continue;

        size_t cp = ch.data;
        const size_t cend = ch.data + static_cast<size_t>(ch.size);
        while (cp < cend) {
            Ebml blk;
            if (!next_elem(d, cend, cp, blk)) break;
            if (blk.id == ID_SIMPLEBLOCK) {
                mkv_block_nals(d, blk.data, static_cast<size_t>(blk.size), track,
                               length_size, codec, out, skipped_lacing);
            } else if (blk.id == ID_BLOCKGROUP) {
                size_t bp = blk.data;
                const size_t bend = blk.data + static_cast<size_t>(blk.size);
                while (bp < bend) {
                    Ebml b2;
                    if (!next_elem(d, bend, bp, b2)) break;
                    if (b2.id == ID_BLOCK)
                        mkv_block_nals(d, b2.data, static_cast<size_t>(b2.size), track,
                                       length_size, codec, out, skipped_lacing);
                }
            }
        }
    }

    if (out.nals.empty()) { err = "no video block in Matroska"; return false; }
    out.format = StreamFormat::Avcc;
    out.avcc_length_size = length_size;
    (void)skipped_lacing;
    return true;
}

// ---------------------------------------------------------------- MPEG-PS
namespace {

// 从拼好的 ES 头几个 start code 判断编码
Codec sniff_es_codec(const uint8_t* d, size_t n) {
    const size_t limit = std::min<size_t>(n, 256 * 1024);
    int h264 = 0, h265 = 0;
    for (size_t i = 0; i + 4 < limit; ++i) {
        if (d[i] != 0 || d[i + 1] != 0 || d[i + 2] != 1) continue;
        const uint8_t b = d[i + 3];
        const int t264 = b & 0x1F;
        if (t264 == 7 || t264 == 8) ++h264;                  // SPS / PPS
        const int t265 = (b >> 1) & 0x3F;
        if (t265 == 32 || t265 == 33 || t265 == 34) ++h265;  // VPS / SPS / PPS
        if (h264 || h265) break;
    }
    if (h265 > h264) return Codec::H265;
    if (h264 > h265) return Codec::H264;
    return Codec::Unknown;
}

} // namespace

bool demux_ps(const uint8_t* d, size_t n, std::vector<uint8_t>& es, Codec& codec, std::string& err) {
    codec = Codec::Unknown;
    es.clear();
    es.reserve(n / 2);

    size_t pos = 0;
    int video_pes = 0;

    while (pos + 6 <= n) {
        const void* hit = std::memchr(d + pos + 2, 0x01, n - pos - 2);
        if (!hit) break;
        const size_t at = static_cast<size_t>(static_cast<const uint8_t*>(hit) - d);
        if (at < 2 || d[at - 2] != 0 || d[at - 1] != 0) { pos = at + 1; continue; }

        pos = at - 2;
        const uint8_t sid = d[pos + 3];

        if (sid == 0xBA) {                          // pack header
            // MPEG-2 的 pack 是 14 字节（'01' 标记），MPEG-1 是 12 字节
            pos += ((d[pos + 4] & 0xC0) == 0x40) ? 14 : 12;
            continue;
        }
        if (sid == 0xB9) { pos += 4; continue; }    // program end
        if (sid == 0xBB || sid == 0xBE || sid == 0xBF) {   // system header / padding
            const size_t len = (d[pos + 4] << 8) | d[pos + 5];
            pos += 6 + len;
            continue;
        }

        // PES packet
        const size_t len = (d[pos + 4] << 8) | d[pos + 5];
        size_t hdr = 6;
        if (pos + 9 <= n && (d[pos + 6] & 0xC0) == 0x80) hdr = 9 + d[pos + 8];
        if (pos + hdr > n) break;

        size_t payload_end;
        if (len > 0) {
            payload_end = std::min(n, pos + 6 + len);
        } else {
            // 视频 PES 常写成"长度 0 = 到下一个包"。注意不能用普通 00 00 01 定位 ——
            // ES 里满都是起始码，只有 0xBA/0xB9/0xE0-0xEF 才是包边界
            payload_end = n;
            size_t scan = pos + hdr;
            while (scan + 4 <= n) {
                const void* h2 = std::memchr(d + scan + 2, 0x01, n - scan - 2);
                if (!h2) break;
                const size_t a2 = static_cast<size_t>(static_cast<const uint8_t*>(h2) - d);
                if (a2 >= 2 && d[a2 - 2] == 0 && d[a2 - 1] == 0) {
                    const uint8_t s2 = d[a2 + 1];
                    if (s2 == 0xBA || s2 == 0xB9 || (s2 >= 0xE0 && s2 <= 0xEF)) {
                        payload_end = a2 - 2;
                        break;
                    }
                }
                scan = a2 + 1;
            }
        }

        if (sid >= 0xE0 && sid <= 0xEF && payload_end > pos + hdr) {
            es.insert(es.end(), d + pos + hdr, d + payload_end);
            ++video_pes;
        }
        if (payload_end <= pos) { ++pos; continue; }   // 防死循环
        pos = payload_end;
    }

    if (video_pes == 0) { err = "no video PES packet found"; return false; }

    codec = sniff_es_codec(es.data(), es.size());
    if (codec == Codec::Unknown) { err = "video stream is not H.264/H.265"; return false; }
    return true;
}

} // namespace esx
