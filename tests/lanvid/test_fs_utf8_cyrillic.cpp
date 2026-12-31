#include <lanvid/fs_utf8.hpp>
#include <lanvid/native_dialogs.hpp>

#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>

int main() {
    namespace fs = std::filesystem;

    /* 1. Cyrillic nested path roundtrip via utf8_to_path, open_ofstream_utf8, open_ifstream_utf8, wfopen_utf8 */
    const std::string base_tmp = lanvid::fs::path_to_utf8(fs::temp_directory_path());
    const std::string rel_dir =
        "\xD0\xA2\xD0\xB5\xD1\x81\xD1\x82_\xD0\x9A\xD0\xB8\xD1\x80\xD0\xB8\xD0\xBB\xD0\xB8\xD1\x86\xD1\x8F_\xD0\x87\xD0\x84\xD2\x90"
        "/"
        "\xD0\x9F\xD1\x96\xD0\xB4\xD0\xBF\xD0\xB0\xD0\xBF\xD0\xBA\xD0\xB0_\xD2\x90\xD0\xB0\xD0\xBD\xD0\xBE\xD0\xBA";
    const std::string file_name =
        "\xD1\x84\xD0\xB0\xD0\xB9\xD0\xBB_\xD1\x97\xD0\xB6\xD0\xB0\xD0\xBA.txt";
    const std::string full_dir_utf8  = base_tmp + "/" + rel_dir;
    const std::string full_file_utf8 = full_dir_utf8 + "/" + file_name;

    std::error_code ec;
    fs::create_directories(lanvid::fs::utf8_to_path(full_dir_utf8), ec);
    if (ec) {
        std::cerr << "[FAIL] create_directories Cyrillic failed: " << ec.message() << "\n";
        return 1;
    }

    const std::string payload = "LanVid UTF-8 Cyrillic Payload: \xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD1\x96\xD1\x82 \xD0\x87\xD0\x84\xD2\x90!";
    {
        auto ofs = lanvid::fs::open_ofstream_utf8(full_file_utf8, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            std::cerr << "[FAIL] open_ofstream_utf8 failed\n";
            return 2;
        }
        ofs.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    }
    {
        auto ifs = lanvid::fs::open_ifstream_utf8(full_file_utf8, std::ios::binary);
        if (!ifs.is_open()) {
            std::cerr << "[FAIL] open_ifstream_utf8 failed\n";
            return 3;
        }
        std::string read_back((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        if (read_back != payload) {
            std::cerr << "[FAIL] ifstream roundtrip mismatch\n";
            return 4;
        }
    }
    {
        std::FILE *fp = lanvid::fs::wfopen_utf8(full_file_utf8, "rb");
        if (!fp) {
            std::cerr << "[FAIL] wfopen_utf8 failed\n";
            return 5;
        }
        char buf[256] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, fp);
        std::fclose(fp);
        if (std::string(buf, n) != payload) {
            std::cerr << "[FAIL] wfopen_utf8 roundtrip mismatch\n";
            return 6;
        }
    }

    /* 2. path_to_utf8 roundtrip */
    const std::string rt_utf8 = lanvid::fs::path_to_utf8(lanvid::fs::utf8_to_path(full_file_utf8));
    if (rt_utf8.find(file_name) == std::string::npos) {
        std::cerr << "[FAIL] path_to_utf8 lost Cyrillic filename\n";
        return 7;
    }

    /* 3. Known folders (Documents / LocalAppData) */
    const std::string docs = lanvid::fs::user_documents_dir("LanVid_Test_UTF8");
    const std::string appd = lanvid::fs::user_appdata_dir("LanVid/Test_UTF8");
    if (docs.empty() || !fs::exists(lanvid::fs::utf8_to_path(docs), ec)) {
        std::cerr << "[FAIL] user_documents_dir failed\n";
        return 8;
    }
    if (appd.empty() || !fs::exists(lanvid::fs::utf8_to_path(appd), ec)) {
        std::cerr << "[FAIL] user_appdata_dir failed\n";
        return 9;
    }

    /* Cleanup temp test dirs */
    fs::remove_all(lanvid::fs::utf8_to_path(base_tmp + "/\xD0\xA2\xD0\xB5\xD1\x81\xD1\x82_\xD0\x9A\xD0\xB8\xD1\x80\xD0\xB8\xD0\xBB\xD0\xB8\xD1\x86\xD1\x8F_\xD0\x87\xD0\x84\xD2\x90"), ec);
    fs::remove(lanvid::fs::utf8_to_path(docs), ec);
    fs::remove(lanvid::fs::utf8_to_path(appd), ec);

    std::cout << "[PASS] test_fs_utf8_cyrillic: UTF-8/UTF-16 Cyrillic nested paths, wfopen_utf8 & KnownFolders verified.\n";
    return 0;
}
