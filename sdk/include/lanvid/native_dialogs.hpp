/*
 * LanVid SDK — Sovereign Native OS File & Folder Dialogs (Win32 IFileOpenDialog / IFileSaveDialog)
 * 100% MIT Header-Only C++17/C++20. Zero third-party dependencies.
 *
 * All strings are UTF-8 (converted cleanly to UTF-16 on Windows).
 * Properly handles COM apartment state (including RPC_E_CHANGED_MODE) and releases mouse capture
 * before showing modal OS dialogs so parent windows never get stuck mouse-down state.
 */
#ifndef LANVID_SDK_NATIVE_DIALOGS_HPP
#define LANVID_SDK_NATIVE_DIALOGS_HPP

#include "fs_utf8.hpp"

#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#  include <shobjidl.h>
#endif

namespace lanvid::fs {

struct FileFilter {
    std::string label;   /* UTF-8 display name, e.g. "WAV Audio (*.wav)" */
    std::string pattern; /* Semicolon-separated glob, e.g. "*.wav;*.bwf" */
};

#if defined(_WIN32)
namespace detail {

struct ComStaGuard {
    bool should_uninit = false;
    bool ok = false;

    ComStaGuard() {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        if (hr == S_OK || hr == S_FALSE) {
            should_uninit = true;
            ok = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            /* Thread already initialized in MTA — do NOT fail and do NOT call CoUninitialize */
            should_uninit = false;
            ok = true;
        }
    }
    ~ComStaGuard() {
        if (should_uninit) {
            ::CoUninitialize();
        }
    }
};

inline void apply_initial_dir(IFileDialog *dlg, const std::string &initial_dir_utf8) {
    if (!dlg || initial_dir_utf8.empty()) return;
    const std::wstring wdir = utf8_to_wide(initial_dir_utf8);
    IShellItem *folder = nullptr;
    if (SUCCEEDED(::SHCreateItemFromParsingName(wdir.c_str(), nullptr, IID_PPV_ARGS(&folder))) && folder) {
        dlg->SetFolder(folder);
        folder->Release();
    }
}

inline void apply_filters(IFileDialog *dlg, const std::vector<FileFilter> &filters) {
    if (!dlg || filters.empty()) return;
    std::vector<std::wstring> wlabels;
    std::vector<std::wstring> wpats;
    wlabels.reserve(filters.size());
    wpats.reserve(filters.size());
    std::vector<COMDLG_FILTERSPEC> specs;
    specs.reserve(filters.size());
    for (const auto &f : filters) {
        wlabels.push_back(utf8_to_wide(f.label));
        wpats.push_back(utf8_to_wide(f.pattern));
        specs.push_back(COMDLG_FILTERSPEC{ wlabels.back().c_str(), wpats.back().c_str() });
    }
    dlg->SetFileTypes(static_cast<UINT>(specs.size()), specs.data());
    dlg->SetFileTypeIndex(1);
}

inline std::string extract_selected_path(IFileDialog *dlg) {
    if (!dlg) return {};
    IShellItem *item = nullptr;
    if (FAILED(dlg->GetResult(&item)) || !item) return {};
    PWSTR psz = nullptr;
    std::string out;
    if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &psz)) && psz) {
        out = wide_to_utf8(psz);
        ::CoTaskMemFree(psz);
    }
    item->Release();
    return out;
}

} /* namespace detail */
#endif

inline std::string native_open_file_dialog(void *parent_hwnd,
                                           const std::string &title_utf8,
                                           const std::string &initial_dir_utf8 = {},
                                           const std::vector<FileFilter> &filters = {},
                                           const std::string &default_ext_utf8 = {}) {
#if defined(_WIN32)
    detail::ComStaGuard com;
    if (!com.ok) return {};
    ::ReleaseCapture();

    IFileOpenDialog *dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg))) || !dlg) {
        return {};
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST);
    }
    if (!title_utf8.empty()) {
        const std::wstring wt = utf8_to_wide(title_utf8);
        dlg->SetTitle(wt.c_str());
    }
    detail::apply_initial_dir(dlg, initial_dir_utf8);
    detail::apply_filters(dlg, filters);
    if (!default_ext_utf8.empty()) {
        const std::wstring wext = utf8_to_wide(default_ext_utf8);
        dlg->SetDefaultExtension(wext.c_str());
    }
    std::string result;
    if (SUCCEEDED(dlg->Show(static_cast<HWND>(parent_hwnd)))) {
        result = detail::extract_selected_path(dlg);
    }
    dlg->Release();
    return result;
#else
    (void)parent_hwnd; (void)title_utf8; (void)initial_dir_utf8; (void)filters; (void)default_ext_utf8;
    return {};
#endif
}

inline std::string native_save_file_dialog(void *parent_hwnd,
                                           const std::string &title_utf8,
                                           const std::string &initial_dir_utf8 = {},
                                           const std::string &default_name_utf8 = {},
                                           const std::vector<FileFilter> &filters = {},
                                           const std::string &default_ext_utf8 = {}) {
#if defined(_WIN32)
    detail::ComStaGuard com;
    if (!com.ok) return {};
    ::ReleaseCapture();

    IFileSaveDialog *dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg))) || !dlg) {
        return {};
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_OVERWRITEPROMPT);
    }
    if (!title_utf8.empty()) {
        const std::wstring wt = utf8_to_wide(title_utf8);
        dlg->SetTitle(wt.c_str());
    }
    detail::apply_initial_dir(dlg, initial_dir_utf8);
    if (!default_name_utf8.empty()) {
        const std::wstring wn = utf8_to_wide(default_name_utf8);
        dlg->SetFileName(wn.c_str());
    }
    detail::apply_filters(dlg, filters);
    if (!default_ext_utf8.empty()) {
        const std::wstring wext = utf8_to_wide(default_ext_utf8);
        dlg->SetDefaultExtension(wext.c_str());
    }
    std::string result;
    if (SUCCEEDED(dlg->Show(static_cast<HWND>(parent_hwnd)))) {
        result = detail::extract_selected_path(dlg);
    }
    dlg->Release();
    return result;
#else
    (void)parent_hwnd; (void)title_utf8; (void)initial_dir_utf8; (void)default_name_utf8;
    (void)filters; (void)default_ext_utf8;
    return {};
#endif
}

inline std::string native_pick_folder_dialog(void *parent_hwnd,
                                             const std::string &title_utf8,
                                             const std::string &initial_dir_utf8 = {}) {
#if defined(_WIN32)
    detail::ComStaGuard com;
    if (!com.ok) return {};
    ::ReleaseCapture();

    IFileOpenDialog *dlg = nullptr;
    if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg))) || !dlg) {
        return {};
    }
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts))) {
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    if (!title_utf8.empty()) {
        const std::wstring wt = utf8_to_wide(title_utf8);
        dlg->SetTitle(wt.c_str());
    }
    detail::apply_initial_dir(dlg, initial_dir_utf8);
    std::string result;
    if (SUCCEEDED(dlg->Show(static_cast<HWND>(parent_hwnd)))) {
        result = detail::extract_selected_path(dlg);
    }
    dlg->Release();
    return result;
#else
    (void)parent_hwnd; (void)title_utf8; (void)initial_dir_utf8;
    return {};
#endif
}

} /* namespace lanvid::fs */

#endif /* LANVID_SDK_NATIVE_DIALOGS_HPP */
