#pragma once
#include "esx.hpp"

#include <string>
#include <vector>

namespace esx {

enum class Container { Raw = 0, Mp4 = 1, MpegTs = 2, Matroska = 3, MpegPs = 4 };

const char* container_name(Container c);

// 只看文件头判定容器
Container probe_container(const uint8_t* d, size_t n);

// MP4 / ISO-BMFF：零拷贝，直接按 sample table 建 NAL 索引（AVCC 布局）
// 参数集从 avcC/hvcC 里取，插在索引最前面
bool demux_mp4(const uint8_t* d, size_t n, NalTable& out, Codec& codec, std::string& err);

// MPEG-TS：必须拷贝（PES 头要剥掉），ES 写进 es
bool demux_ts(const uint8_t* d, size_t n, std::vector<uint8_t>& es, Codec& codec, std::string& err);

// Matroska / WebM：零拷贝，直接按 SimpleBlock 建 NAL 索引
bool demux_matroska(const uint8_t* d, size_t n, NalTable& out, Codec& codec, std::string& err);

// MPEG-PS（.mpg / .vob / program stream）：同样是剥 PES 头拼 ES
bool demux_ps(const uint8_t* d, size_t n, std::vector<uint8_t>& es, Codec& codec, std::string& err);

} // namespace esx
