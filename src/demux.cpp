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

} // namespace esx
