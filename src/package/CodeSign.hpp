// SPDX-License-Identifier: MIT
// OS-level code signing (macOS codesign + notarytool + stapler; Windows
// signtool) and update-time OS signature verification (codesign --verify;
// WinVerifyTrust).
//
// Command planning is pure data so full argv sequences and validation rules
// are unit-tested on every host OS without invoking platform binaries.
#pragma once

#include "foundation/Error.hpp"
#include "foundation/Runtime.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace distributor::package {

struct CodeSignCommand {
    std::string executable;
    std::vector<std::string> args;
    std::string description;
};

struct MacSignOptions {
    std::string identity;            // Developer ID Application identity (also fallback for .pkg)
    std::string installer_identity;  // Developer ID Installer identity (used for .pkg via productsign)
    std::string entitlements;        // optional entitlements plist path
    std::string keychain;            // optional non-default keychain path
    bool hardened_runtime = true;    // --options runtime
    bool timestamp = true;           // --timestamp
    bool notarize = false;           // run xcrun notarytool submit --wait + xcrun stapler staple
    bool spctl_assess = true;        // run /usr/sbin/spctl --assess after stapling when notarizing
    std::string notary_profile;      // keychain profile created via `xcrun notarytool store-credentials`
    std::string notary_key;          // App Store Connect API key (.p8) path
    std::string notary_key_id;       // App Store Connect API key ID (e.g. QQHVA76523)
    std::string notary_issuer;       // App Store Connect API issuer UUID
    std::string apple_id;            // fallback when notary_profile and notary_key are empty
    std::string team_id;
    std::string password_env;        // env var name holding app-specific password
};

struct WindowsSignOptions {
    std::string signtool = "signtool.exe";
    std::string cert_file;         // PFX path (/f)
    std::string cert_thumbprint;   // SHA-1 thumbprint (/sha1)
    std::string cert_subject;      // Certificate subject name (/n)
    std::string password_env;      // env var name holding PFX password
    std::string timestamp_url = "http://timestamp.digicert.com";
    std::string description;       // optional Authenticode /d description
};

// Builds the exact argv-only command sequence to sign (and optionally notarize
// + staple) a macOS .app, .dmg, .pkg, or Mach-O binary.
[[nodiscard]] Result<std::vector<CodeSignCommand>> plan_macos_sign(const std::filesystem::path& target,
                                                                   const MacSignOptions& options,
                                                                   const std::filesystem::path& temp_zip = {});

// Builds the exact argv-only command sequence to sign and verify a Windows PE
// executable/installer via signtool.exe.
[[nodiscard]] Result<std::vector<CodeSignCommand>> plan_windows_sign(const std::filesystem::path& target,
                                                                     const WindowsSignOptions& options);

// Executes a planned signing sequence via argv-only process::run (zero shell).
[[nodiscard]] Result<> execute_sign_plan(const std::vector<CodeSignCommand>& plan,
                                         const std::shared_ptr<Logger>& logger = {}, bool dry_run = false);

// Verifies the OS-level code signature of a staged binary or macOS .app bundle:
//   - macOS:   /usr/bin/codesign --verify --deep --strict <target>
//   - Windows: WinVerifyTrust (WINTRUST_ACTION_GENERIC_VERIFY_V2)
//   - Linux:   no-op (Ed25519 DSSE signature is always enforced by Distributor)
[[nodiscard]] Result<> verify_os_signature(const std::filesystem::path& target);

}  // namespace distributor::package
