#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "analyze.hpp"

namespace esx {

// 解码出来的一帧，BGRA（方便直接喂 D3D11 纹理）
struct PreviewFrame {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> bgra;
};

// 帧预览：从最近的 IDR 开始喂，解到目标帧
class FramePreviewer {
public:
    FramePreviewer() = default;
    ~FramePreviewer();
    FramePreviewer(const FramePreviewer&) = delete;
    FramePreviewer& operator=(const FramePreviewer&) = delete;

    // 解码第 frame_idx 帧（0 基），结果写进 out
    bool decode(const Analysis& an, size_t frame_idx, PreviewFrame& out, std::string& err);

    bool available() const { return ok_; }
    const std::string& unsupported_reason() const { return reason_; }

    void reset();

private:
    void close();

    void* ctx_ = nullptr;   // AVCodecContext*，避免头文件泄到头文件
    void* pkt_ = nullptr;
    void* frm_ = nullptr;
    bool  ok_ = false;
    std::string reason_;
    int   last_w_ = 0;
    int   last_h_ = 0;
};

// 这个构建是否带了 FFmpeg 解码能力
bool preview_supported();
const char* preview_backend();

} // namespace esx
