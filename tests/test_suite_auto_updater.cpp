/*
 * test_suite_auto_updater — Suite v6.5.1 Client Auto-Updater Certification Test:
 *   a) Offline LAN -> silent IDLE (0 errors, prompt_visible=false)
 *   b) Valid Ed25519 LVSMNF01 manifest v9.9.9 -> prompt_visible=true,
 *      blocked in Quiet Show Mode (ON AIR / RF64 REC / OBS Stream / Intercom TALK)
 *   c) Later & Skip v9.9.9 -> hides v9.9.9, re-appears on v9.9.10 & manual click
 *   d) Tampered Ed25519 signature -> ErrorTamperDetected
 *   e) Corrupted download (SHA-256 mismatch) -> file immediately deleted & ErrorTamperDetected
 */
#include "lanvid/suite_auto_updater.hpp"
#include "crypto_primitives.hpp"

#include <cstdio>
#include <fstream>
#include <string>

static std::string make_signed_suite_manifest(const char *ver, const uint8_t seed[32], const uint8_t pk[32], const std::string &win_sha) {
    const std::string pk_hex = chrono::crypto::to_hex(pk, 32u);
    const std::string core = std::string("{\"format\":\"LVSMNF01\",\"suite_version\":\"") + ver +
                             "\",\"build_timestamp\":1798230000,\"signer_pubkey\":\"" + pk_hex +
                             "\",\"artifacts\":{\"windows_x64\":{\"filename\":\"LanVid-Suite-Windows-x64-Setup.exe\","
                             "\"size\":16,\"sha256\":\"" + win_sha + "\"}}}";
    const std::string msg = std::string("LVSMNF01") + core;
    uint8_t sig[64]{};
    chrono::crypto::ed25519_sign_detached(seed, pk, reinterpret_cast<const uint8_t *>(msg.data()), msg.size(), sig);
    return core.substr(0u, core.size() - 1u) + ",\"ed25519_sig_hex\":\"" + chrono::crypto::to_hex(sig, 64u) + "\"}";
}

int main() {
    using namespace lanvid::updater;
    int fails = 0;

    const std::string prefs = "test_suite_updater_prefs.json";
    const std::string pkg   = "test_suite_pkg_tmp.exe";
    std::remove(prefs.c_str());
    std::remove(pkg.c_str());

    uint8_t seed[32];
    for (uint8_t i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(0x5Au + i);
    uint8_t pk[32]{};
    chrono::crypto::ed25519_public_from_seed(seed, pk);

    /* Write a dummy installer payload and compute its real SHA-256 */
    {
        std::ofstream f(pkg, std::ios::binary | std::ios::trunc);
        f << "SUITE_INSTALLER_V999_PAYLOAD";
    }
    std::array<uint8_t, 32> real_dig{};
    chrono::crypto::sha256_file(pkg.c_str(), real_dig);
    const std::string real_sha = chrono::crypto::to_hex(real_dig.data(), 32u);

    SuiteAutoUpdater def_upd("CrossLinkStudio.exe");
    if (def_upd.status().current_version != "6.5.1") {
        std::printf("FAIL default Suite version expected 6.5.1, got %s\n", def_upd.status().current_version.c_str());
        ++fails;
    }

    SuiteAutoUpdater upd("CrossLinkStudio.exe", "3.5.9", prefs);
    upd.set_trusted_pubkey(pk);

    /* a) Offline LAN -> silent IDLE */
    upd.evaluate_manifest(false, "", false);
    if (upd.status().state != UpdateState::Idle || upd.status().prompt_visible(false)) {
        std::printf("FAIL offline mode\n"); ++fails;
    }

    /* b) Valid signed manifest v9.9.9 -> visible when idle, hidden in Quiet Show Mode */
    const std::string mf_999 = make_signed_suite_manifest("9.9.9", seed, pk, real_sha);
    if (!upd.evaluate_manifest(true, mf_999, false)) { std::printf("FAIL valid manifest rejected\n"); ++fails; }
    if (!upd.status().prompt_visible(false))         { std::printf("FAIL prompt not visible\n"); ++fails; }
    if (upd.status().prompt_visible(true))           { std::printf("FAIL prompt visible during Quiet Show Mode\n"); ++fails; }
    if (upd.can_install_now(true))                   { std::printf("FAIL install allowed during Quiet Show Mode\n"); ++fails; }

    /* c) Later & Skip v9.9.9 -> hides v9.9.9, re-appears on v9.9.10 */
    upd.dismiss_later();
    if (upd.status().prompt_visible(false)) { std::printf("FAIL Later did not hide prompt\n"); ++fails; }

    upd.skip_version("9.9.9");
    SuiteAutoUpdater upd2("CrossLinkStudio.exe", "3.5.9", prefs);
    upd2.set_trusted_pubkey(pk);
    upd2.evaluate_manifest(true, mf_999, false);
    if (upd2.status().prompt_visible(false)) { std::printf("FAIL Skip v9.9.9 did not persist\n"); ++fails; }

    const std::string mf_9910 = make_signed_suite_manifest("9.9.10", seed, pk, real_sha);
    upd2.evaluate_manifest(true, mf_9910, false);
    if (!upd2.status().prompt_visible(false)) { std::printf("FAIL v9.9.10 did not re-enable prompt\n"); ++fails; }

    /* d) Tampered Ed25519 signature -> ErrorTamperDetected */
    std::string bad_mf = mf_9910;
    bad_mf[bad_mf.size() - 5u] = (bad_mf[bad_mf.size() - 5u] == 'a') ? 'b' : 'a';
    if (upd2.evaluate_manifest(true, bad_mf, true) || upd2.status().state != UpdateState::ErrorTamperDetected) {
        std::printf("FAIL tampered Ed25519 manifest accepted\n"); ++fails;
    }

    /* e) Valid SHA-256 passes; corrupted SHA-256 deletes downloaded file immediately! */
    if (!upd2.verify_downloaded_package(pkg, real_sha)) {
        std::printf("FAIL valid SHA-256 package rejected\n"); ++fails;
    }
    const std::string wrong_sha = "0000000000000000000000000000000000000000000000000000000000000000";
    if (upd2.verify_downloaded_package(pkg, wrong_sha) || upd2.status().state != UpdateState::ErrorTamperDetected) {
        std::printf("FAIL corrupted SHA-256 package accepted\n"); ++fails;
    }
    {
        std::ifstream chk(pkg);
        if (chk.good()) { std::printf("FAIL tampered download file was NOT deleted!\n"); ++fails; }
    }

    std::remove(prefs.c_str());
    std::remove(pkg.c_str());
    std::printf("SUITE_AUTO_UPDATER_TEST failures=%d\n", fails);
    return fails == 0 ? 0 : 1;
}
