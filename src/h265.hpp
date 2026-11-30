#pragma once
#include "esx.hpp"

namespace esx {

struct H265Sps {
    int  vps_id = -1;
    int  max_sub_layers = 0;
    bool temporal_id_nesting = false;
    int  profile_space = 0;
    int  tier = 0;
    int  profile_idc = -1;
    int  level_idc = -1;
    int  sps_id = -1;
    int  chroma_format_idc = 1;
    bool separate_colour_plane = false;
    int  width = 0;
    int  height = 0;
    int  conf_win[4] = {0, 0, 0, 0};
    int  bit_depth_luma = 8;
    int  bit_depth_chroma = 8;
    int  log2_max_poc_lsb = 4;
    int  ctb_log2 = 6;
    int  pic_size_in_ctbs = 0;
    int  num_short_term_ref_pic_sets = 0;
    // VUI timing
    uint32_t num_units_in_tick = 0;
    uint32_t time_scale = 0;
    double fps = 0.0;
    bool ok = false;
};

struct H265Vps {
    int  vps_id = -1;
    int  max_sub_layers = 0;
    int  profile_idc = -1;
    int  level_idc = -1;
    uint32_t num_units_in_tick = 0;
    uint32_t time_scale = 0;
    double fps = 0.0;
    bool ok = false;
};

struct H265Pps {
    int  pps_id = -1;
    int  sps_id = -1;
    bool dependent_slice_segments_enabled = false;
    bool output_flag_present = false;
    int  num_extra_slice_header_bits = 0;
    bool ok = false;
};

struct H265Slice {
    bool first_slice_segment = false;
    bool dependent = false;
    int  slice_type = -1;
    int  pps_id = -1;
    int  poc_lsb = -1;
    bool irap = false;
    bool idr = false;
    bool ok = false;
};

bool parse_h265_vps(const uint8_t* nal, size_t n, H265Vps& v);
bool parse_h265_sps(const uint8_t* nal, size_t n, H265Sps& s);
bool parse_h265_pps(const uint8_t* nal, size_t n, H265Pps& p);
bool parse_h265_slice(const uint8_t* nal, size_t n, const H265Sps& sps,
                      const H265Pps& pps, H265Slice& si);

inline bool h265_is_irap(int t) { return t >= 16 && t <= 23; }
inline bool h265_is_idr(int t) { return t == 19 || t == 20; }

} // namespace esx
