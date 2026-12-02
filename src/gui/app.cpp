#include "app.hpp"

#include "esx.hpp"
#include "sei.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#include <commdlg.h>
#endif

namespace gui {
namespace {

constexpr ImGuiTableFlags kTableFlags =
    ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollY |
    ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingFixedFit;

void center_text(const char* text) {
    const float w = ImGui::CalcTextSize(text).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (avail - w) * 0.5f);
    ImGui::TextDisabled("%s", text);
}

std::string human_size(double bytes) {
    char buf[64];
    if (bytes >= 1024.0 * 1024 * 1024) std::snprintf(buf, sizeof(buf), "%.2f GiB", bytes / (1024.0 * 1024 * 1024));
    else if (bytes >= 1024.0 * 1024)   std::snprintf(buf, sizeof(buf), "%.2f MiB", bytes / (1024.0 * 1024));
    else if (bytes >= 1024.0)          std::snprintf(buf, sizeof(buf), "%.1f KiB", bytes / 1024.0);
    else                               std::snprintf(buf, sizeof(buf), "%.0f B", bytes);
    return std::string(buf);
}

// 在表格单元格里右对齐（ImGui 没有原生支持）
void right_text(const char* s) {
    const float w = ImGui::CalcTextSize(s).x;
    const float avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    ImGui::TextUnformatted(s);
}

// NAL 类型配色：参数集蓝、关键帧红、SEI 黄、普通灰
ImU32 nal_type_color(esx::Codec c, int type) {
    if (c == esx::Codec::H264) {
        if (type == 5) return IM_COL32(240, 110, 100, 255);
        if (type == 7 || type == 8) return IM_COL32(110, 170, 235, 255);
        if (type == 6) return IM_COL32(224, 192, 104, 255);
        return IM_COL32(208, 208, 214, 255);
    }
    if (type >= 16 && type <= 21) return IM_COL32(240, 110, 100, 255);
    if (type == 32 || type == 33 || type == 34) return IM_COL32(110, 170, 235, 255);
    if (type == 39 || type == 40) return IM_COL32(224, 192, 104, 255);
    return IM_COL32(208, 208, 214, 255);
}

// 标签 + 值的紧凑组合，用于顶部信息条
void info_chip(const char* label, const char* value, ImVec4 value_color) {
    ImGui::TextColored(ImVec4(0.48f, 0.48f, 0.53f, 1.0f), "%s", label);
    ImGui::SameLine(0.0f, 5.0f);
    ImGui::TextColored(value_color, "%s", value);
    ImGui::SameLine(0.0f, 16.0f);
}

} // namespace

void App::open_file(const std::string& p) {
    if (worker.joinable()) worker.join();     // 上一次还没收尾

    path_utf8 = p;
    selected = -1;
    frame_sel = -1;
    export_status.clear();
    // 预览缓存跟着作废（解码器状态、纹理、已解帧号）
    previewer.reset();
    preview_frame = -1;
    preview_tex = 0;
    preview_err.clear();
    filter_type = -2;
    filter_dirty = true;
    visible.clear();

    loaded = false;                            // 立刻停掉所有对 an 的读取
    status = "扫描中";
    busy_since = ImGui::GetTime();
    busy.store(true);

    worker = std::thread([this, p]() {
        an.opt.path = p;
        an.opt.threads = 0;
        result_ok = an.run();
        busy.store(false);
    });
}

void App::poll_worker() {
    if (busy.load() || !worker.joinable()) return;
    worker.join();
    loaded = result_ok;
    if (loaded) {
        status = "已加载";
        filter_dirty = true;
        // 默认选中第一个 NAL，右侧页签直接有内容看
        if (selected < 0 && !an.table.nals.empty()) selected = 0;
    } else {
        status = "分析失败：不是有效的 Annex-B 码流";
    }
}

void App::shutdown() {
    if (worker.joinable()) worker.join();
}

// slice NAL 属于哪一帧：二分找 nal_idx 区间
char App::frame_type_of_nal(uint32_t ni) const {
    if (an.frames.empty()) return '?';
    size_t lo = 0, hi = an.frames.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const esx::FrameRow& f = an.frames[mid];
        if (ni < f.nal_idx) {
            hi = mid;
        } else if (ni >= f.nal_idx + f.nal_count) {
            lo = mid + 1;
        } else {
            return f.type;
        }
    }
    return '?';
}

int App::frame_index_of_nal(uint32_t ni) const {
    if (an.frames.empty()) return -1;
    size_t lo = 0, hi = an.frames.size();
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const esx::FrameRow& f = an.frames[mid];
        if (ni < f.nal_idx) {
            hi = mid;
        } else if (ni >= f.nal_idx + f.nal_count) {
            lo = mid + 1;
        } else {
            return static_cast<int>(mid);
        }
    }
    return -1;
}

void App::do_export_frame() {
    if (selected < 0) { export_status = "先在左侧选中一个 NAL"; return; }
    const int fi = frame_index_of_nal(static_cast<uint32_t>(selected));
    if (fi < 0) { export_status = "选中的 NAL 不属于任何帧"; return; }

    const bool h265 = (an.codec == esx::Codec::H265);
    char def[64];
    std::snprintf(def, sizeof(def), "frame_%05d", fi);
    const std::string path = save_file_dialog(
        h265 ? L"H.265 (*.h265)\0*.h265\0所有文件 (*.*)\0*.*\0"
             : L"H.264 (*.h264)\0*.h264\0所有文件 (*.*)\0*.*\0",
        h265 ? L"h265" : L"h264", def);
    if (path.empty()) return;

    std::string err;
    if (esx::export_frame(an, static_cast<size_t>(fi), path, err))
        export_status = "已导出第 " + std::to_string(fi) + " 帧（" +
                        std::string(1, an.frames[static_cast<size_t>(fi)].type) + "）";
    else
        export_status = "导出失败: " + err;
}

