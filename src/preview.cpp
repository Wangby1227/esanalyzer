#include "preview.hpp"

#if ESX_HAVE_PREVIEW

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
}

namespace esx {

bool preview_supported() { return true; }
const char* preview_backend() { return "FFmpeg (static)"; }

namespace {

inline uint8_t clamp8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// YUV420P / NV12 -> BGRA（自己写，省得再链 swscale）
void to_bgra(const AVFrame* f, PreviewFrame& out) {
    const int w = f->width;
    const int h = f->height;
    out.width = w;
    out.height = h;
    out.bgra.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);

    const bool nv12 = (f->format == AV_PIX_FMT_NV12 || f->format == AV_PIX_FMT_NV21);
    const bool swap_uv = (f->format == AV_PIX_FMT_NV21);

    for (int y = 0; y < h; ++y) {
        const uint8_t* Y = f->data[0] + static_cast<ptrdiff_t>(y) * f->linesize[0];
        const uint8_t* U = nullptr;
        const uint8_t* V = nullptr;
        int ustep = 1;

        if (nv12) {
            const uint8_t* uv = f->data[1] + static_cast<ptrdiff_t>(y / 2) * f->linesize[1];
            U = uv + (swap_uv ? 1 : 0);
            V = uv + (swap_uv ? 0 : 1);
            ustep = 2;
        } else {
            U = f->data[1] + static_cast<ptrdiff_t>(y / 2) * f->linesize[1];
            V = f->data[2] + static_cast<ptrdiff_t>(y / 2) * f->linesize[2];
        }

        uint8_t* p = out.bgra.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
        for (int x = 0; x < w; ++x) {
            const int c = static_cast<int>(Y[x]) - 16;
            const int d = static_cast<int>(U[(x / 2) * ustep]) - 128;
            const int e = static_cast<int>(V[(x / 2) * ustep]) - 128;
            const int r = (298 * c + 409 * e + 128) >> 8;
            const int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
            const int b = (298 * c + 516 * d + 128) >> 8;
            p[0] = clamp8(b);
            p[1] = clamp8(g);
            p[2] = clamp8(r);
            p[3] = 255;
            p += 4;
        }
    }
}

} // namespace

FramePreviewer::~FramePreviewer() { close(); }

void FramePreviewer::close() {
    if (ctx_) {
        auto* c = static_cast<AVCodecContext*>(ctx_);
        avcodec_free_context(&c);
        ctx_ = nullptr;
    }
    if (pkt_) {
        auto* p = static_cast<AVPacket*>(pkt_);
        av_packet_free(&p);
        pkt_ = nullptr;
    }
    if (frm_) {
        auto* f = static_cast<AVFrame*>(frm_);
        av_frame_free(&f);
        frm_ = nullptr;
    }
    ok_ = false;
}

void FramePreviewer::reset() {
    close();
    reason_.clear();
}

bool FramePreviewer::decode(const Analysis& an, size_t frame_idx, PreviewFrame& out,
                            std::string& err) {
    const auto& frames = an.frame_list();
    if (frame_idx >= frames.size()) {
        err = "帧号越界";
        return false;
    }

    // 懒初始化：H.264 / H.265 各开一个解码器
    if (!ctx_) {
        const AVCodecID id = (an.codec == Codec::H265) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
        const AVCodec* dec = avcodec_find_decoder(id);
        if (!dec) {
            reason_ = "本机 FFmpeg 没有该编码的解码器";
            err = reason_;
            return false;
        }
        AVCodecContext* c = avcodec_alloc_context3(dec);
        if (!c) {
            err = "解码器上下文分配失败";
            return false;
        }
        c->thread_count = 0;          // 自动
        c->flags |= AV_CODEC_FLAG_LOW_DELAY;
        if (avcodec_open2(c, dec, nullptr) < 0) {
            avcodec_free_context(&c);
            reason_ = "解码器打开失败";
            err = reason_;
            return false;
        }
        ctx_ = c;
        pkt_ = av_packet_alloc();
        frm_ = av_frame_alloc();
        if (!pkt_ || !frm_) {
            err = "解码器资源分配失败";
            close();
            return false;
        }
        ok_ = true;
    }

    auto* c = static_cast<AVCodecContext*>(ctx_);
    auto* p = static_cast<AVPacket*>(pkt_);
    auto* f = static_cast<AVFrame*>(frm_);

    // 从目标帧往回找最近的 IDR / IRAP —— 再往前的帧解不了
    auto is_key = [&](size_t i) {
        const FrameRow& fr = frames[i];
        for (uint32_t k = 0; k < fr.nal_count; ++k) {
            const NalUnit& u = an.table.nals[fr.nal_idx + k];
            if (an.codec == Codec::H264) {
                if (u.type == 5) return true;
            } else if (u.type >= 16 && u.type <= 21) {
                return true;
            }
        }
        return false;
    };
    size_t start = frame_idx;
    while (start > 0 && !is_key(start)) --start;

    avcodec_flush_buffers(c);

    const size_t want = frame_idx - start;   // 需要第几个输出
    size_t got = 0;
    bool found = false;

    std::vector<uint8_t> au;
    for (size_t i = start; i < frames.size() && !found; ++i) {
        const FrameRow& fr = frames[i];
        au.clear();
        au.reserve(static_cast<size_t>(fr.bytes) + static_cast<size_t>(fr.nal_count) * 4);
        for (uint32_t k = 0; k < fr.nal_count; ++k) {
            const NalUnit& u = an.table.nals[fr.nal_idx + k];
            au.push_back(0);
            au.push_back(0);
            au.push_back(0);
            au.push_back(1);
            au.insert(au.end(), an.base + u.off, an.base + u.off + u.size);
        }

        p->data = au.data();
        p->size = static_cast<int>(au.size());
        if (avcodec_send_packet(c, p) < 0) break;

        while (avcodec_receive_frame(c, f) == 0) {
            if (got == want) {
                to_bgra(f, out);
                found = true;
                break;
            }
            ++got;
        }
        av_frame_unref(f);
        if (i > frame_idx + 16) break;       // B 帧重排不会超过这个深度
    }

    if (!found) {                            // 还差一点，冲刷解码器
        avcodec_send_packet(c, nullptr);
        while (avcodec_receive_frame(c, f) == 0) {
            if (got == want) {
                to_bgra(f, out);
                found = true;
                break;
            }
            ++got;
        }
        av_frame_unref(f);
    }

    if (!found) {
        err = "解码器没有输出该帧";
        return false;
    }
    return true;
}

} // namespace esx

#else   // 没有 FFmpeg 的构建：接口照旧，调用方可以正常处理"不支持"

namespace esx {

bool preview_supported() { return false; }
const char* preview_backend() { return "未启用"; }

FramePreviewer::~FramePreviewer() = default;

void FramePreviewer::reset() {}

bool FramePreviewer::decode(const Analysis&, size_t, PreviewFrame&, std::string& err) {
    err = "这个构建没有启用帧预览（编译时未带 FFmpeg）";
    return false;
}

} // namespace esx

#endif
