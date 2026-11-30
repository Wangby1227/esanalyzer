#include "sei.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace esx {
namespace {

std::string printable(const uint8_t* p, size_t n) {
    std::string s;
    s.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t c = p[i];
        if (c >= 32 && c < 127) s.push_back(static_cast<char>(c));
        else if (c == '\n' || c == '\r' || c == '\t') s.push_back(' ');
        else if (s.empty() || s.back() != '.') s.push_back('.');
    }
    // 合并连续的点，避免大段二进制撑爆界面
    std::string out;
    out.reserve(s.size());
    int dots = 0;
    for (char c : s) {
        if (c == '.') {
            if (++dots <= 2) out.push_back('.');
        } else {
            dots = 0;
            out.push_back(c);
        }
    }
    return out;
}

inline uint32_t rd16(const uint8_t* p) { return (static_cast<uint32_t>(p[0]) << 8) | p[1]; }
inline uint32_t rd32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

// mastering_display_colour_volume：3 组 primaries + 白点 + 最大/最小亮度
std::string mastering_display(const uint8_t* q, int size) {
    if (size < 24) return "truncated";
    const double k = 1.0 / 50000.0;
    const double r_x = rd16(q + 0) * k, r_y = rd16(q + 2) * k;
    const double g_x = rd16(q + 4) * k, g_y = rd16(q + 6) * k;
    const double b_x = rd16(q + 8) * k, b_y = rd16(q + 10) * k;
    const double w_x = rd16(q + 12) * k, w_y = rd16(q + 14) * k;
    const double max_lum = rd32(q + 16) / 10000.0;
    const double min_lum = rd32(q + 20) / 10000.0;

    char buf[320];
    std::snprintf(buf, sizeof(buf),
                  "R(%.4f,%.4f) G(%.4f,%.4f) B(%.4f,%.4f) W(%.4f,%.4f)  max %.1f nit  min %.4f nit",
                  r_x, r_y, g_x, g_y, b_x, b_y, w_x, w_y, max_lum, min_lum);
    return std::string(buf);
}

std::string content_light_level(const uint8_t* q, int size) {
    if (size < 4) return "truncated";
    char buf[128];
    std::snprintf(buf, sizeof(buf), "MaxCLL %u nit   MaxFALL %u nit", rd16(q), rd16(q + 2));
    return std::string(buf);
}

} // namespace

const char* sei_type_name(Codec c, int type) {
    if (c == Codec::H264) {
        switch (type) {
            case 0:  return "buffering_period";
            case 1:  return "pic_timing";
            case 2:  return "pan_scan_rect";
            case 3:  return "filler_payload";
            case 4:  return "user_data_registered";
            case 5:  return "user_data_unregistered";
            case 6:  return "recovery_point";
            case 7:  return "dec_ref_pic_marking_repetition";
            case 8:  return "spare_pic";
            case 9:  return "scene_info";
            case 19: return "film_grain_characteristics";
            case 21: return "stereo_video_info";
            case 23: return "tone_mapping_info";
            case 45: return "frame_packing";
            case 47: return "display_orientation";
            default: return "reserved/other";
        }
    }
    switch (type) {
        case 0:   return "buffering_period";
        case 1:   return "pic_timing";
        case 2:   return "pan_scan_rect";
        case 3:   return "filler_payload";
        case 4:   return "user_data_registered";
        case 5:   return "user_data_unregistered";
        case 6:   return "recovery_point";
        case 129: return "active_parameter_sets";
        case 130: return "decoding_unit_info";
        case 131: return "picture_timing";
        case 137: return "mastering_display_colour_volume";
        case 138: return "colour_remapping_info";
        case 139: return "alternative_transfer_characteristics";
        case 144: return "content_light_level_info";
        case 145: return "dependent_rap_indication";
        case 147: return "region_refresh_info";
        default:  return "reserved/other";
    }
}

bool parse_sei(Codec codec, const uint8_t* nal, size_t n, int hdr_len,
               std::vector<SeiPayload>& out) {
    out.clear();
    if (!nal || n <= static_cast<size_t>(hdr_len) + 1) return false;

    std::vector<uint8_t> b = rbsp_unescape(nal + hdr_len, n - static_cast<size_t>(hdr_len));
    if (b.size() < 2) return false;

    size_t i = 0;
    while (i < b.size()) {
        if (b[i] == 0x80) break;                    // rbsp_trailing_bits
        if (b[i] == 0x00) break;                    // 填充的零字节

        int type = 0;
        while (i < b.size() && b[i] == 0xFF) { type += 255; ++i; }
        if (i >= b.size()) break;
        type += b[i++];

        int size = 0;
        while (i < b.size() && b[i] == 0xFF) { size += 255; ++i; }
        if (i >= b.size()) break;
        size += b[i++];

        if (size < 0) break;
        if (i + static_cast<size_t>(size) > b.size())
            size = static_cast<int>(b.size() - i);

        SeiPayload p;
        p.type = type;
        p.size = size;
        p.name = sei_type_name(codec, type);

        const uint8_t* q = b.data() + i;
        if ((type == 5 || type == 4) && size > 0) {
            if (type == 5 && size > 16) {
                p.text = printable(q + 16, static_cast<size_t>(size) - 16);
            } else {
                p.text = printable(q, static_cast<size_t>(size));
            }
        } else if (type == 137 || type == 147) {
            if (size >= 24 && (type == 137 || type == 147)) {
                // 137 是 H.265 的 mastering display；147 在部分流里复用同结构
                p.detail = (type == 137) ? mastering_display(q, size) : p.detail;
            }
        } else if (type == 144) {
            p.detail = content_light_level(q, size);
        }

        out.push_back(p);
        i += static_cast<size_t>(size);
    }
    return !out.empty();
}

} // namespace esx