void App::do_export_stream() {
    const std::string path = save_file_dialog(
        L"Annex-B (*.h264;*.h265)\0*.h264;*.h265\0所有文件 (*.*)\0*.*\0",
        (an.codec == esx::Codec::H265) ? L"h265" : L"h264", "stream");
    if (path.empty()) return;

    uint64_t written = 0;
    std::string err;
    if (esx::export_annexb(an.base, an.table, path, written, err))
        export_status = "已导出 " + human_size(static_cast<double>(written));
    else
        export_status = "导出失败: " + err;
}

void App::do_export_csv() {
    const std::string path = save_file_dialog(
        L"CSV (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0", L"csv", "nal_index");
    if (path.empty()) return;
    export_status = an.write_csv(path) ? "已导出 NAL 索引 CSV" : "CSV 导出失败";
}

void App::do_split_frames() {
    const std::string& p = an.opt.path;
    const size_t sep = p.find_last_of("/\\");
    const std::string dir = (sep == std::string::npos) ? std::string(".") : p.substr(0, sep);
    std::string stem = (sep == std::string::npos) ? p : p.substr(sep + 1);
    const size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos) stem = stem.substr(0, dot);
    const std::string out = dir + "\\" + stem + "_frames";
    ensure_dir_exists(out);

    const size_t total = an.frames.size();
    const size_t cnt = std::min<size_t>(total, 500);   // 再多就是海量小文件了
    const char* ext = (an.codec == esx::Codec::H265) ? "h265" : "h264";
    size_t ok = 0;
    std::string err;
    for (size_t i = 0; i < cnt; ++i) {
        char name[1024];
        std::snprintf(name, sizeof(name), "%s\\frame_%05zu.%s", out.c_str(), i, ext);
        if (!esx::export_frame(an, i, name, err)) break;
        ++ok;
    }
    export_status = "已切分 " + std::to_string(ok) + " 帧";
    if (cnt < total)
        export_status += "（共 " + std::to_string(total) + " 帧，只导前 500）";
}

void App::rebuild_filter() {
    visible.clear();
    if (!loaded) return;
    const auto& nals = an.table.nals;
    if (filter_type == -2) {
        visible.resize(nals.size());
        for (size_t i = 0; i < nals.size(); ++i) visible[i] = static_cast<uint32_t>(i);
    } else {
        visible.reserve(nals.size() / 4 + 16);
        for (size_t i = 0; i < nals.size(); ++i)
            if (nals[i].type == filter_type) visible.push_back(static_cast<uint32_t>(i));
    }
    filter_dirty = false;
}

void App::draw() {
    poll_worker();

    if (!busy.load() && ImGui::GetIO().KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        std::string p = open_file_dialog();
        if (!p.empty()) open_file(p);
    }
    // 逐帧步进
    if (loaded && !busy.load() && !ImGui::GetIO().WantTextInput) {
        if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) step_frame(-1);
        if (ImGui::IsKeyPressed(ImGuiKey_RightArrow)) step_frame(1);
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
    ImGui::Begin("##main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                 ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollbar);

    draw_toolbar();

    // 扫描中：整屏只画进度，绝不碰 an（后台线程正在写）
    if (busy.load()) {
        ImGui::Dummy(ImVec2(0, 90));
        const int dots = 1 + static_cast<int>(ImGui::GetTime() * 2.5) % 3;
        char msg[64];
        std::snprintf(msg, sizeof(msg), "扫描中%.*s", dots, "...");
        center_text(msg);
        ImGui::Dummy(ImVec2(0, 8));
        char sub[160];
        std::snprintf(sub, sizeof(sub), "%.1f s", ImGui::GetTime() - busy_since);
        center_text(sub);
        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    // 没打开文件时走欢迎页，不显示空表格
    if (!loaded) {
        draw_welcome();
        ImGui::End();
        ImGui::PopStyleVar();
        return;
    }

    const float status_h = ImGui::GetTextLineHeightWithSpacing() + 6.0f;
    const float body_h = std::max(120.0f, ImGui::GetContentRegionAvail().y - status_h);
    const float avail_w = ImGui::GetContentRegionAvail().x;
    float left_w = avail_w * split_ratio;
    left_w = std::max(240.0f, std::min(left_w, avail_w - 300.0f));

    ImGui::BeginChild("##left", ImVec2(left_w, body_h), ImGuiChildFlags_Border);
    draw_nal_list(left_w);
    ImGui::EndChild();

    // 可拖动的分隔条
    ImGui::SameLine(0.0f, 2.0f);
    ImGui::InvisibleButton("##splitter", ImVec2(5.0f, body_h));
    if (ImGui::IsItemActive() && avail_w > 1.0f) {
        split_ratio += ImGui::GetIO().MouseDelta.x / avail_w;
        split_ratio = std::max(0.15f, std::min(split_ratio, 0.78f));
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    {
        const ImVec2 rmin = ImGui::GetItemRectMin();
        const bool hot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        ImGui::GetWindowDrawList()->AddRectFilled(
            rmin, ImVec2(rmin.x + 5.0f, rmin.y + body_h),
            hot ? ImGui::GetColorU32(ImGuiCol_SeparatorActive)
                : ImGui::GetColorU32(ImGuiCol_Separator));
    }
    ImGui::SameLine(0.0f, 2.0f);

    ImGui::BeginChild("##right", ImVec2(0, body_h), ImGuiChildFlags_Border);
    draw_detail();
    ImGui::EndChild();

    draw_statusbar();

    ImGui::End();
    ImGui::PopStyleVar();
}

void App::draw_welcome() {
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::Dummy(ImVec2(0, avail.y * 0.15f));

    auto centered = [&](const char* text) {
        const float w = ImGui::CalcTextSize(text).x;
        if (avail.x > w) ImGui::SetCursorPosX((avail.x - w) * 0.5f);
        ImGui::TextUnformatted(text);
    };

    if (font_title) ImGui::PushFont(font_title);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.91f, 0.95f, 1.0f));
    centered("码流分析器");
    ImGui::PopStyleColor();
    if (font_title) ImGui::PopFont();

    ImGui::Dummy(ImVec2(0, 8));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.52f, 0.52f, 0.58f, 1.0f));
    centered("H.264 / H.265 · 裸流与 MP4 / MPEG-TS 容器");
    ImGui::PopStyleColor();

    ImGui::Dummy(ImVec2(0, 28));

    const ImVec2 bsz(140.0f, 38.0f);
    ImGui::SetCursorPosX((avail.x - bsz.x) * 0.5f);
    if (ImGui::Button("打开文件", bsz)) {
        std::string p = open_file_dialog();
        if (!p.empty()) open_file(p);
    }

    ImGui::Dummy(ImVec2(0, 16));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.45f, 0.50f, 1.0f));
    centered("或把文件拖进窗口 · Ctrl+O");
    ImGui::PopStyleColor();
}

