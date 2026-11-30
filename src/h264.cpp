#include "h264.hpp"

#include <algorithm>

namespace esx {
namespace {

constexpr int kHighProfiles[] = {100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135};

bool is_high_profile(int p) {
    for (int v : kHighProfiles) if (v == p) return true;
    return false;
}

void skip_scaling_list(BitReader& br, int size) {
    int last = 8, next = 8;
    for (int j = 0; j < size && br.ok(); ++j) {
        if (next != 0) {
            int32_t delta = br.se();
            next = (last + delta + 256) % 256;
        }
        last = (next == 0) ? last : next;
    }
}

// 返回 (w,h)，idc==0 表示未定义
void sar_from_idc(int idc, int& w, int& h) {
    static const struct { int w, h; } kSar[] = {
        {0, 0}, {1, 1}, {12, 11}, {10, 11}, {16, 11}, {40, 33}, {24, 11},
        {20, 11}, {32, 11}, {80, 33}, {18, 11}, {15, 11}, {64, 33},
        {160, 99}, {4, 3}, {3, 2}, {2, 1},
    };
    if (idc >= 1 && idc <= 16) { w = kSar[idc].w; h = kSar[idc].h; }
    else { w = 0; h = 0; }
}

} // namespace

const char* h264_profile_name(int p) {
    switch (p) {
        case 66:  return "Baseline";
        case 77:  return "Main";
        case 88:  return "Extended";
        case 100: return "High";
        case 110: return "High10";
        case 122: return "High422";
        case 244: return "High444";
        case 44:  return "CAVLC444";
        default:  return "?";
    }
}

bool parse_h264_sps(const uint8_t* nal, size_t n, H264Sps& s) {
    s = H264Sps{};
    if (!nal || n < 4) return false;
    std::vector<uint8_t> b = rbsp_unescape(nal + 1, n - 1);
    if (b.size() < 3) return false;

    BitReader br(b.data(), b.size());
    s.profile_idc = static_cast<int>(br.u(8));
    s.constraint_flags = static_cast<int>(br.u(8));
    s.level_idc = static_cast<int>(br.u(8));
    s.sps_id = static_cast<int>(br.ue());
    if (!br.ok()) return false;

    if (is_high_profile(s.profile_idc)) {
        s.chroma_format_idc = static_cast<int>(br.ue());
        if (s.chroma_format_idc == 3) s.separate_colour_plane = br.u(1) != 0;
        s.bit_depth_luma = static_cast<int>(br.ue()) + 8;
        s.bit_depth_chroma = static_cast<int>(br.ue()) + 8;
        br.u(1);                                  // qpprime_y_zero_transform_bypass_flag
        if (br.u(1)) {                            // seq_scaling_matrix_present_flag
            int cnt = (s.chroma_format_idc != 3) ? 8 : 12;
            for (int i = 0; i < cnt && br.ok(); ++i)
                if (br.u(1)) skip_scaling_list(br, i < 6 ? 16 : 64);
        }
    }

    s.log2_max_frame_num = static_cast<int>(br.ue()) + 4;
    s.pic_order_cnt_type = static_cast<int>(br.ue());
    if (s.pic_order_cnt_type == 0) {
        s.log2_max_poc_lsb = static_cast<int>(br.ue()) + 4;
    } else if (s.pic_order_cnt_type == 1) {
        s.delta_pic_order_always_zero = br.u(1) != 0;
        br.se();                                  // offset_for_non_ref_pic
        br.se();                                  // offset_for_top_to_bottom_field
        int num = static_cast<int>(br.ue());
        for (int i = 0; i < num && br.ok(); ++i) br.se();
    }

    s.max_num_ref_frames = static_cast<int>(br.ue());
    br.u(1);                                      // gaps_in_frame_num_value_allowed
    int width_mbs = static_cast<int>(br.ue()) + 1;
    int height_map = static_cast<int>(br.ue()) + 1;
    s.frame_mbs_only = br.u(1) != 0;
    if (!s.frame_mbs_only) s.mbaff = br.u(1) != 0;
    br.u(1);                                      // direct_8x8_inference_flag
    if (br.u(1)) {                                // frame_cropping_flag
        s.crop[0] = static_cast<int>(br.ue());
        s.crop[1] = static_cast<int>(br.ue());
        s.crop[2] = static_cast<int>(br.ue());
        s.crop[3] = static_cast<int>(br.ue());
    }
    if (!br.ok()) return false;

    // 分辨率推导
    int sub_w = (s.chroma_format_idc == 0 || s.chroma_format_idc == 3) ? 1 : 2;
    int sub_h = (s.chroma_format_idc == 1) ? 2 : 1;
    if (s.chroma_format_idc == 0 || s.chroma_format_idc == 3) sub_h = 1;
    int crop_unit_x = sub_w;
    int crop_unit_y = sub_h * (2 - (s.frame_mbs_only ? 1 : 0));
    s.width = width_mbs * 16 - crop_unit_x * (s.crop[0] + s.crop[1]);
    s.height = (2 - (s.frame_mbs_only ? 1 : 0)) * height_map * 16
             - crop_unit_y * (s.crop[2] + s.crop[3]);

    // VUI
    s.vui_present = br.u(1) != 0;
    if (s.vui_present && br.ok()) {
        if (br.u(1)) {                            // aspect_ratio_info_present
            int idc = static_cast<int>(br.u(8));
            if (idc == 255) {
                s.sar_w = static_cast<int>(br.u(16));
                s.sar_h = static_cast<int>(br.u(16));
            } else {
                sar_from_idc(idc, s.sar_w, s.sar_h);
            }
        }
        if (br.u(1)) {                            // overscan_info_present
            br.u(1);
        }
        if (br.u(1)) {                            // video_signal_type_present
            br.u(3);
            br.u(1);
            if (br.u(1)) { br.u(8); br.u(8); br.u(8); }
        }
        if (br.u(1)) {                            // chroma_loc_info_present
            br.ue();
            br.ue();
        }
        if (br.u(1)) {                            // timing_info_present
            s.num_units_in_tick = br.u(32);
            s.time_scale = br.u(32);
            s.fixed_frame_rate = br.u(1) != 0;
            if (s.num_units_in_tick)
                s.fps = static_cast<double>(s.time_scale) / (2.0 * s.num_units_in_tick);
        }
    }

    s.ok = (s.width > 0 && s.height > 0);
    return s.ok;
}

bool parse_h264_pps(const uint8_t* nal, size_t n, H264Pps& p) {
    p = H264Pps{};
    if (!nal || n < 2) return false;
    std::vector<uint8_t> b = rbsp_unescape(nal + 1, n - 1);
    if (b.size() < 1) return false;

    BitReader br(b.data(), b.size());
    p.pps_id = static_cast<int>(br.ue());
    p.sps_id = static_cast<int>(br.ue());
    p.entropy_coding_mode = br.u(1) != 0;
    p.bottom_field_pic_order_in_frame_present = br.u(1) != 0;
    p.num_slice_groups_minus1 = static_cast<int>(br.ue());
    if (p.num_slice_groups_minus1 > 0 && br.ok()) {
        int map_type = static_cast<int>(br.ue());
        if (map_type == 0) {
            for (int i = 0; i <= p.num_slice_groups_minus1 && br.ok(); ++i) br.ue();
        } else if (map_type == 2) {
            for (int i = 0; i < p.num_slice_groups_minus1 && br.ok(); ++i) { br.ue(); br.ue(); }
        } else if (map_type >= 3 && map_type <= 5) {
            br.u(1);
            br.ue();
        } else if (map_type == 6) {
            int n2 = static_cast<int>(br.ue()) + 1;
            int bits = 1;
            while ((1 << bits) < (p.num_slice_groups_minus1 + 1)) ++bits;
            for (int i = 0; i < n2 && br.ok(); ++i) br.u(bits);
        }
    }
    br.ue();                                      // num_ref_idx_l0_default_active_minus1
    br.ue();                                      // num_ref_idx_l1_default_active_minus1
    p.weighted_pred = br.u(1) != 0;
    p.weighted_bipred_idc = static_cast<int>(br.u(2));
    br.se();                                      // pic_init_qp_minus26
    br.se();                                      // pic_init_qs_minus26
    br.se();                                      // chroma_qp_index_offset
    p.deblocking_filter_control_present = br.u(1) != 0;
    br.u(1);                                      // constrained_intra_pred_flag
    p.redundant_pic_cnt_present = br.u(1) != 0;

    p.ok = br.ok();
    return p.ok;
}

bool parse_h264_slice(const uint8_t* nal, size_t n, const H264Sps& sps,
                      const H264Pps& pps, H264Slice& si) {
    si = H264Slice{};
    if (!nal || n < 2) return false;

    const int nal_type = nal[0] & 0x1F;
    si.idr = (nal_type == 5);

    // 只需前 256 字节即可覆盖到 POC 字段
    size_t take = std::min<size_t>(n - 1, 256);
    std::vector<uint8_t> b = rbsp_unescape(nal + 1, take);
    if (b.empty()) return false;

    BitReader br(b.data(), b.size());
    si.first_mb_in_slice = static_cast<int>(br.ue());
    si.slice_type = static_cast<int>(br.ue());
    si.pps_id = static_cast<int>(br.ue());
    if (sps.separate_colour_plane) br.u(2);       // colour_plane_id
    si.frame_num = static_cast<int>(br.u(sps.log2_max_frame_num));
    if (!sps.frame_mbs_only) {
        si.field_pic = br.u(1) != 0;
        if (si.field_pic) br.u(1);                // bottom_field_flag
    }
    if (si.idr) br.ue();                          // idr_pic_id
    if (sps.pic_order_cnt_type == 0) {
        si.poc_lsb = static_cast<int>(br.u(sps.log2_max_poc_lsb));
        if (pps.bottom_field_pic_order_in_frame_present && !si.field_pic)
            br.se();                              // delta_pic_order_cnt_bottom
    } else if (sps.pic_order_cnt_type == 1 && !sps.delta_pic_order_always_zero) {
        br.se();
        if (pps.bottom_field_pic_order_in_frame_present && !si.field_pic) br.se();
    }
    si.ok = br.ok();
    return si.ok;
}

} // namespace esx
