#include "model_catalog.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

namespace olas {
namespace {

// Mirrors the ARCH_* constants in moonshine_engine.h. Kept local so this file
// has no dependency on the engine.
constexpr int ARCH_TINY             = 0;
constexpr int ARCH_BASE             = 1;
constexpr int ARCH_TINY_STREAMING   = 2;
constexpr int ARCH_SMALL_STREAMING  = 4;
constexpr int ARCH_MEDIUM_STREAMING = 5;

std::string exe_dir_local() {
    char buf[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameA(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return ".";
    std::string p(buf, n);
    const size_t slash = p.find_last_of("\\/");
    return (slash == std::string::npos) ? std::string(".") : p.substr(0, slash);
}

std::string parent_of(const std::string &dir) {
    const size_t slash = dir.find_last_of("\\/");
    if (slash == std::string::npos || slash == 0) return std::string();
    return dir.substr(0, slash);
}

bool file_exists(const std::string &p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool dir_exists(const std::string &p) {
    DWORD a = GetFileAttributesA(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

const char *arch_size_word(int arch) {
    switch (arch) {
        case ARCH_MEDIUM_STREAMING: return "med";
        case ARCH_SMALL_STREAMING:  return "small";
        case ARCH_TINY_STREAMING:   return "tiny";
        case ARCH_BASE:             return "base";
        case ARCH_TINY:             return "tiny";
        default:                    return "small";
    }
}

int size_word_to_arch(const std::string &size, bool streaming) {
    if (size == "medium") return ARCH_MEDIUM_STREAMING;
    if (size == "small")  return ARCH_SMALL_STREAMING;
    if (size == "base")   return ARCH_BASE;
    if (size == "tiny")   return streaming ? ARCH_TINY_STREAMING : ARCH_TINY;
    return ARCH_SMALL_STREAMING;
}

// Trim trailing CR/LF/space, for lines read from a file written on Windows.
void chomp(std::string &s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' ||
                          s.back() == ' ' || s.back() == '\t'))
        s.pop_back();
}

// Split a tab-separated line.
std::vector<std::string> split_tabs(const std::string &s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\t') { out.push_back(cur); cur.clear(); }
        else cur.push_back(c);
    }
    out.push_back(cur);
    return out;
}

} // namespace

std::string models_dir_beside_exe() {
    return exe_dir_local() + "\\models";
}

std::string find_catalog_path() {
    const std::string exe = exe_dir_local();
    // 1. beside the exe (release layout, or a build tree with tools copied in)
    const std::string beside = exe + "\\tools\\languages.tsv";
    if (file_exists(beside)) return beside;

    // 2. one level up (cmake build tree: exe in build\, tools in the repo)
    const std::string up = parent_of(exe);
    if (!up.empty()) {
        const std::string parent_cat = up + "\\tools\\languages.tsv";
        if (file_exists(parent_cat)) return parent_cat;
    }
    return std::string();
}

std::vector<InstalledModel> scan_installed_models(const std::string &models_dir,
                                                  const std::string &catalog_path) {
    std::vector<InstalledModel> out;
    if (models_dir.empty() || catalog_path.empty()) return out;
    if (!dir_exists(models_dir)) return out;

    std::ifstream f(catalog_path);
    if (!f) return out;

    std::string line;
    while (std::getline(f, line)) {
        chomp(line);
        if (line.empty() || line[0] == '#') continue;

        std::vector<std::string> c = split_tabs(line);
        if (c.size() < 9) continue;      // not a catalog row

        // Columns: folder spec layout version lang kind size display nonlatin
        const std::string &folder  = c[0];
        const std::string &layout  = c[2];
        const std::string &lang    = c[4];
        const std::string &kind    = c[5];
        const std::string &size    = c[6];
        const std::string &display = c[7];

        const std::string dir = models_dir + "\\" + folder;
        if (!dir_exists(dir)) continue;

        // Sentinel: the file that proves the folder finished downloading.
        // streaming  -> streaming_config.json
        // community  -> decoder_model_merged.ort
        const std::string sentinel =
            (layout == "streaming") ? (dir + "\\streaming_config.json")
                                    : (dir + "\\decoder_model_merged.ort");
        if (!file_exists(sentinel)) continue;

        InstalledModel m;
        m.folder   = folder;
        m.language = lang;
        m.arch     = size_word_to_arch(size, kind == "stream");
        m.label    = display;
        m.tag      = lang + "-" + arch_size_word(m.arch);
        out.push_back(std::move(m));
    }

    // Stable order for the menu: by language, then by size.
    for (size_t i = 0; i + 1 < out.size(); ++i)
        for (size_t j = 0; j + 1 < out.size() - i; ++j)
            if (out[j + 1].tag < out[j].tag)
                std::swap(out[j], out[j + 1]);

    return out;
}

} // namespace olas
