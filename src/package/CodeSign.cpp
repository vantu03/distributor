// SPDX-License-Identifier: MIT
#include "package/CodeSign.hpp"

#include "foundation/Fs.hpp"
#include "foundation/Process.hpp"

#include <nlohmann/json.hpp>

#include <format>

#if defined(_WIN32)
#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#endif

namespace distributor::package {

namespace stdfs = std::filesystem;

namespace {

bool ends_with_ci(std::string_view s, std::string_view suffix) {
    if (s.size() < suffix.size()) return false;
    const std::size_t off = s.size() - suffix.size();
    for (std::size_t i = 0; i < suffix.size(); ++i) {
        char a = s[off + i];
        char b = suffix[i];
        if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
        if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
        if (a != b) return false;
    }
    return true;
}

}  // namespace

Result<std::vector<CodeSignCommand>> plan_macos_sign(const stdfs::path& target, const MacSignOptions& options,
                                                     const stdfs::path& temp_zip) {
    if (target.empty()) return fail(Errc::invalid_argument, "signing target path is empty");
    const std::string target_utf8 = fs::to_utf8(target);
    const bool is_pkg = ends_with_ci(target_utf8, ".pkg");
    const bool is_app = ends_with_ci(target_utf8, ".app");
    const bool is_dmg = ends_with_ci(target_utf8, ".dmg");

    const std::string& sign_id = (is_pkg && !options.installer_identity.empty()) ? options.installer_identity : options.identity;
    if (sign_id.empty()) {
        return fail(Errc::invalid_argument,
                    is_pkg ? "macOS .pkg signing requires a Developer ID Installer identity (--installer-identity or --identity)"
                           : "macOS signing requires a Developer ID Application identity (--identity)");
    }

    std::vector<CodeSignCommand> plan;
    if (is_pkg) {
        const std::string signed_tmp = target_utf8 + ".signed.pkg";
        std::vector<std::string> pargs;
        if (options.timestamp) pargs.emplace_back("--timestamp");
        if (!options.keychain.empty()) {
            pargs.emplace_back("--keychain");
            pargs.push_back(options.keychain);
        }
        pargs.emplace_back("--sign");
        pargs.push_back(sign_id);
        pargs.push_back(target_utf8);
        pargs.push_back(signed_tmp);
        plan.push_back({"/usr/bin/productsign", std::move(pargs), "sign macOS installer package (.pkg)"});
        plan.push_back({"/bin/mv", {"-f", signed_tmp, target_utf8}, "replace unsigned .pkg with signed .pkg"});
        plan.push_back({"/usr/sbin/pkgutil", {"--check-signature", target_utf8}, "verify .pkg signature"});
    } else {
        std::vector<std::string> args = {"--force"};
        if (is_app) args.emplace_back("--deep");
        if (options.hardened_runtime && !is_dmg) {
            args.emplace_back("--options");
            args.emplace_back("runtime");
        }
        if (options.timestamp) args.emplace_back("--timestamp");
        if (!options.entitlements.empty() && !is_dmg) {
            args.emplace_back("--entitlements");
            args.push_back(options.entitlements);
        }
        if (!options.keychain.empty()) {
            args.emplace_back("--keychain");
            args.push_back(options.keychain);
        }
        args.emplace_back("--sign");
        args.push_back(sign_id);
        args.push_back(target_utf8);
        plan.push_back({"/usr/bin/codesign", std::move(args), "sign macOS artifact with codesign"});

        std::vector<std::string> vargs = {"--verify", "--strict", "--verbose=2"};
        if (is_app) vargs.emplace_back("--deep");
        vargs.push_back(target_utf8);
        plan.push_back({"/usr/bin/codesign", std::move(vargs), "verify macOS code signature"});
    }

    if (options.notarize) {
        const bool has_profile = !options.notary_profile.empty();
        const bool has_api_key =
            !options.notary_key.empty() && !options.notary_key_id.empty() && !options.notary_issuer.empty();
        const bool has_credentials =
            !options.apple_id.empty() && !options.team_id.empty() && !options.password_env.empty();
        if (!has_profile && !has_api_key && !has_credentials) {
            return fail(Errc::invalid_argument,
                        "macOS notarization requires --notary-profile, (--notary-key + --notary-key-id + --notary-issuer), "
                        "or (--apple-id + --team-id + --password-env)");
        }
        std::string submit_path = target_utf8;
        if (is_app) {
            const stdfs::path zip = temp_zip.empty() ? stdfs::path(target_utf8 + ".notarize.zip") : temp_zip;
            submit_path = fs::to_utf8(zip);
            plan.push_back({"/usr/bin/ditto",
                            {"-c", "-k", "--rsrc", "--keepParent", "--sequesterRsrc", target_utf8, submit_path},
                            "archive .app bundle for notarytool submission"});
        }
        std::vector<std::string> nargs = {"notarytool", "submit", submit_path, "--output-format", "json", "--wait"};
        if (has_profile) {
            nargs.emplace_back("--keychain-profile");
            nargs.push_back(options.notary_profile);
            if (!options.keychain.empty()) {
                nargs.emplace_back("--keychain");
                nargs.push_back(options.keychain);
            }
        } else if (has_api_key) {
            nargs.emplace_back("--key");
            nargs.push_back(options.notary_key);
            nargs.emplace_back("--key-id");
            nargs.push_back(options.notary_key_id);
            nargs.emplace_back("--issuer");
            nargs.push_back(options.notary_issuer);
        } else {
            auto pwd = platform::env(options.password_env);
            if (!pwd || pwd->empty()) {
                return fail(Errc::invalid_argument,
                            "environment variable '" + options.password_env + "' for Apple notarization password is not set");
            }
            nargs.emplace_back("--apple-id");
            nargs.push_back(options.apple_id);
            nargs.emplace_back("--team-id");
            nargs.push_back(options.team_id);
            nargs.emplace_back("--password");
            nargs.push_back(*pwd);
        }
        plan.push_back({"/usr/bin/xcrun", std::move(nargs), "notarize artifact with Apple notarytool"});

        if (is_app || is_dmg || is_pkg) {
            plan.push_back({"/usr/bin/xcrun", {"stapler", "staple", target_utf8}, "staple notarization ticket"});
            plan.push_back({"/usr/bin/xcrun", {"stapler", "validate", target_utf8}, "validate stapled notarization ticket"});
            if (options.spctl_assess) {
                if (is_pkg) {
                    plan.push_back({"/usr/sbin/spctl",
                                    {"--assess", "--verbose=4", "--type", "install", target_utf8},
                                    "verify Gatekeeper assessment (.pkg)"});
                } else if (is_dmg) {
                    plan.push_back({"/usr/sbin/spctl",
                                    {"--assess", "--verbose=4", "--type", "open", "--context",
                                     "context:primary-signature", target_utf8},
                                    "verify Gatekeeper assessment (.dmg)"});
                } else {
                    plan.push_back({"/usr/sbin/spctl",
                                    {"--assess", "--verbose=4", "--type", "execute", target_utf8},
                                    "verify Gatekeeper assessment (.app)"});
                }
            }
        }
    }
    return plan;
}

Result<std::vector<CodeSignCommand>> plan_windows_sign(const stdfs::path& target, const WindowsSignOptions& options) {
    if (target.empty()) return fail(Errc::invalid_argument, "signing target path is empty");
    if (options.cert_file.empty() && options.cert_thumbprint.empty() && options.cert_subject.empty()) {
        return fail(Errc::invalid_argument,
                    "Windows signing requires --cert-file, --cert-thumbprint, or --cert-subject");
    }
    const std::string exe = options.signtool.empty() ? "signtool.exe" : options.signtool;
    const std::string target_utf8 = fs::to_utf8(target);

    std::vector<std::string> args = {"sign", "/fd", "SHA256"};
    if (!options.description.empty()) {
        args.emplace_back("/d");
        args.push_back(options.description);
    }
    if (!options.timestamp_url.empty()) {
        args.emplace_back("/tr");
        args.push_back(options.timestamp_url);
        args.emplace_back("/td");
        args.emplace_back("SHA256");
    }
    if (!options.cert_file.empty()) {
        args.emplace_back("/f");
        args.push_back(options.cert_file);
        if (!options.password_env.empty()) {
            auto pwd = platform::env(options.password_env);
            if (!pwd || pwd->empty()) {
                return fail(Errc::invalid_argument,
                            "environment variable '" + options.password_env + "' for certificate password is not set");
            }
            args.emplace_back("/p");
            args.push_back(*pwd);
        }
    } else if (!options.cert_thumbprint.empty()) {
        args.emplace_back("/sha1");
        args.push_back(options.cert_thumbprint);
    } else {
        args.emplace_back("/n");
        args.push_back(options.cert_subject);
    }
    args.push_back(target_utf8);

    std::vector<CodeSignCommand> plan;
    plan.push_back({exe, std::move(args), "sign Windows binary with Authenticode SHA-256"});
    plan.push_back({exe, {"verify", "/pa", "/v", target_utf8}, "verify Windows Authenticode signature"});
    return plan;
}

Result<> execute_sign_plan(const std::vector<CodeSignCommand>& plan, const std::shared_ptr<Logger>& logger,
                           bool dry_run) {
    std::vector<stdfs::path> temp_archives;
    struct TempCleanup {
        std::vector<stdfs::path>& files;
        ~TempCleanup() {
            std::error_code ec;
            for (const auto& f : files) stdfs::remove(f, ec);
        }
    } cleanup{temp_archives};

    for (const auto& step : plan) {
        if (logger) logger->info(step.description + ": " + step.executable);
        if (dry_run) continue;

        const bool is_notary_submit = step.executable == "/usr/bin/xcrun" && step.args.size() >= 3 &&
                                      step.args[0] == "notarytool" && step.args[1] == "submit";
        if (step.executable == "/usr/bin/ditto" && !step.args.empty() &&
            ends_with_ci(step.args.back(), ".notarize.zip")) {
            temp_archives.push_back(fs::from_utf8(step.args.back()));
        }

        process::SpawnOptions so;
        so.executable = fs::from_utf8(step.executable);
        so.args = step.args;

        if (is_notary_submit) {
            DIST_ASSIGN(const auto cap, process::run_capture(so, 4u << 20));
            const auto j = nlohmann::json::parse(cap.stdout_text, nullptr, false);
            const std::string status = (j.is_object() && j.contains("status") && j["status"].is_string())
                                           ? j["status"].get<std::string>()
                                           : std::string();
            const std::string sub_id =
                (j.is_object() && j.contains("id") && j["id"].is_string()) ? j["id"].get<std::string>() : std::string();
            if (cap.exit_code == 0 && (status.empty() || status == "Accepted")) {
                if (logger && !sub_id.empty()) {
                    logger->info("Apple notarization accepted (submission id: " + sub_id + ")");
                }
                continue;
            }

            std::string detail = std::format("{} failed (exit={}, status='{}')", step.description, cap.exit_code,
                                             status.empty() ? "unknown" : status);
            if (!sub_id.empty()) {
                // Retrieve Apple's detailed notarization rejection log using the same auth arguments.
                process::SpawnOptions log_opts;
                log_opts.executable = "/usr/bin/xcrun";
                log_opts.args = {"notarytool", "log", sub_id};
                for (std::size_t i = 3; i + 1 < step.args.size(); ++i) {
                    const auto& flag = step.args[i];
                    if (flag == "--keychain-profile" || flag == "--keychain" || flag == "--key" ||
                        flag == "--key-id" || flag == "--issuer" || flag == "--apple-id" ||
                        flag == "--team-id" || flag == "--password") {
                        log_opts.args.push_back(flag);
                        log_opts.args.push_back(step.args[i + 1]);
                        ++i;
                    }
                }
                if (auto log_cap = process::run_capture(log_opts, 4u << 20); log_cap && !log_cap->stdout_text.empty()) {
                    if (logger) logger->error("notarytool log (" + sub_id + "):\n" + log_cap->stdout_text);
                    detail += "\n" + log_cap->stdout_text;
                }
            } else if (!cap.stderr_text.empty()) {
                detail += ": " + cap.stderr_text;
            } else if (!cap.stdout_text.empty()) {
                detail += ": " + cap.stdout_text;
            }
            return fail(Errc::signature_invalid, detail);
        }

        DIST_ASSIGN(const int rc, process::run(so));
        if (rc != 0) {
            return fail(Errc::signature_invalid,
                        std::format("{} failed with exit code {}", step.description, rc));
        }
    }
    return {};
}

Result<> verify_os_signature(const stdfs::path& target) {
    std::error_code ec;
    if (!stdfs::exists(target, ec)) {
        return fail(Errc::not_found, "cannot verify OS signature; target not found: " + fs::to_utf8(target));
    }
#if defined(__APPLE__)
    process::SpawnOptions o;
    o.executable = "/usr/bin/codesign";
    o.args = {"--verify", "--deep", "--strict", target.string()};
    DIST_ASSIGN(const int rc, process::run(o));
    if (rc != 0) {
        return fail(Errc::signature_invalid, "macOS codesign verification failed for " + fs::to_utf8(target));
    }
    return {};
#elif defined(_WIN32)
    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    const std::wstring wpath = target.wstring();
    file_info.pcwszFilePath = wpath.c_str();

    WINTRUST_DATA wtd{};
    wtd.cbStruct = sizeof(wtd);
    wtd.dwUIChoice = WTD_UI_NONE;
    wtd.fdwRevocationChecks = WTD_REVOKE_NONE;
    wtd.dwUnionChoice = WTD_CHOICE_FILE;
    wtd.pFile = &file_info;
    wtd.dwStateAction = WTD_STATEACTION_VERIFY;
    wtd.dwProvFlags = WTD_SAFER_FLAG;

    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    const LONG status = ::WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &wtd);
    wtd.dwStateAction = WTD_STATEACTION_CLOSE;
    ::WinVerifyTrust(static_cast<HWND>(INVALID_HANDLE_VALUE), &policy, &wtd);
    if (status != ERROR_SUCCESS) {
        return fail(Errc::signature_invalid,
                    std::format("Windows Authenticode verification failed (0x{:08X}) for {}",
                                static_cast<std::uint32_t>(status), fs::to_utf8(target)));
    }
    return {};
#else
    return {};
#endif
}

}  // namespace distributor::package
