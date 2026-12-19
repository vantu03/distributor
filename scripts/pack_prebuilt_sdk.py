#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Package prebuilt libdistributor SDK libraries and standalone distributor CLI
toolchains into deterministic GitHub Release archives, and update
DISTRIBUTOR_SDK.json, DISTRIBUTOR_CLI.json, and embedded Dart manifests."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import sys
import tarfile
import zipfile
from pathlib import Path
from typing import Dict, List, Tuple

TARGET_SPECS: Dict[str, Tuple[str, str, str]] = {
    # target_key: (archive_ext, library_relative_path, source_filename)
    "linux-x64": ("tar.gz", "lib/libdistributor.so.1", "libdistributor.so.1"),
    "linux-arm64": ("tar.gz", "lib/libdistributor.so.1", "libdistributor.so.1"),
    "macos-arm64": ("tar.gz", "lib/libdistributor.1.dylib", "libdistributor.1.dylib"),
    "macos-x64": ("tar.gz", "lib/libdistributor.1.dylib", "libdistributor.1.dylib"),
    "windows-x64": ("zip", "bin/distributor.dll", "distributor.dll"),
    "windows-arm64": ("zip", "bin/distributor.dll", "distributor.dll"),
}

CLI_BINARY_BASENAMES: Tuple[str, ...] = (
    "distributor",
    "distributor-cli-shim",
    "distributor-launcher",
    "distributor-updater",
)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def pack_tar_gz_files(dest: Path, entries: List[Tuple[str, Path]]) -> None:
    tar_buf = io.BytesIO()
    with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
        for rel_path, src_file in sorted(entries, key=lambda item: item[0]):
            data = src_file.read_bytes()
            info = tarfile.TarInfo(name=rel_path)
            info.size = len(data)
            info.mode = 0o755
            info.mtime = 0
            info.uid = 0
            info.gid = 0
            info.uname = ""
            info.gname = ""
            tf.addfile(info, io.BytesIO(data))
    dest.parent.mkdir(parents=True, exist_ok=True)
    with dest.open("wb") as raw:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0, compresslevel=9) as gz:
            gz.write(tar_buf.getvalue())