void App::draw_toolbar() {
    const float line_h = ImGui::GetFrameHeight();
    const float bar_h = loaded ? (line_h * 2.0f + 14.0f) : (line_h + 12.0f);
    ImGui::BeginChild("##toolbar", ImVec2(0, bar_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar);

    const bool dis = busy.load();
    if (dis) ImGui::BeginDisabled();
    if (ImGui::Button("打开文件", ImVec2(88, 0))) {
        std::string p = open_file_dialog();
        if (!p.empty()) open_file(p);
    }
    if (dis) ImGui::EndDisabled();
    ImGui::SameLine();

    if (!loaded) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("拖入 .h264 / .h265 / .mp4 / .ts 文件，或点左侧按钮");
    } else {
        const std::string& p = an.opt.path;
        const size_t sep = p.find_last_of("/\\");
        const std::string base_name = (sep == std::string::npos) ? p : p.substr(sep + 1);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(base_name.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", p.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("%s", human_size(static_cast<double>(an.file_size)).c_str());

        // 导出菜单推到右端
        const float bw = 76.0f;
        const float remain = ImGui::GetContentRegionAvail().x;
        if (remain > bw + 8.0f)
            ImGui::SameLine(ImGui::GetCursorPosX() + remain - bw);
        else
            ImGui::SameLine();
        // 导出入口：切到参数集页，那里有常驻的按钮组（不依赖 popup 定位）
        if (ImGui::Button("导出", ImVec2(bw, 0))) pending_tab = 1;
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("在参数集页底部");
    }

    // 第二行：结构化信息
    if (loaded) {
        const int w = an.sps_list.empty() ? 0 : an.sps_list[0].width;
        const int h = an.sps_list.empty() ? 0 : an.sps_list[0].height;
        const double fps = an.sps_list.empty() ? 0.0 : an.sps_list[0].fps;
        char res[40], fpsbuf[40], nalbuf[40], frmbuf[40];

        info_chip("编码", esx::codec_name(an.codec), ImVec4(0.56f, 0.80f, 0.98f, 1.0f));
        if (w && h) {
            std::snprintf(res, sizeof(res), "%dx%d", w, h);
            info_chip("分辨率", res, ImVec4(0.66f, 0.88f, 0.66f, 1.0f));
        }
        if (fps > 0) {
            std::snprintf(fpsbuf, sizeof(fpsbuf), "%.3f fps", fps);
            info_chip("帧率", fpsbuf, ImVec4(0.66f, 0.88f, 0.66f, 1.0f));
        }
        std::snprintf(nalbuf, sizeof(nalbuf), "%zu", an.table.nals.size());
        info_chip("NAL", nalbuf, ImVec4(0.86f, 0.86f, 0.90f, 1.0f));
        std::snprintf(frmbuf, sizeof(frmbuf), "%zu", an.frames.size());
        info_chip("帧", frmbuf, ImVec4(0.86f, 0.86f, 0.90f, 1.0f));
        if (an.container != esx::Container::Raw)
            info_chip("容器", esx::container_name(an.container), ImVec4(0.90f, 0.78f, 0.52f, 1.0f));
    }
    ImGui::EndChild();
}

void App::draw_nal_list(float) {
    if (filter_dirty) rebuild_filter();

    ImGui::SetNextItemWidth(-1.0f);
    char cur[80];
    if (filter_type >= 0)
        std::snprintf(cur, sizeof(cur), "%d  %s", filter_type, esx::nal_name(an.codec, filter_type));
    else
        std::snprintf(cur, sizeof(cur), "全部类型 (%zu)", an.table.nals.size());

    if (ImGui::BeginCombo("##ftype", cur)) {
        char all[80];
        std::snprintf(all, sizeof(all), "全部类型 (%zu)", an.table.nals.size());
        if (ImGui::Selectable(all, filter_type == -2)) { filter_type = -2; filter_dirty = true; }
        for (const auto& kv : an.per_type) {
            char lbl[80];
            std::snprintf(lbl, sizeof(lbl), "%d  %s  (%llu)", kv.first, esx::nal_name(an.codec, kv.first),
                          static_cast<unsigned long long>(kv.second.count));
            if (ImGui::Selectable(lbl, filter_type == kv.first)) {
                filter_type = kv.first;
                filter_dirty = true;
            }
        }
        ImGui::EndCombo();
    }

    if (ImGui::BeginTable("##nlt", 4, kTableFlags, ImVec2(0, 0))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 54.0f);
        ImGui::TableSetupColumn("偏移", ImGuiTableColumnFlags_WidthFixed, 88.0f);
        ImGui::TableSetupColumn("大小", ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn("帧/类型", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(visible.size()));
        while (clip.Step()) {
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
                const uint32_t ni = visible[static_cast<size_t>(r)];
                const esx::NalUnit& u = an.table.nals[ni];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                char id[24];
                std::snprintf(id, sizeof(id), "%u", ni);
                if (ImGui::Selectable(id, selected == static_cast<int>(ni),
                                      ImGuiSelectableFlags_SpanAllColumns))
                    selected = static_cast<int>(ni);
                char b[32];
                ImGui::TableSetColumnIndex(1);
                std::snprintf(b, sizeof(b), "%llu", static_cast<unsigned long long>(u.off));
                right_text(b);
                ImGui::TableSetColumnIndex(2);
                std::snprintf(b, sizeof(b), "%s", human_size(static_cast<double>(u.size)).c_str());
                right_text(b);
                ImGui::TableSetColumnIndex(3);
                // slice 显示帧类型（I/P/B）而不是 NAL 名 —— "SLICE_NIDR" 对排查没意义，
                // 非 slice 的 NAL 仍然显示 SPS/PPS/SEI 这类名字
                const bool is_slice = (an.codec == esx::Codec::H264)
                                          ? (u.type >= 1 && u.type <= 5)
                                          : (u.type <= 31);
                if (is_slice) {
                    const char ft = frame_type_of_nal(ni);
                    ImVec4 fc(0.72f, 0.72f, 0.76f, 1.0f);
                    if (ft == 'I') fc = ImVec4(0.94f, 0.43f, 0.39f, 1.0f);
                    else if (ft == 'B') fc = ImVec4(0.45f, 0.80f, 0.95f, 1.0f);
                    else if (ft == 'P') fc = ImVec4(0.62f, 0.85f, 0.55f, 1.0f);
                    ImGui::TextColored(fc, "%c", ft);
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s", esx::nal_name(an.codec, u.type));
                } else {
                    ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(nal_type_color(an.codec, u.type)),
                                       "%s", esx::nal_name(an.codec, u.type));
                }
            }
        }
        ImGui::EndTable();
    }
}

