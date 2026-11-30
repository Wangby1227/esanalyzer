#include "analyze.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

void usage() {
    std::printf(
        "esanalyzer - Annex-B elementary stream analyzer\n"
        "\n"
        "usage: esanalyzer <file.h264|file.h265|*.bin> [options]\n"
        "\n"
        "  --csv <path>     export the NAL index as CSV\n"
        "  --export-es <p>  write a normalized Annex-B copy (AVCC -> Annex-B)\n"
        "  --split-frames <dir>  export the first --head frames as separate files\n"
        "  --diff <file>    compare structure against another stream\n"
        "  --nals           dump NAL units (first --head entries)\n"
        "  --frames         dump access units / frames\n"
        "  --dump <idx>     hex dump one NAL unit by index\n"
        "  --head <n>       how many rows to dump (default 20)\n"
        "  --threads <n>    scan threads (default: hardware concurrency)\n"
        "  --avcc           force AVCC (length-prefixed) parsing\n"
        "  --annexb         force Annex-B parsing\n"
        "  --h264 | --h265  force codec instead of auto-detect\n"
        "  -h, --help       this help\n"
        "\n"
        "notes: the file is memory-mapped and never fully loaded, so multi-GB\n"
        "       streams are fine. index costs 16 bytes per NAL unit.\n");
}

std::string basename_of(const std::string& p) {
    size_t i = p.find_last_of("/\\");
    return (i == std::string::npos) ? p : p.substr(i + 1);
}

void dump_nal(const esx::Analysis& an, size_t idx) {
    const esx::NalUnit& u = an.table.nals[idx];
    std::printf("\n NAL #%zu  offset=%llu  size=%u  type=%u (%s)\n", idx,
                static_cast<unsigned long long>(u.off), u.size,
                static_cast<unsigned>(u.type), esx::nal_name(an.codec, u.type));
    const uint8_t* p = an.base + u.off;
    const size_t limit = u.size < 1024 ? u.size : 1024;
    for (size_t i = 0; i < limit; i += 16) {
        std::printf("  %08llx  ", static_cast<unsigned long long>(u.off + i));
        for (size_t j = 0; j < 16; ++j) {
            if (i + j < limit) std::printf("%02X ", p[i + j]);
            else std::printf("   ");
        }
        std::printf(" |");
        for (size_t j = 0; j < 16 && i + j < limit; ++j) {
            const uint8_t b = p[i + j];
            std::putchar((b >= 32 && b < 127) ? static_cast<int>(b) : '.');
        }
        std::printf("|\n");
    }
    if (u.size > limit) std::printf("  ... (%u bytes total, showing first %zu)\n", u.size, limit);
}