def pack_zip_files(dest: Path, entries: List[Tuple[str, Path]]) -> None:
    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for rel_path, src_file in sorted(entries, key=lambda item: item[0]):
            data = src_file.read_bytes()
            zi = zipfile.ZipInfo(filename=rel_path, date_time=(1980, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o755 << 16
            zf.writestr(zi, data)


def resolve_source_binary(
    target_key: str,
    filename: str,
    explicit: Dict[str, Path],
    blobs_dir: Path | None,
    build_dir: Path | None,
) -> Path | None:
    if target_key in explicit:
        p = explicit[target_key]
        if not p.is_file():
            raise FileNotFoundError(f"Explicit binary for {target_key} not found: {p}")
        return p.resolve()

    if blobs_dir is not None:
        for cand in (
            blobs_dir / target_key / filename,
            blobs_dir / target_key / "lib" / filename,
            blobs_dir / target_key / "bin" / filename,
        ):
            if cand.is_file():
                return cand.resolve()

    if build_dir is not None:
        sub = "bin" if target_key.startswith("windows-") else "lib"
        for variant in (f"{target_key}-release", target_key):
            for cand in (
                build_dir / variant / sub / filename,
                build_dir / variant / sub / "Release" / filename,
            ):
                if cand.is_file():
                    return cand.resolve()

    return None


def cli_filenames_for(target_key: str) -> List[Tuple[str, str]]:
    suffix = ".exe" if target_key.startswith("windows-") else ""
    return [(f"bin/{base}{suffix}", f"{base}{suffix}") for base in CLI_BINARY_BASENAMES]


def resolve_cli_binaries(
    target_key: str,
    explicit_dirs: Dict[str, Path],
    cli_blobs_dir: Path | None,
    blobs_dir: Path | None,
    build_dir: Path | None,
) -> List[Tuple[str, Path]] | None:
    wanted = cli_filenames_for(target_key)
    candidate_dirs: List[Path] = []
    if target_key in explicit_dirs:
        d = explicit_dirs[target_key]
        if not d.is_dir():
            raise FileNotFoundError(f"Explicit CLI dir for {target_key} not found: {d}")
        candidate_dirs.append(d)
    if cli_blobs_dir is not None:
        candidate_dirs.extend([
            cli_blobs_dir / target_key / "bin",
            cli_blobs_dir / target_key,
        ])
    if blobs_dir is not None:
        candidate_dirs.extend([
            blobs_dir / target_key / "bin",
            blobs_dir / target_key,
        ])
    if build_dir is not None:
        for variant in (f"{target_key}-release", target_key):
            candidate_dirs.extend([
                build_dir / variant / "bin",
                build_dir / variant / "bin" / "Release",
            ])

    for d in candidate_dirs:
        resolved: List[Tuple[str, Path]] = []
        ok = True
        for rel_path, fname in wanted:
            cand = d / fname
            if not cand.is_file():
                ok = False
                break
            resolved.append((rel_path, cand.resolve()))
        if ok:
            return resolved
    return None


def render_embedded_cli_manifest_dart(manifest_json: str) -> str:
    return (
        "// SPDX-License-Identifier: MIT\n"
        "// GENERATED BY scripts/pack_prebuilt_sdk.py — DO NOT EDIT BY HAND.\n"
        "//\n"
        "// Compiled-in copy of DISTRIBUTOR_CLI.json so `dart install` AOT binaries\n"
        "// (where Isolate.resolvePackageUri returns null) still verify downloaded\n"
        "// prebuilt CLI bundles against pinned SHA-256 digests.\n"
        "\n"
        "const String kEmbeddedDistributorCliManifestJson = r'''\n"
        f"{manifest_json}"
        "''';\n"
    )


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="Release semver without leading v (e.g. 1.0.6)")
    parser.add_argument("--abi-version", type=int, default=1, help="C ABI version (default: 1)")
    parser.add_argument("--repo", default="vantu03/distributor", help="GitHub owner/repo")
    parser.add_argument("--tag", default=None, help="Release tag (default: v<version>)")
    parser.add_argument(
        "--blobs-dir",
        type=Path,
        default=None,
        help="Directory containing <target>/<library> (and optional <target>/bin/<cli>)",
    )
    parser.add_argument(
        "--cli-blobs-dir",
        type=Path,
        default=None,
        help="Optional directory containing <target>/bin/distributor* binaries",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=repo_root / "build",
        help="Fallback CMake build root containing <target>-release/{lib,bin}/",
    )
    parser.add_argument(
        "--target",
        action="append",
        default=[],
        metavar="TARGET=PATH",
        help="Override SDK library path for a specific target (repeatable)",
    )
    parser.add_argument(
        "--cli-target",
        action="append",
        default=[],
        metavar="TARGET=DIR",
        help="Override CLI binary directory for a specific target (repeatable)",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="Output directory for release archives (default: dist/sdk-<version>)",
    )
    parser.add_argument(
        "--write-manifests",
        action="store_true",
        help="Update DISTRIBUTOR_SDK.json, DISTRIBUTOR_CLI.json, and cli_manifest.g.dart",
    )
    parser.add_argument(
        "--no-cli",
        action="store_true",
        help="Skip packaging distributor-cli archives and DISTRIBUTOR_CLI.json",
    )
    parser.add_argument(
        "--allow-partial",
        action="store_true",
        help="Allow missing targets (leave their SHA-256 fields empty)",
    )
    args = parser.parse_args()

    version = args.version.lstrip("v")
    tag = args.tag or f"v{version}"
    out_dir = (args.out_dir or (repo_root / "dist" / f"sdk-{version}")).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)

    explicit: Dict[str, Path] = {}
    for item in args.target:
        if "=" not in item:
            parser.error(f"--target must be TARGET=PATH, got: {item}")
        k, v = item.split("=", 1)
        if k not in TARGET_SPECS:
            parser.error(f"Unknown target '{k}'. Valid targets: {', '.join(TARGET_SPECS)}")
        explicit[k] = Path(v)

    explicit_cli: Dict[str, Path] = {}
    for item in args.cli_target:
        if "=" not in item:
            parser.error(f"--cli-target must be TARGET=DIR, got: {item}")
        k, v = item.split("=", 1)
        if k not in TARGET_SPECS:
            parser.error(f"Unknown target '{k}'. Valid targets: {', '.join(TARGET_SPECS)}")
        explicit_cli[k] = Path(v)

    release_base_url = f"https://github.com/{args.repo}/releases/download/{tag}"
    targets_manifest: Dict[str, Dict[str, object]] = {}
    cli_targets_manifest: Dict[str, Dict[str, object]] = {}
    checksum_lines: list[str] = []

    for target_key, (ext, rel_lib, filename) in TARGET_SPECS.items():
        archive_name = f"distributor-sdk-{version}-{target_key}.{ext}"
        src = resolve_source_binary(
            target_key=target_key,
            filename=filename,
            explicit=explicit,
            blobs_dir=args.blobs_dir,
            build_dir=args.build_dir,
        )
        if src is None:
            if not args.allow_partial:
                print(f"ERROR: Missing SDK binary for {target_key} ({filename})", file=sys.stderr)
                return 1
            targets_manifest[target_key] = {
                "archive": archive_name,
                "libraryRelativePath": rel_lib,
                "archiveSha256": "",
                "librarySha256": "",
            }
        else:
            archive_path = out_dir / archive_name
            if ext == "zip":
                pack_zip_files(archive_path, [(rel_lib, src)])
            else:
                pack_tar_gz_files(archive_path, [(rel_lib, src)])

            archive_sha = sha256_file(archive_path)
            archive_size = archive_path.stat().st_size
            lib_sha = sha256_file(src)

            targets_manifest[target_key] = {
                "archive": archive_name,
                "libraryRelativePath": rel_lib,
                "archiveSize": archive_size,
                "archiveSha256": archive_sha,
                "librarySha256": lib_sha,
            }
            checksum_lines.append(f"{archive_sha}  {archive_name}")
            print(
                f"[OK] SDK {target_key:14s} -> {archive_name} "
                f"({archive_size / 1024:.1f} KiB, lib={lib_sha[:12]}..., archive={archive_sha[:12]}...)"
            )

        if args.no_cli:
            continue

        cli_archive_name = f"distributor-cli-{version}-{target_key}.{ext}"
        exe_rel = "bin/distributor.exe" if target_key.startswith("windows-") else "bin/distributor"
        cli_files = resolve_cli_binaries(
            target_key=target_key,
            explicit_dirs=explicit_cli,
            cli_blobs_dir=args.cli_blobs_dir,
            blobs_dir=args.blobs_dir,
            build_dir=args.build_dir,
        )
        if cli_files is None:
            if not args.allow_partial:
                print(
                    f"ERROR: Missing CLI binaries for {target_key} "
                    f"({', '.join(f for _, f in cli_filenames_for(target_key))})",
                    file=sys.stderr,
                )
                return 1
            cli_targets_manifest[target_key] = {
                "archive": cli_archive_name,
                "executableRelativePath": exe_rel,
                "archiveSize": 0,
                "archiveSha256": "",
                "filesSha256": {rel: "" for rel, _ in cli_filenames_for(target_key)},
            }
        else:
            cli_archive_path = out_dir / cli_archive_name
            if ext == "zip":
                pack_zip_files(cli_archive_path, cli_files)
            else:
                pack_tar_gz_files(cli_archive_path, cli_files)

            cli_archive_sha = sha256_file(cli_archive_path)
            cli_archive_size = cli_archive_path.stat().st_size
            files_sha = {rel: sha256_file(path) for rel, path in sorted(cli_files, key=lambda x: x[0])}

            cli_targets_manifest[target_key] = {
                "archive": cli_archive_name,
                "executableRelativePath": exe_rel,
                "archiveSize": cli_archive_size,
                "archiveSha256": cli_archive_sha,
                "filesSha256": files_sha,
            }
            checksum_lines.append(f"{cli_archive_sha}  {cli_archive_name}")
            print(
                f"[OK] CLI {target_key:14s} -> {cli_archive_name} "
                f"({cli_archive_size / 1024:.1f} KiB, {len(files_sha)} bins, archive={cli_archive_sha[:12]}...)"
            )

    sums_path = out_dir / "SHA256SUMS.txt"
    sums_path.write_text("\n".join(checksum_lines) + "\n", encoding="utf-8")
    print(f"[OK] Wrote {sums_path}")

    sdk_manifest = {
        "version": version,
        "abiVersion": args.abi_version,
        "releaseBaseUrl": release_base_url,
        "targets": targets_manifest,
    }
    sdk_manifest_json = json.dumps(sdk_manifest, indent=2) + "\n"
    (out_dir / "DISTRIBUTOR_SDK.json").write_text(sdk_manifest_json, encoding="utf-8")

    cli_manifest_json = None
    if not args.no_cli:
        cli_manifest = {
            "version": version,
            "releaseBaseUrl": release_base_url,
            "targets": cli_targets_manifest,
        }
        cli_manifest_json = json.dumps(cli_manifest, indent=2) + "\n"
        (out_dir / "DISTRIBUTOR_CLI.json").write_text(cli_manifest_json, encoding="utf-8")

    if args.write_manifests:
        for rel in (
            Path("bindings/dart/DISTRIBUTOR_SDK.json"),
            Path("integrations/flutter/DISTRIBUTOR_SDK.json"),
        ):
            dest = repo_root / rel
            dest.write_text(sdk_manifest_json, encoding="utf-8")
            print(f"[OK] Updated {dest}")

        if cli_manifest_json is not None:
            dart_src = render_embedded_cli_manifest_dart(cli_manifest_json)
            for rel in (
                Path("bindings/dart/DISTRIBUTOR_CLI.json"),
                Path("integrations/flutter/DISTRIBUTOR_CLI.json"),
            ):
                dest = repo_root / rel
                dest.write_text(cli_manifest_json, encoding="utf-8")
                print(f"[OK] Updated {dest}")
            for rel in (
                Path("bindings/dart/lib/src/cli/cli_manifest.g.dart"),
                Path("integrations/flutter/lib/src/cli/cli_manifest.g.dart"),
            ):
                dest = repo_root / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_text(dart_src, encoding="utf-8")
                print(f"[OK] Updated {dest}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