void App::draw_detail() {
    if (!loaded) {
        ImGui::Dummy(ImVec2(0, 60));
        center_text("还没有加载码流");
        return;
    }
    if (ImGui::BeginTabBar("##dt")) {
        ImGuiTabItemFlags f[4] = {0, 0, 0, 0};
        if (pending_tab >= 0 && pending_tab < 4) f[pending_tab] = ImGuiTabItemFlags_SetSelected;
        if (ImGui::BeginTabItem("十六进制", nullptr, f[0])) { draw_hex(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("参数集", nullptr, f[1])) { draw_params_tab(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("帧", nullptr, f[2])) { draw_frames_tab(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("预览", nullptr, f[3])) { draw_preview(); ImGui::EndTabItem(); }
        pending_tab = -1;
        ImGui::EndTabBar();
    }
}

void App::draw_hex() {
    if (selected < 0 || selected >= static_cast<int>(an.table.nals.size())) {
        ImGui::Dummy(ImVec2(0, 40));
        center_text("在左侧选一个 NAL");
        return;
    }
    const esx::NalUnit& u = an.table.nals[static_cast<size_t>(selected)];
    // 索引里的 off/size 只覆盖 NAL 载荷，起始码（AVCC 下是长度字段）在它前面。
    // hex 视图按"完整记录"显示，否则跟文件里的字节对不上
    const bool has_sc = (u.sc_len >= 2 && u.sc_len <= 4 && u.off >= u.sc_len);
    const size_t sc = has_sc ? u.sc_len : 0;

    ImGui::Text("NAL #%d   offset %llu   size %u   type %u (%s)", selected,
                static_cast<unsigned long long>(u.off), u.size, static_cast<unsigned>(u.type),
                esx::nal_name(an.codec, u.type));
    if (sc) {
        ImGui::SameLine();
        ImGui::TextDisabled("· 含%s %zu B，hex 从 %llu 起",
                            (an.table.format == esx::StreamFormat::Avcc) ? "长度字段" : "起始码",
                            sc, static_cast<unsigned long long>(u.off - sc));
    }

    // SEI 直接解析成字段，省得在十六进制里数偏移
    if (esx::is_sei_nal(an.codec, u.type)) {
        std::vector<esx::SeiPayload> payloads;
        const int hl = (an.codec == esx::Codec::H264) ? 1 : 2;
        if (esx::parse_sei(an.codec, an.base + u.off, u.size, hl, payloads)) {
            ImGui::Separator();
            for (const auto& p : payloads) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.78f, 0.95f, 1.0f));
                ImGui::Text("SEI[%d] %s   %d bytes", p.type, p.name.c_str(), p.size);
                ImGui::PopStyleColor();
                if (!p.text.empty()) ImGui::TextWrapped("%s", p.text.c_str());
                if (!p.detail.empty()) ImGui::TextWrapped("%s", p.detail.c_str());
            }
        }
    }

    ImGui::Separator();

    const size_t start = u.off - sc;
    const size_t total = u.size + sc;
    const size_t limit = std::min<size_t>(total, 64 * 1024);
    const uint8_t* p = an.base + start;
    const int rows = static_cast<int>((limit + 15) / 16);

    ImGui::PushFont(font_mono);
    ImGui::BeginChild("##hex", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);
    ImGuiListClipper clip;
    clip.Begin(rows);
    while (clip.Step()) {
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
            const size_t base = static_cast<size_t>(r) * 16;
            char hex[16 * 3 + 4] = {0};
            char asc[20] = {0};
            for (int j = 0; j < 16; ++j) {
                if (base + static_cast<size_t>(j) < limit) {
                    const uint8_t b = p[base + static_cast<size_t>(j)];
                    std::snprintf(hex + j * 3, 4, "%02X ", b);
                    asc[j] = (b >= 32 && b < 127) ? static_cast<char>(b) : '.';
                } else {
                    std::memcpy(hex + j * 3, "   ", 3);
                    asc[j] = ' ';
                }
            }
            ImGui::Text("%08llX  %s |%s|", static_cast<unsigned long long>(start + base), hex, asc);
        }
    }
    ImGui::EndChild();
    ImGui::PopFont();

    if (total > limit)
        ImGui::TextDisabled("仅显示前 %s / 共 %zu 字节", human_size(static_cast<double>(limit)).c_str(), total);
}

