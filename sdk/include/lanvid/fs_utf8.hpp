/*
 * LanVid SDK — Sovereign Cross-Platform UTF-8 / UTF-16 Filesystem & User-Directory Helpers
 * 100% MIT Header-Only C++17/C++20. Zero third-party dependencies.
 *
 * Guarantees safe Cyrillic / Unicode path handling on Windows (CP_UTF8 <-> UTF-16)
 * and resolves user Documents / LocalAppData via SHGetKnownFolderPath (never ANSI getenv).
 */
#ifndef LANVID_SDK_FS_UTF8_HPP
#define LANVID_SDK_FS_UTF8_HPP

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <shlobj.h>
#  include <knownfolders.h>
#  include <objbase.h>
#  pragma comment(lib, "shell32.lib")
#  pragma comment(lib, "ole32.lib")
#endif

namespace lanvid::fs {

#if defined(_WIN32)
inline std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) return {};
    int need = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS,
        utf8.data(), static_cast<int>(utf8.size()),
        nullptr, 0);
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (need <= 0) {
        /* Graceful fallback for legacy/non-strict strings */
        flags = 0;
        need = ::MultiByteToWideChar(
            CP_UTF8, 0,
            utf8.data(), static_cast<int>(utf8.size()),
            nullptr, 0);
        if (need <= 0) {
            need = ::MultiByteToWideChar(
                CP_ACP, 0,
                utf8.data(), static_cast<int>(utf8.size()),
                nullptr, 0);
            if (need <= 0) return {};
            std::wstring w(static_cast<size_t>(need), L'\0');
            ::MultiByteToWideChar(CP_ACP, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), need);
            return w;
        }
    }
    std::wstring w(static_cast<size_t>(need), L'\0');
    ::MultiByteToWideChar(CP_UTF8, flags, utf8.data(), static_cast<int>(utf8.size()), w.data(), need);
    return w;
}

inline std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) return {};
    const int need = ::WideCharToMultiByte(
        CP_UTF8, 0,
        wide.data(), static_cast<int>(wide.size()),
        nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(static_cast<size_t>(need), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0,
        wide.data(), static_cast<int>(wide.size()),
        out.data(), need, nullptr, nullptr);
    return out;
}
#endif

inline std::filesystem::path utf8_to_path(std::string_view utf8) {
#if defined(_WIN32)
    return std::filesystem::path(utf8_to_wide(utf8));
#else
    return std::filesystem::path(std::string(utf8));
#endif
}

inline std::string path_to_utf8(const std::filesystem::path &p) {
#if defined(_WIN32)
    return wide_to_utf8(p.wstring());
#else
    return p.string();
#endif
}

inline std::ifstream open_ifstream_utf8(std::string_view utf8_path,
                                        std::ios_base::openmode mode = std::ios_base::in) {
    return std::ifstream(utf8_to_path(utf8_path), mode);
}

inline std::ofstream open_ofstream_utf8(std::string_view utf8_path,
                                        std::ios_base::openmode mode = std::ios_base::out) {
    return std::ofstream(utf8_to_path(utf8_path), mode);
}

inline std::FILE *wfopen_utf8(std::string_view utf8_path, const char *mode) {
    if (utf8_path.empty() || !mode) return nullptr;
#if defined(_WIN32)
    const std::wstring wp = utf8_to_wide(utf8_path);
    const std::wstring wm = utf8_to_wide(mode);
    return ::_wfopen(wp.c_str(), wm.c_str());
#else
    const std::string sp(utf8_path);
    return std::fopen(sp.c_str(), mode);
#endif
}

namespace detail {
inline std::string ensure_subdir_utf8(const std::filesystem::path &base, std::string_view app_subdir) {
    std::filesystem::path full = base;
    if (!app_subdir.empty()) {
        full /= utf8_to_path(app_subdir);
    }
    std::error_code ec;
    std::filesystem::create_directories(full, ec);
    return path_to_utf8(full);
}
} /* namespace detail */

inline std::string user_documents_dir(std::string_view app_subdir = {}) {
#if defined(_WIN32)
    PWSTR known = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Documents, KF_FLAG_CREATE, nullptr, &known)) && known) {
        base = std::filesystem::path(known);
        ::CoTaskMemFree(known);
    } else {
        if (known) ::CoTaskMemFree(known);
        std::error_code ec;
        base = std::filesystem::temp_directory_path(ec);
    }
    return detail::ensure_subdir_utf8(base, app_subdir);
#else
    const char *home = std::getenv("HOME");
    std::filesystem::path base = (home && *home) ? (std::filesystem::path(home) / "Documents")
                                                 : std::filesystem::temp_directory_path();
    return detail::ensure_subdir_utf8(base, app_subdir);
#endif
}

inline std::string user_appdata_dir(std::string_view app_subdir = {}) {
#if defined(_WIN32)
    PWSTR known = nullptr;
    std::filesystem::path base;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &known)) && known) {
        base = std::filesystem::path(known);
        ::CoTaskMemFree(known);
    } else {
        if (known) ::CoTaskMemFree(known);
        std::error_code ec;
        base = std::filesystem::temp_directory_path(ec);
    }
    return detail::ensure_subdir_utf8(base, app_subdir);
#elif defined(__APPLE__)
    const char *home = std::getenv("HOME");
    std::filesystem::path base = (home && *home)
        ? (std::filesystem::path(home) / "Library" / "Application Support")
        : std::filesystem::temp_directory_path();
    return detail::ensure_subdir_utf8(base, app_subdir);
#else
    const char *xdg = std::getenv("XDG_CONFIG_HOME");
    const char *home = std::getenv("HOME");
    std::filesystem::path base = (xdg && *xdg) ? std::filesystem::path(xdg)
        : ((home && *home) ? (std::filesystem::path(home) / ".config") : std::filesystem::temp_directory_path());
    return detail::ensure_subdir_utf8(base, app_subdir);
#endif
}

} /* namespace lanvid::fs */

#endif /* LANVID_SDK_FS_UTF8_HPP */