// 建一层目录即可（不用 std::filesystem，那会把 CLI 体积翻三倍）
void ensure_dir(const std::string& utf8_path) {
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

int run_main(const std::vector<std::string>& args) {
    if (args.size() < 2) { usage(); return 1; }

    esx::Options opt;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        if (a == "-h" || a == "--help") { usage(); return 0; }
        else if (a == "--csv" && i + 1 < args.size()) opt.csv_path = args[++i];
        else if (a == "--export-es" && i + 1 < args.size()) opt.export_es = args[++i];
        else if (a == "--split-frames" && i + 1 < args.size()) opt.split_frames = args[++i];
        else if (a == "--diff" && i + 1 < args.size()) opt.diff_path = args[++i];
        else if (a == "--avcc") opt.force_format = 1;
        else if (a == "--annexb") opt.force_format = 0;
        else if (a == "--nals") opt.dump_nals = true;
        else if (a == "--frames") opt.dump_frames = true;
        else if (a == "--dump" && i + 1 < args.size()) opt.dump_idx = std::atoi(args[++i].c_str());
        else if (a == "--head" && i + 1 < args.size()) opt.head = std::atoi(args[++i].c_str());
        else if (a == "--threads" && i + 1 < args.size()) opt.threads = std::atoi(args[++i].c_str());
        else if (a == "--h264") opt.force_codec = esx::Codec::H264;
        else if (a == "--h265") opt.force_codec = esx::Codec::H265;
        else if (!a.empty() && a[0] == '-') { std::fprintf(stderr, "unknown option: %s\n", a.c_str()); return 1; }
        else if (opt.path.empty()) opt.path = a;
        else { std::fprintf(stderr, "unexpected argument: %s\n", a.c_str()); return 1; }
    }
    if (opt.path.empty()) { usage(); return 1; }

    esx::Analysis an;
    an.opt = opt;
    if (!an.run()) return 2;
    an.print(stdout);

    if (opt.dump_nals) {
        std::printf("\n NAL units (first %d)\n", opt.head);
        std::printf(" %-8s %-12s %-10s %-5s %s\n", "idx", "offset", "size", "type", "name");
        int n = 0;
        for (const auto& u : an.table.nals) {
            if (n++ >= opt.head) break;
            std::printf(" %-8d %-12llu %-10u %-5u %s\n", n - 1,
                        static_cast<unsigned long long>(u.off), u.size,
                        static_cast<unsigned>(u.type), esx::nal_name(an.codec, u.type));
        }
    }

    if (opt.dump_frames) {
        std::printf("\n Frames (first %d)\n", opt.head);
        std::printf(" %-8s %-12s %-6s %-4s %-10s %s\n", "idx", "bytes", "nals", "type", "frame_num", "poc");
        int n = 0;
        for (const auto& fr : an.frame_list()) {
            if (n++ >= opt.head) break;
            std::printf(" %-8d %-12llu %-6u %-4c %-10d %d\n", n - 1,
                        static_cast<unsigned long long>(fr.bytes), fr.nal_count, fr.type,
                        fr.frame_num, fr.poc);
        }
    }

    if (opt.dump_idx >= 0) {
        if (opt.dump_idx >= static_cast<int>(an.table.nals.size())) {
            std::fprintf(stderr, "NAL index out of range (valid 0..%zu)\n",
                         an.table.nals.empty() ? 0 : an.table.nals.size() - 1);
        } else {
            dump_nal(an, static_cast<size_t>(opt.dump_idx));
        }
    }

    if (!opt.export_es.empty()) {
        std::string err;
        uint64_t written = 0;
        if (esx::export_annexb(an.base, an.table, opt.export_es, written, err)) {
            std::printf("\n exported Annex-B -> %s (%llu bytes)\n", opt.export_es.c_str(),
                        static_cast<unsigned long long>(written));
        } else {
            std::fprintf(stderr, "export failed: %s\n", err.c_str());
        }
    }

    if (!opt.split_frames.empty()) {
        ensure_dir(opt.split_frames);
        const size_t want = (opt.head > 0) ? static_cast<size_t>(opt.head) : 100u;
        const size_t cnt = std::min(want, an.frames.size());
        const char* ext = (an.codec == esx::Codec::H265) ? "h265" : "h264";
        size_t ok = 0;
        for (size_t i = 0; i < cnt; ++i) {
            char name[1024];
            std::snprintf(name, sizeof(name), "%s/frame_%05zu.%s",
                          opt.split_frames.c_str(), i, ext);
            std::string err;
            if (esx::export_frame(an, i, name, err)) {
                ++ok;
            } else {
                std::fprintf(stderr, "frame %zu: %s\n", i, err.c_str());
                break;
            }
        }
        std::printf("\n exported %zu/%zu frames -> %s\n", ok, cnt, opt.split_frames.c_str());
    }

    if (!opt.diff_path.empty()) {
        esx::Analysis other;
        other.opt.path = opt.diff_path;
        other.opt.threads = opt.threads;
        other.opt.force_format = opt.force_format;
        other.opt.force_codec = opt.force_codec;
        std::printf("\n");
        if (!other.run()) {
            std::fprintf(stderr, "diff: cannot analyze %s\n", opt.diff_path.c_str());
        } else {
            esx::diff_analysis(an, other, stdout, opt.head);
        }
    }

    if (!opt.csv_path.empty()) {
        if (an.write_csv(opt.csv_path)) std::printf("\n CSV written: %s\n", opt.csv_path.c_str());
        else std::fprintf(stderr, "failed to write %s\n", opt.csv_path.c_str());
    }
    return 0;
}

#ifdef _WIN32
std::string wide_to_utf8(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], n, nullptr, nullptr);
    s.resize(static_cast<size_t>(n - 1));
    return s;
}
#endif

} // namespace

#ifdef _WIN32
int main() {
    int argc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> args;
    if (wargv) {
        args.reserve(static_cast<size_t>(argc));
        for (int i = 0; i < argc; ++i) args.push_back(wide_to_utf8(wargv[i]));
        LocalFree(wargv);
    }
    return run_main(args);
}
#else
int main(int argc, char** argv) {
    std::vector<std::string> args(argv, argv + argc);
    return run_main(args);
}
#endif