void App::step_frame(int dir) {
    if (an.frames.empty()) return;
    int fi = (selected >= 0) ? frame_index_of_nal(static_cast<uint32_t>(selected)) : -1;
    if (fi < 0) fi = 0;
    else fi += dir;
    if (fi < 0) fi = 0;
    const int last = static_cast<int>(an.frames.size()) - 1;
    if (fi > last) fi = last;
    selected = static_cast<int>(an.frames[static_cast<size_t>(fi)].nal_idx);
    preview_frame = -1;      // 强制重解
}

void App::draw_preview() {
    if (!esx::preview_supported()) {
        ImGui::Dummy(ImVec2(0, 60));
        center_text("这个构建没有启用帧预览");
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.50f, 0.50f, 0.55f, 1.0f));
        center_text("编译时加 -DFFMPEG_ROOT=<静态 FFmpeg 目录> 即可开启");
        ImGui::PopStyleColor();
        return;
    }

    if (selected < 0) {
        ImGui::Dummy(ImVec2(0, 60));
        center_text("在左侧选中一个 NAL，这里显示它所属的帧");
        return;
    }

    const int fi = frame_index_of_nal(static_cast<uint32_t>(selected));
    if (fi < 0) {
        ImGui::Dummy(ImVec2(0, 60));
        center_text("选中的 NAL 不属于任何帧");
        return;
    }

    // 换帧才重新解码
    if (preview_frame != fi) {
        preview_frame = fi;
        std::string err;
        if (!previewer.decode(an, static_cast<size_t>(fi), preview_img, err)) {
            preview_err = err;
            preview_tex = 0;
        } else {
            preview_err.clear();
            preview_tex = gui_upload_texture(preview_img.bgra.data(), preview_img.width,
                                             preview_img.height);
        }
    }

    if (!preview_err.empty()) {
        ImGui::Dummy(ImVec2(0, 20));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.55f, 0.45f, 1.0f));
        ImGui::TextWrapped("%s", preview_err.c_str());
        ImGui::PopStyleColor();
        if (ImGui::Button("重试")) {
            preview_frame = -1;
            preview_err.clear();
        }
        return;
    }

    if (!preview_tex || preview_img.width <= 0) {
        center_text("解码中…");
        return;
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float max_w = std::max(64.0f, avail.x - 8.0f);
    const float max_h = std::max(64.0f, avail.y - 46.0f);
    float scale = std::min(max_w / static_cast<float>(preview_img.width),
                           max_h / static_cast<float>(preview_img.height));
    if (scale > 1.0f) scale = 1.0f;      // 不放大，避免糊
    const ImVec2 sz(static_cast<float>(preview_img.width) * scale,
                    static_cast<float>(preview_img.height) * scale);

    const ImVec2 cur = ImGui::GetCursorPos();
    ImGui::SetCursorPosX(cur.x + (avail.x - sz.x) * 0.5f);
    ImGui::Image(preview_tex, sz);
    ImGui::TextDisabled("帧 %d   %c   %dx%d   （按 ← → 可逐帧步进）", fi,
                        an.frames[static_cast<size_t>(fi)].type, preview_img.width,
                        preview_img.height);
}

