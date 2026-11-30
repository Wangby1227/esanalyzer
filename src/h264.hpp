#pragma once
#include "esx.hpp"

namespace esx {

struct H264Sps {
    int  profile_idc = -1;
    int  constraint_flags = 0;
    int  level_idc = -1;
    int  sps_id = -1;
    int  chroma_format_idc = 1;
    bool separate_colour_plane = false;
    int  bit_depth_luma = 8;
    int  bit_depth_chroma = 8;
    int  log2_max_frame_num = 4;
    int  pic_order_cnt_type = 0;
    int  log2_max_poc_lsb = 4;
    bool delta_pic_order_always_zero = false;
    int  max_num_ref_frames = 0;
    bool frame_mbs_only = true;
    bool mbaff = false;
    int  width = 0;
    int  height = 0;
    int  crop[4] = {0, 0, 0, 0};
    bool vui_present = false;
    int  sar_w = 0;
    int  sar_h = 0;
    uint32_t num_units_in_tick = 0;
    uint32_t time_scale = 0;
    bool fixed_frame_rate = false;
    double fps = 0.0;
    bool ok = false;
};

struct H264Pps {
    int  pps_id = -1;
    int  sps_id = -1;
    bool entropy_coding_mode = false;
    bool bottom_field_pic_order_in_frame_present = false;
    int  num_slice_groups_minus1 = 0;
    bool deblocking_filter_control_present = false;
    bool redundant_pic_cnt_present = false;
    bool weighted_pred = false;
    int  weighted_bipred_idc = 0;
    bool ok = false;
};

struct H264Slice {
    int  first_mb_in_slice = 0;
    int  slice_type = 0;      // 0..9，%5 才是真实类型
    int  pps_id = -1;
    int  frame_num = 0;
    int  poc_lsb = 0;
    bool idr = false;
    bool field_pic = false;
    bool ok = false;
};

// 入参 nal 指向 NAL header 首字节
bool parse_h264_sps(const uint8_t* nal, size_t n, H264Sps& s);
bool parse_h264_pps(const uint8_t* nal, size_t n, H264Pps& p);
bool parse_h264_slice(const uint8_t* nal, size_t n, const H264Sps& sps,
                      const H264Pps& pps, H264Slice& si);

const char* h264_profile_name(int profile_idc);

} // namespace esx
