// SPDX-License-Identifier: MIT
// Minimal C++ consumer of the header-only SDK wrapper (no Dart, no Flutter).
// Works the same inside a Qt application: run check()/download() on a worker
// thread (QThread / QtConcurrent) and call apply_and_restart() before quit().
#include <distributor/distributor.hpp>

#include <cstdio>

int main(int argc, char** argv) {
    distributor::sdk::Options options;
    if (argc > 1) options.install_root = argv[1];
    options.log = [](int, const std::string& m) { std::fprintf(stderr, "[distributor] %s\n", m.c_str()); };
    options.on_event = [](const distributor::sdk::UpdateEvent& ev) {
        std::fprintf(stderr, "[event] %s error=%s(%d) native=%lld v=%s\n",
                     ev.type_name.c_str(), ev.error_name.c_str(), (int)ev.error_code,
                     (long long)ev.native_error, ev.version.c_str());
    };

    auto [updater, error] = distributor::sdk::Updater::open(options);
    if (error) {
        std::fprintf(stderr, "not running from a Distributor installation: %s\n", error.message.c_str());
        return error.code == DISTRIBUTOR_E_NOT_INSTALLED ? 0 : 1;
    }
    auto [info, info_error] = updater->info();
    if (info_error) return 1;
    std::printf("%s %s (%s/%s)\n", info.app_name.c_str(), info.version.c_str(), info.os.c_str(), info.arch.c_str());

    auto [update, check_error] = updater->check();
    if (check_error) {
        std::fprintf(stderr, "check failed: %s\n", check_error.message.c_str());
        return 1;
    }
    if (!update.available) {
        std::puts("up to date");
        return 0;
    }
    std::printf("update %s available\n", update.version.c_str());
    auto [pf, pf_error] = updater->preflight();
    if (pf_error) {
        std::fprintf(stderr, "preflight error: %s\n", pf_error.message.c_str());
        return 1;
    }
    if (!pf.ok) {
        std::fprintf(stderr, "preflight blocked (%llu/%llu bytes free): %s\n",
                     (unsigned long long)pf.available_bytes,
                     (unsigned long long)pf.required_bytes,
                     pf.message.c_str());
        return 1;
    }
    if (auto e = updater->download_ex([](const distributor::sdk::DownloadProgress& p) {
            std::printf("stage=%d delta=%d %llu/%llu (%.2f MB/s)\n",
                        static_cast<int>(p.stage),
                        p.using_delta ? 1 : 0,
                        (unsigned long long)p.received_bytes,
                        (unsigned long long)p.total_bytes,
                        p.bytes_per_second / (1024.0 * 1024.0));
        })) {
        std::fprintf(stderr, "download failed: %s\n", e.message.c_str());
        return 1;
    }
    if (auto e = updater->apply_and_restart()) return 1;
    return 0;  // exit now; the updater restarts the new version
}