void App::draw_params_tab() {
    ImGui::BeginChild("##params");    if (!an.sps_list.empty()) {
        ImGui::SeparatorText("SPS");
        for (const auto& e : an.sps_list)
            ImGui::Text("SPS#%d   %dx%d   %s   ×%d", e.id, e.width, e.height, e.detail.c_str(), e.count);
    }
    if (!an.pps_list.empty()) {
        ImGui::SeparatorText("PPS");
        for (const auto& e : an.pps_list)
            ImGui::Text("PPS#%d   %s", e.id, e.detail.c_str());
    }
    if (!an.warnings.empty()) {
        ImGui::SeparatorText("告警");
        for (const auto& w : an.warnings) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.30f, 1.0f));
            ImGui::TextWrapped("! %s", w.c_str());
            ImGui::PopStyleColor();
        }
    }

    if (!an.sei_list.empty()) {
        ImGui::SeparatorText("SEI");
        for (const auto& e : an.sei_list) {
            ImGui::Text("type %d   %s   ×%llu   %s", e.type, e.name.c_str(),
                        static_cast<unsigned long long>(e.count),
                        human_size(static_cast<double>(e.bytes)).c_str());
            if (!e.sample.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.60f, 0.60f, 0.64f, 1.0f));
                ImGui::TextWrapped("    %s", e.sample.c_str());
                ImGui::PopStyleColor();
            }
        }
    }

    if (an.seq_step) {
        ImGui::SeparatorText("帧连续性");
        if (an.frame_gaps) {
            ImGui::TextColored(ImVec4(0.95f, 0.45f, 0.40f, 1.0f), "%llu 处断点（正常步长 %llu）",
                               static_cast<unsigned long long>(an.frame_gaps),
                               static_cast<unsigned long long>(an.seq_step));
            std::string s;
            for (size_t i = 0; i < an.gap_frames.size() && i < 12; ++i) {
                if (i) s += ", ";
                s += "#" + std::to_string(an.gap_frames[i]);
            }
            if (!s.empty()) ImGui::TextDisabled("%s", s.c_str());
        } else {
            ImGui::Text("连续（步长 %llu）", static_cast<unsigned long long>(an.seq_step));
        }
    }

    ImGui::SeparatorText("NAL 类型分布");
    if (ImGui::BeginTable("##dist", 4,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("type", ImGuiTableColumnFlags_WidthFixed, 50.0f);
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthFixed, 150.0f);
        ImGui::TableSetupColumn("count", ImGuiTableColumnFlags_WidthFixed, 110.0f);
        ImGui::TableSetupColumn("bytes", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto& kv : an.per_type) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%d", kv.first);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(esx::nal_name(an.codec, kv.first));
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu", static_cast<unsigned long long>(kv.second.count));
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s", human_size(static_cast<double>(kv.second.bytes)).c_str());
        }
        ImGui::EndTable();
    }

    ImGui::SeparatorText("码率");
    {
        const auto& fr = an.frame_list();
        const double fps = an.sps_list.empty() ? 0.0 : an.sps_list[0].fps;
        if (fr.size() < 4 || fps <= 0.0) {
            ImGui::TextDisabled("数据不足（需要 SPS 里的帧率信息）");
        } else {
            // 按秒切桶，每桶算这一秒的实际码率
            const size_t per_sec = static_cast<size_t>(std::max(1.0, fps));
            std::vector<double> bps;
            bps.reserve(fr.size() / per_sec + 1);
            for (size_t i = 0; i < fr.size(); i += per_sec) {
                const size_t j = std::min(fr.size(), i + per_sec);
                uint64_t sum = 0;
                for (size_t k = i; k < j; ++k) sum += fr[k].bytes;
                const double sec = static_cast<double>(j - i) / fps;
                bps.push_back(static_cast<double>(sum) * 8.0 / std::max(1e-6, sec));
            }
            double sum = 0.0, mx = 0.0, mn = 1e18;
            size_t mx_i = 0;
            for (size_t i = 0; i < bps.size(); ++i) {
                sum += bps[i];
                if (bps[i] > mx) { mx = bps[i]; mx_i = i; }
                if (bps[i] < mn) mn = bps[i];
            }
            const double avg = sum / static_cast<double>(bps.size());
            const double ratio = avg > 0.0 ? mx / avg : 0.0;

            auto mbit = [](double v) {
                char b[32];
                std::snprintf(b, sizeof(b), "%.2f Mbps", v / 1e6);
                return std::string(b);
            };
            ImGui::Text("平均 %s   峰值 %s（第 %zu 秒）   最低 %s",
                        mbit(avg).c_str(), mbit(mx).c_str(), mx_i, mbit(mn).c_str());
            if (ratio < 1.25)
                ImGui::TextColored(ImVec4(0.62f, 0.85f, 0.55f, 1.0f),
                                   "编码方式：接近 CBR（峰值/平均 x%.2f）", ratio);
            else
                ImGui::TextColored(ImVec4(0.95f, 0.78f, 0.42f, 1.0f),
                                   "编码方式：VBR（峰值/平均 x%.2f）", ratio);

            // 每秒码率柱状图
            const float w = ImGui::GetContentRegionAvail().x;
            const float h = 54.0f;
            const ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(23, 23, 26, 255));
            const size_t nb = bps.size();
            const float bw = w / static_cast<float>(nb);
            for (size_t i = 0; i < nb; ++i) {
                const float bh = mx > 0.0 ? static_cast<float>(bps[i] / mx) * (h - 4.0f) : 0.0f;
                dl->AddRectFilled(ImVec2(p0.x + static_cast<float>(i) * bw, p0.y + h - bh),
                                  ImVec2(p0.x + static_cast<float>(i + 1) * bw - 1.0f, p0.y + h),
                                  bps[i] == mx ? IM_COL32(238, 104, 94, 235)
                                               : IM_COL32(96, 164, 232, 220));
            }
            dl->AddRect(p0, ImVec2(p0.x + w, p0.y + h), IM_COL32(70, 70, 76, 255));
            ImGui::Dummy(ImVec2(w, h));
            ImGui::TextDisabled("%zu 秒，每根柱子一秒（红 = 峰值）", nb);
        }
    }

    ImGui::SeparatorText("导出");
    if (ImGui::Button("当前帧")) do_export_frame();
    ImGui::SameLine();
    if (ImGui::Button("整个码流（Annex-B）")) do_export_stream();
    ImGui::SameLine();
    if (ImGui::Button("NAL 索引 CSV")) do_export_csv();
    ImGui::SameLine();
    if (ImGui::Button("按帧切分（前 500 帧）")) do_split_frames();
    if (selected < 0)
        ImGui::TextDisabled("提示：导出当前帧需要先在左侧选中一个 NAL");
    ImGui::EndChild();
}

