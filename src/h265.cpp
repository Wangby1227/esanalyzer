#include "h265.hpp"

#include <algorithm>

namespace esx {
namespace {

// profile_tier_level：只取 profile_idc / level_idc，其余按位长跳过
void skip_profile_tier_level(BitReader& br, int max_sub_layers, int& profile_idc, int& level_idc) {
    int profile_space = static_cast<int>(br.u(2));
    int tier = static_cast<int>(br.u(1));
    profile_idc = static_cast<int>(br.u(5));
    (void)profile_space;
    (void)tier;
    br.skip(32);          // general_profile_compatibility_flag[32]
    br.skip(4);           // progressive/interlaced/non_packed/frame_only
    br.skip(43);          // 约束标志
    br.skip(1);           // general_inbld_flag
    level_idc = static_cast<int>(br.u(8));

    bool sub_profile[8] = {false};
    bool sub_level[8] = {false};
    for (int i = 0; i < max_sub_layers; ++i) {
        sub_profile[i] = br.u(1) != 0;
        sub_level[i] = br.u(1) != 0;
    }
    if (max_sub_layers > 0)
        for (int i = max_sub_layers; i < 8; ++i) br.skip(2);
    for (int i = 0; i < max_sub_layers; ++i) {
        if (sub_profile[i]) br.skip(44);
        if (sub_level[i]) br.u(8);
    }
}

// 跳过 st_ref_pic_set()：只为走到 VUI，NumDeltaPocs 按实际计数近似
void skip_st_ref_pic_set(BitReader& br, int idx, int num_sets, std::vector<int>& ndp) {
    bool inter = false;
    if (idx != 0) inter = br.u(1) != 0;
    if (inter) {
        int ref_idx = idx - 1;
        if (idx == num_sets) {
            int delta_idx_minus1 = static_cast<int>(br.ue());
            ref_idx = idx - (delta_idx_minus1 + 1);
        }
        br.u(1);                               // delta_rps_sign
        br.ue();                               // abs_delta_rps_minus1
        int nd = (ref_idx >= 0 && ref_idx < static_cast<int>(ndp.size())) ? ndp[ref_idx] : 0;
        int cnt = 0;
        for (int j = 0; j <= nd && br.ok(); ++j) {
            if (br.u(1) != 0) { ++cnt; continue; }
            if (br.u(1) != 0) ++cnt;           // use_delta_flag
        }
        ndp[static_cast<size_t>(idx)] = cnt;
    } else {
        int neg = static_cast<int>(br.ue());
        int pos = static_cast<int>(br.ue());
        for (int i = 0; i < neg && br.ok(); ++i) { br.ue(); br.u(1); }
        for (int i = 0; i < pos && br.ok(); ++i) { br.ue(); br.u(1); }
        ndp[static_cast<size_t>(idx)] = neg + pos;
    }
}

// VUI 只解到 timing，hrd 之后的字段不需要
void parse_vui_timing(BitReader& br, uint32_t& nut, uint32_t& ts, double& fps) {
    if (br.u(1)) {                             // aspect_ratio_info_present
        if (static_cast<int>(br.u(8)) == 255) { br.u(16); br.u(16); }
    }
    if (br.u(1)) br.u(1);                      // overscan
    if (br.u(1)) {                             // video_signal_type
        br.u(3); br.u(1);
        if (br.u(1)) { br.u(8); br.u(8); br.u(8); }
    }
    if (br.u(1)) { br.ue(); br.ue(); }         // chroma_loc_info
    br.u(1);                                   // neutral_chroma_indication
    br.u(1);                                   // field_seq
    br.u(1);                                   // frame_field_info_present
    if (br.u(1)) { br.ue(); br.ue(); br.ue(); br.ue(); }   // default_display_window
    if (br.u(1)) {                             // vui_timing_info_present
        nut = br.u(32);
        ts  = br.u(32);
        if (nut) fps = static_cast<double>(ts) / static_cast<double>(nut);
    }
}

void skip_scaling_list_data(BitReader& br) {
    for (int size_id = 0; size_id < 4 && br.ok(); ++size_id) {
        int matrix_cnt = (size_id == 3) ? 2 : 6;
        for (int m = 0; m < matrix_cnt && br.ok(); ++m) {
            if (!br.u(1)) {                 // scaling_list_pred_mode_flag == 0
                br.ue();                    // pred_matrix_id_delta
            } else {
                int coef_num = std::min(64, 1 << (4 + (size_id << 1)));
                if (size_id > 1) br.se();   // dc_coef_minus8
                for (int i = 0; i < coef_num && br.ok(); ++i) br.se();
            }
        }
    }
}

} // namespace

bool parse_h265_vps(const uint8_t* nal, size_t n, H265Vps& v) {
    v = H265Vps{};
    if (!nal || n < 8) return false;
    std::vector<uint8_t> b = rbsp_unescape(nal + 2, n - 2);
    if (b.size() < 8) return false;

    BitReader br(b.data(), b.size());
    v.vps_id = static_cast<int>(br.u(4));
    br.u(1);                                       // base_layer_internal_flag
    br.u(1);                                       // base_layer_available_flag
    int max_layers = static_cast<int>(br.u(6)) + 1;
    v.max_sub_layers = static_cast<int>(br.u(3));
    br.u(1);                                       // temporal_id_nesting
    br.u(16);                                      // reserved 0xffff
    skip_profile_tier_level(br, v.max_sub_layers, v.profile_idc, v.level_idc);

    if (br.u(1)) {                                 // sub_layer_ordering_info_present
        for (int i = 0; i < v.max_sub_layers + 1 && br.ok(); ++i) { br.ue(); br.ue(); br.ue(); }
    } else {
        br.ue(); br.ue(); br.ue();
    }

    int max_layer_id = static_cast<int>(br.u(6));
    int num_layer_sets = static_cast<int>(br.ue()) + 1;
    for (int i = 1; i < num_layer_sets && br.ok(); ++i)
        for (int j = 0; j <= max_layer_id && br.ok(); ++j) br.u(1);
    (void)max_layers;

    if (br.u(1)) {                                 // vps_timing_info_present_flag
        v.num_units_in_tick = br.u(32);
        v.time_scale = br.u(32);
        if (br.u(1)) br.ue();                      // poc_proportional_to_timing
        if (v.num_units_in_tick)
            v.fps = static_cast<double>(v.time_scale) / static_cast<double>(v.num_units_in_tick);
    }
    v.ok = br.ok();
    return v.ok;
}

bool parse_h265_sps(const uint8_t* nal, size_t n, H265Sps& s) {
    s = H265Sps{};
    if (!nal || n < 12) return false;
    std::vector<uint8_t> b = rbsp_unescape(nal + 2, n - 2);
    if (b.size() < 12) return false;

    BitReader br(b.data(), b.size());
    s.vps_id = static_cast<int>(br.u(4));
    s.max_sub_layers = static_cast<int>(br.u(3));
    s.temporal_id_nesting = br.u(1) != 0;
    skip_profile_tier_level(br, s.max_sub_layers, s.profile_idc, s.level_idc);

    s.sps_id = static_cast<int>(br.ue());
    s.chroma_format_idc = static_cast<int>(br.ue());
    if (s.chroma_format_idc == 3) s.separate_colour_plane = br.u(1) != 0;
    s.width = static_cast<int>(br.ue());
    s.height = static_cast<int>(br.ue());
    if (br.u(1)) {                                 // conformance_window_flag
        s.conf_win[0] = static_cast<int>(br.ue());
        s.conf_win[1] = static_cast<int>(br.ue());
        s.conf_win[2] = static_cast<int>(br.ue());
        s.conf_win[3] = static_cast<int>(br.ue());
    }
    s.bit_depth_luma = static_cast<int>(br.ue()) + 8;
    s.bit_depth_chroma = static_cast<int>(br.ue()) + 8;
    s.log2_max_poc_lsb = static_cast<int>(br.ue()) + 4;

    if (br.u(1)) {                                 // sub_layer_ordering_info_present
        for (int i = 0; i < s.max_sub_layers + 1 && br.ok(); ++i) { br.ue(); br.ue(); br.ue(); }
    } else {
        br.ue(); br.ue(); br.ue();
    }

    int log2_min_cb = static_cast<int>(br.ue()) + 3;
    int log2_diff_cb = static_cast<int>(br.ue());
    s.ctb_log2 = log2_min_cb + log2_diff_cb;
    br.ue();                                       // log2_min_tb_minus2
    br.ue();                                       // log2_diff_max_min_tb
    br.ue();                                       // max_transform_hierarchy_depth_inter
    br.ue();                                       // max_transform_hierarchy_depth_intra
    if (br.u(1)) {                                 // scaling_list_enabled
        if (br.u(1)) skip_scaling_list_data(br);
    }
    br.u(1);                                       // amp_enabled
    br.u(1);                                       // sample_adaptive_offset_enabled
    if (br.u(1)) {                                 // pcm_enabled
        br.u(4); br.u(4);
        br.ue(); br.ue();
        br.u(1);
    }
    s.num_short_term_ref_pic_sets = static_cast<int>(br.ue());

    // RPS / long-term / VUI：只为拿 fps，失败不影响已解析的宽高
    if (br.ok() && s.num_short_term_ref_pic_sets >= 0 && s.num_short_term_ref_pic_sets < 65) {
        std::vector<int> ndp(static_cast<size_t>(s.num_short_term_ref_pic_sets) + 1, 0);
        for (int i = 0; i < s.num_short_term_ref_pic_sets && br.ok(); ++i)
            skip_st_ref_pic_set(br, i, s.num_short_term_ref_pic_sets, ndp);

        if (br.u(1)) {                          // long_term_ref_pics_present
            int n = static_cast<int>(br.ue());
            for (int i = 0; i < n && br.ok(); ++i) { br.u(s.log2_max_poc_lsb); br.u(1); }
        }
        br.u(1);                                // sps_temporal_mvp_enabled
        br.u(1);                                // strong_intra_smoothing_enabled
        if (br.u(1)) parse_vui_timing(br, s.num_units_in_tick, s.time_scale, s.fps);
    }

    int ctb = 1 << s.ctb_log2;
    int w_ctbs = (s.width + ctb - 1) / ctb;
    int h_ctbs = (s.height + ctb - 1) / ctb;
    s.pic_size_in_ctbs = w_ctbs * h_ctbs;
    s.ok = (s.width > 0 && s.height > 0);
    return s.ok;
}

bool parse_h265_pps(const uint8_t* nal, size_t n, H265Pps& p) {
    p = H265Pps{};
    if (!nal || n < 4) return false;
    std::vector<uint8_t> b = rbsp_unescape(nal + 2, n - 2);
    if (b.size() < 3) return false;

    BitReader br(b.data(), b.size());
    p.pps_id = static_cast<int>(br.ue());
    p.sps_id = static_cast<int>(br.ue());
    p.dependent_slice_segments_enabled = br.u(1) != 0;
    p.output_flag_present = br.u(1) != 0;
    p.num_extra_slice_header_bits = static_cast<int>(br.u(3));
    p.ok = br.ok();
    return p.ok;
}

bool parse_h265_slice(const uint8_t* nal, size_t n, const H265Sps& sps,
                      const H265Pps& pps, H265Slice& si) {
    si = H265Slice{};
    if (!nal || n < 3) return false;

    const int nal_type = (nal[0] >> 1) & 0x3F;
    si.irap = h265_is_irap(nal_type);
    si.idr = h265_is_idr(nal_type);

    size_t take = std::min<size_t>(n - 2, 256);
    std::vector<uint8_t> b = rbsp_unescape(nal + 2, take);
    if (b.empty()) return false;

    BitReader br(b.data(), b.size());
    si.first_slice_segment = br.u(1) != 0;
    if (si.irap) br.u(1);                          // no_output_of_prior_pics_flag
    si.pps_id = static_cast<int>(br.ue());

    if (!si.first_slice_segment) {
        if (pps.dependent_slice_segments_enabled) si.dependent = br.u(1) != 0;
        int v = 1;
        while ((1 << v) < sps.pic_size_in_ctbs) ++v;
        br.u(v);                                   // slice_segment_address
    }
    if (si.dependent) {
        si.ok = false;                             // dependent slice 无独立头部
        return si.ok;
    }

    for (int i = 0; i < pps.num_extra_slice_header_bits && br.ok(); ++i) br.u(1);
    si.slice_type = static_cast<int>(br.ue());
    if (pps.output_flag_present) br.u(1);          // pic_output_flag
    if (sps.separate_colour_plane) br.u(2);        // colour_plane_id

    if (!si.idr && br.ok()) {
        si.poc_lsb = static_cast<int>(br.u(sps.log2_max_poc_lsb));
    } else if (si.idr) {
        si.poc_lsb = 0;
    }
    si.ok = br.ok() && si.slice_type >= 0 && si.slice_type <= 2;
    return si.ok;
}

} // namespace esx
