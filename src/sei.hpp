#pragma once
#include "esx.hpp"

#include <string>
#include <vector>

namespace esx {

struct SeiPayload {
    int type = 0;
    int size = 0;
    std::string name;
    std::string text;      // user_data_* 的可读内容
    std::string detail;    // HDR 等结构化摘要
};

const char* sei_type_name(Codec c, int type);

// nal 指向 NAL header；hdr_len = 1 (H.264) / 2 (H.265)
bool parse_sei(Codec codec, const uint8_t* nal, size_t n, int hdr_len,
               std::vector<SeiPayload>& out);

// NAL 是否承载 SEI
inline bool is_sei_nal(Codec c, int type) {
    if (c == Codec::H264) return type == 6;
    if (c == Codec::H265) return type == 39 || type == 40;
    return false;
}

} // namespace esx