void App::draw_frames_tab() {
    const auto& fr = an.frame_list();
    if (fr.empty()) {
        center_text("没有解析到帧（可能缺 SPS/PPS）");
        return;
    }

    // ---- 帧大小波形 ----
    ImGui::Text("帧 %zu   I=%llu  P=%llu  B=%llu   平均 %s", fr.size(),
                static_cast<unsigned long long>(an.i_frames),
                static_cast<unsigned long long>(an.p_frames),
                static_cast<unsigned long long>(an.b_frames),
                human_size(static_cast<double>(an.file_size) / static_cast<double>(fr.size())).c_str());
    if (an.gop_cnt)
        ImGui::Text("GOP  min %llu  avg %.1f  max %llu", static_cast<unsigned long long>(an.gop_min),
                    static_cast<double>(an.gop_sum) / static_cast<double>(an.gop_cnt),
                    static_cast<unsigned long long>(an.gop_max));

    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 sz(w, chart_h);
    ImGui::InvisibleButton("##chart", sz);
    const bool hovered = ImGui::IsItemHovered();

    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
    dl->AddRectFilled(p0, p1, IM_COL32(23, 23, 26, 255));

    uint64_t mx = 1;
    for (const auto& f : fr) mx = std::max<uint64_t>(mx, f.bytes);

    // 水平网格 + 刻度
    for (int k = 1; k <= 3; ++k) {
        const float y = p0.y + sz.y * static_cast<float>(k) / 4.0f;
        dl->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), IM_COL32(58, 58, 64, 140));
        char lb[32];
        std::snprintf(lb, sizeof(lb), "%s",
                      human_size(static_cast<double>(mx) * (4 - k) / 4.0).c_str());
        dl->AddText(ImVec2(p0.x + 4.0f, y - ImGui::GetTextLineHeight() - 1.0f),
                    IM_COL32(128, 128, 138, 210), lb);
    }
    dl->AddRect(p0, p1, IM_COL32(70, 70, 76, 255));

    const int cols = static_cast<int>(w);
    for (int x = 0; x < cols; ++x) {
        const size_t a = static_cast<size_t>(static_cast<double>(x) / cols * static_cast<double>(fr.size()));
        size_t b = static_cast<size_t>(static_cast<double>(x + 1) / cols * static_cast<double>(fr.size()));
        if (b <= a) b = a + 1;
        if (b > fr.size()) b = fr.size();
        uint64_t lo = UINT64_MAX, hi = 0;
        for (size_t i = a; i < b; ++i) {
            lo = std::min<uint64_t>(lo, fr[i].bytes);
            hi = std::max<uint64_t>(hi, fr[i].bytes);
        }
        if (hi == 0) continue;
        const float y_hi = p1.y - static_cast<float>(static_cast<double>(hi) / mx) * (sz.y - 6.0f) - 3.0f;
        float y_lo = p1.y - static_cast<float>(static_cast<double>(lo) / mx) * (sz.y - 6.0f) - 3.0f;
        if (y_lo - y_hi < 1.0f) y_lo = y_hi + 1.0f;
        // 用矩形而不是线：1px 线会有抗锯齿间隙，看起来发虚
        dl->AddRectFilled(ImVec2(p0.x + x, y_hi), ImVec2(p0.x + x + 1.0f, p1.y - 1.0f),
                          IM_COL32(60, 118, 186, 60));
        dl->AddRectFilled(ImVec2(p0.x + x, y_hi), ImVec2(p0.x + x + 1.0f, y_lo),
                          IM_COL32(120, 180, 246, 235));
    }

    // 当前选中帧的竖线
    if (frame_sel >= 0 && frame_sel < static_cast<int>(fr.size())) {
        const float gx = p0.x + sz.x * static_cast<float>(frame_sel) / static_cast<float>(fr.size());
        dl->AddLine(ImVec2(gx, p0.y), ImVec2(gx, p1.y), IM_COL32(255, 208, 96, 210), 1.5f);
    }

    int hover_frame = -1;
    if (hovered) {
        const float rel = (ImGui::GetIO().MousePos.x - p0.x) / sz.x;
        hover_frame = static_cast<int>(rel * static_cast<double>(fr.size()));
        hover_frame = std::max(0, std::min(hover_frame, static_cast<int>(fr.size()) - 1));
        const auto& f = fr[static_cast<size_t>(hover_frame)];
        const float gx = p0.x + rel * sz.x;
        dl->AddLine(ImVec2(gx, p0.y), ImVec2(gx, p1.y), IM_COL32(240, 200, 90, 160));
        ImGui::SetTooltip("帧 #%d  type %c  %s  %u NAL", hover_frame, f.type,
                          human_size(static_cast<double>(f.bytes)).c_str(), f.nal_count);
        if (ImGui::IsItemClicked()) {
            frame_sel = hover_frame;
            frame_follow = true;
        }
    }

    // ---- POC 序列 ----
    if (fr.size() > 2) {
        ImGui::Dummy(ImVec2(0, 4));
        ImGui::TextDisabled("POC 序列（解码顺序；锯齿是 B 帧重排序导致的正常现象，断档才是丢帧）");
        const ImVec2 q0 = ImGui::GetCursorScreenPos();
        const float ph = 76.0f;
        const float pw = ImGui::GetContentRegionAvail().x;
        ImGui::InvisibleButton("##pocchart", ImVec2(pw, ph));
        ImDrawList* dl2 = ImGui::GetWindowDrawList();
        dl2->AddRectFilled(q0, ImVec2(q0.x + pw, q0.y + ph), IM_COL32(23, 23, 26, 255));

        const int limit = std::min<int>(static_cast<int>(fr.size()), 4000);
        int maxp = 1;
        for (int i = 0; i < limit; ++i)
            maxp = std::max(maxp, std::max(0, fr[static_cast<size_t>(i)].poc));

        for (int k = 1; k <= 3; ++k) {
            const float y = q0.y + ph * static_cast<float>(k) / 4.0f;
            dl2->AddLine(ImVec2(q0.x, y), ImVec2(q0.x + pw, y), IM_COL32(58, 58, 64, 140));
        }
        {
            char lb[24];
            std::snprintf(lb, sizeof(lb), "%d", maxp);
            dl2->AddText(ImVec2(q0.x + 4.0f, q0.y + 2.0f), IM_COL32(128, 128, 138, 210), lb);
        }
        dl2->AddRect(q0, ImVec2(q0.x + pw, q0.y + ph), IM_COL32(70, 70, 76, 255));

        for (int i = 1; i < limit; ++i) {
            const int pa = fr[static_cast<size_t>(i - 1)].poc;
            const int pb = fr[static_cast<size_t>(i)].poc;
            if (pa < 0 || pb < 0) continue;
            const float x0 = q0.x + pw * static_cast<float>(i - 1) / static_cast<float>(limit - 1);
            const float x1 = q0.x + pw * static_cast<float>(i) / static_cast<float>(limit - 1);
            const float y0 = q0.y + ph - 2.0f - static_cast<float>(pa) / maxp * (ph - 4.0f);
            const float y1 = q0.y + ph - 2.0f - static_cast<float>(pb) / maxp * (ph - 4.0f);
            dl2->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), IM_COL32(212, 186, 96, 220), 1.0f);
        }
        if (limit < static_cast<int>(fr.size()))
            ImGui::TextDisabled("仅绘制前 %d 帧（共 %zu）", limit, fr.size());
    }

    // ---- 帧表 ----
    if (ImGui::BeginTable("##ft", 5, kTableFlags | ImGuiTableFlags_ScrollY, ImVec2(0, 0))) {
        ImGui::TableSetupColumn("#", ImGuiTableColumnFlags_WidthFixed, 62.0f);
        ImGui::TableSetupColumn("type", ImGuiTableColumnFlags_WidthFixed, 44.0f);
        ImGui::TableSetupColumn("bytes", ImGuiTableColumnFlags_WidthFixed, 92.0f);
        ImGui::TableSetupColumn("NAL", ImGuiTableColumnFlags_WidthFixed, 56.0f);
        ImGui::TableSetupColumn("poc", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableHeadersRow();

        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(fr.size()));
        while (clip.Step()) {
            for (int r = clip.DisplayStart; r < clip.DisplayEnd; ++r) {
                const auto& f = fr[static_cast<size_t>(r)];
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                char id[24];
                std::snprintf(id, sizeof(id), "%d", r);
                if (ImGui::Selectable(id, frame_sel == r, ImGuiSelectableFlags_SpanAllColumns))
                    frame_sel = r;
                ImGui::TableSetColumnIndex(1);
                const ImVec4 c = (f.type == 'I') ? ImVec4(0.95f, 0.45f, 0.40f, 1.0f)
                               : (f.type == 'B') ? ImVec4(0.45f, 0.80f, 0.95f, 1.0f)
                                                 : ImVec4(0.62f, 0.85f, 0.55f, 1.0f);
                ImGui::TextColored(c, "%c", f.type);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%s", human_size(static_cast<double>(f.bytes)).c_str());
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%u", f.nal_count);
                ImGui::TableSetColumnIndex(4);
                ImGui::Text("%d", f.poc);
            }
        }
        ImGui::EndTable();
    }

    // 选中帧 → 跳到它第一个 NAL
    if (frame_follow && frame_sel >= 0 && frame_sel < static_cast<int>(fr.size())) {
        const uint64_t ni = fr[static_cast<size_t>(frame_sel)].nal_idx;
        if (ni < an.table.nals.size()) selected = static_cast<int>(ni);
        frame_follow = false;
    }
}

