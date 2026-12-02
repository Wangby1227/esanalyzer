#pragma once
#include "analyze.hpp"
#include "preview.hpp"

#include "imgui.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace gui {

struct App {
    esx::Analysis an;
    bool  loaded = false;
    std::string path_utf8;
    std::string status;

    // 扫描放后台，避免大文件冷缓存时窗口假死
    std::thread       worker;
    std::atomic<bool> busy{false};
    bool              result_ok = false;
    double            busy_since = 0.0;

    int   selected = -1;          // 当前选中 NAL 的全局索引
    int   filter_type = -2;       // -2 = 全部
    std::vector<uint32_t> visible;   // 过滤后的索引
    bool  filter_dirty = true;

    ImFont* font_ui = nullptr;
    ImFont* font_mono = nullptr;
    ImFont* font_title = nullptr;   // 欢迎页大标题，只含几个字

    // 帧曲线
    float chart_h = 130.0f;
    int   frame_sel = -1;
    bool  frame_follow = false;

    float split_ratio = 0.46f;    // 左右分栏比例，可拖动
    int   pending_tab = -1;       // >0 时强制切一次页签（0 hex / 1 参数 / 2 帧）
    std::string export_status;    // 导出结果，显示在状态栏

    // 帧预览
    esx::FramePreviewer previewer;
    esx::PreviewFrame   preview_img;
    int                 preview_frame = -1;   // 当前已解码的帧号
    std::string         preview_err;
    ImTextureID         preview_tex = 0;

    void open_file(const std::string& utf8_path);
    void shutdown();                // join 后台线程，退出前必须调用
    void draw();                    // 画整个界面

private:
    void rebuild_filter();
    char frame_type_of_nal(uint32_t ni) const;   // 该 NAL 属于哪一帧（I/P/B）
    void draw_welcome();
    void draw_toolbar();
    void draw_export_menu();
    void do_export_frame();
    void do_export_stream();
    void do_export_csv();
    void do_split_frames();
    void draw_preview();
    void step_frame(int dir);
    int  frame_index_of_nal(uint32_t ni) const;  // 找不到返回 -1
    void draw_nal_list(float width);
    void draw_detail();
    void draw_params_tab();
    void draw_frames_tab();
    void draw_hex();
    void draw_statusbar();
    void poll_worker();
};

// 打开系统文件对话框，返回 UTF-8 路径（取消返回空）
std::string open_file_dialog();
std::string save_file_dialog(const wchar_t* filter, const wchar_t* def_ext, const char* default_name);
void ensure_dir_exists(const std::string& utf8_path);
ImTextureID gui_upload_texture(const void* bgra, int w, int h);

} // namespace gui