void App::draw_statusbar() {
    ImGui::Separator();
    char buf[256];
    if (loaded) {
        const double mb = static_cast<double>(an.file_size) / (1024.0 * 1024.0);
        const double tput = an.table.scan_ms > 0 ? mb / (an.table.scan_ms / 1000.0) : 0.0;
        std::snprintf(buf, sizeof(buf), "扫描 %.1f ms  %.0f MiB/s   私有内存 %s   索引 %s",
                      an.table.scan_ms, tput,
                      human_size(static_cast<double>(esx::peak_private_bytes())).c_str(),
                      human_size(static_cast<double>(an.table.nals.size() * sizeof(esx::NalUnit))).c_str());
        ImGui::TextDisabled("%s", buf);
        ImGui::SameLine();
        ImGui::TextDisabled("| %s", status.c_str());
        if (!export_status.empty()) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "| %s", export_status.c_str());
        }
    } else {
        ImGui::TextDisabled("未加载");
    }
}

void ensure_dir_exists(const std::string& utf8_path) {
#ifdef _WIN32
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return;
    std::wstring w(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8_path.c_str(), -1, &w[0], wlen);
    _wmkdir(w.c_str());
#else
    (void)utf8_path;
#endif
}

std::string save_file_dialog(const wchar_t* filter, const wchar_t* def_ext,
                             const char* default_name) {
#ifdef _WIN32
    wchar_t buf[4096] = {0};
    if (default_name && *default_name)
        MultiByteToWideChar(CP_UTF8, 0, default_name, -1, buf, 4096);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 4096;
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return std::string();

    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
#else
    (void)filter; (void)def_ext; (void)default_name;
    return std::string();
#endif
}

std::string open_file_dialog() {
#ifdef _WIN32
    wchar_t buf[4096] = {0};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = GetActiveWindow();
    ofn.lpstrFilter =
        L"码流 / 容器 (*.h264;*.h265;*.mp4;*.ts;*.mkv;*.mpg;*.vob;*.ps)\0"
        L"*.h264;*.h265;*.264;*.265;*.hevc;*.avc;*.mp4;*.ts;*.mkv;*.mpg;*.mpeg;*.vob;*.ps;*.bin\0"
        L"裸流 (*.h264;*.h265;*.264;*.265;*.hevc;*.avc;*.bin)\0"
        L"*.h264;*.h265;*.264;*.265;*.hevc;*.avc;*.bin\0"
        L"所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 4096;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return std::string();

    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
#else
    return std::string();
#endif
}

} // namespace gui
