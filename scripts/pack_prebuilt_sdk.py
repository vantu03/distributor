#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Package prebuilt libdistributor binaries into deterministic GitHub Release
SDK archives and update DISTRIBUTOR_SDK.json manifests for Dart & Flutter."""

from __future__ import annotations

import argparse
import gzip
import hashlib
import io
import json
import os
import sys
import tarfile
import zipfile
from pathlib import Path
from typing import Dict, Tuple

TARGET_SPECS: Dict[str, Tuple[str, str, str]] = {
    # target_key: (archive_ext, library_relative_path, source_filename)
    "linux-x64": ("tar.gz", "lib/libdistributor.so.1", "libdistributor.so.1"),
    "linux-arm64": ("tar.gz", "lib/libdistributor.so.1", "libdistributor.so.1"),
    "macos-arm64": ("tar.gz", "lib/libdistributor.1.dylib", "libdistributor.1.dylib"),
    "macos-x64": ("tar.gz", "lib/libdistributor.1.dylib", "libdistributor.1.dylib"),
    "windows-x64": ("zip", "bin/distributor.dll", "distributor.dll"),
    "windows-arm64": ("zip", "bin/distributor.dll", "distributor.dll"),
}


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest().lower()


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def pack_tar_gz(dest: Path, rel_path: str, src_file: Path) -> None:
    data = src_file.read_bytes()
    tar_buf = io.BytesIO()
    with tarfile.open(fileobj=tar_buf, mode="w", format=tarfile.PAX_FORMAT) as tf:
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


def pack_zip(dest: Path, rel_path: str, src_file: Path) -> None:
    data = src_file.read_bytes()
    dest.parent.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(dest, mode="w", compression=zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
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
        candidate = blobs_dir / target_key / filename
        if candidate.is_file():
            return candidate.resolve()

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


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--version", required=True, help="Release semver without leading v (e.g. 1.0.2)")
    parser.add_argument("--abi-version", type=int, default=1, help="C ABI version (default: 1)")
    parser.add_argument("--repo", default="vantu03/distributor", help="GitHub owner/repo")
    parser.add_argument("--tag", default=None, help="Release tag (default: v<version>)")
    parser.add_argument(
        "--blobs-dir",
        type=Path,
        default=None,
        help="Directory containing <target>/<library> binaries (e.g. integrations/flutter/blobs)",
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
        help="Override binary path for a specific target (repeatable)",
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
        help="Update bindings/dart/DISTRIBUTOR_SDK.json and integrations/flutter/DISTRIBUTOR_SDK.json",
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

    release_base_url = f"https://github.com/{args.repo}/releases/download/{tag}"
    targets_manifest: Dict[str, Dict[str, object]] = {}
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
                print(f"ERROR: Missing binary for {target_key} ({filename})", file=sys.stderr)
                return 1
            targets_manifest[target_key] = {
                "archive": archive_name,
                "libraryRelativePath": rel_lib,
                "archiveSha256": "",
                "librarySha256": "",
            }
            continue

        archive_path = out_dir / archive_name
        if ext == "zip":
            pack_zip(archive_path, rel_lib, src)
        else:
            pack_tar_gz(archive_path, rel_lib, src)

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
            f"[OK] {target_key:14s} -> {archive_name} "
            f"({archive_size / 1024:.1f} KiB, lib sha256={lib_sha[:12]}..., archive sha256={archive_sha[:12]}...)"
        )

    sums_path = out_dir / "SHA256SUMS.txt"
    sums_path.write_text("\n".join(checksum_lines) + "\n", encoding="utf-8")
    print(f"[OK] Wrote {sums_path}")

    manifest = {
        "version": version,
        "abiVersion": args.abi_version,
        "releaseBaseUrl": release_base_url,
        "targets": targets_manifest,
    }
    manifest_json = json.dumps(manifest, indent=2) + "\n"
    (out_dir / "DISTRIBUTOR_SDK.json").write_text(manifest_json, encoding="utf-8")

    if args.write_manifests:
        for rel in (
            Path("bindings/dart/DISTRIBUTOR_SDK.json"),
            Path("integrations/flutter/DISTRIBUTOR_SDK.json"),
        ):
            dest = repo_root / rel
            dest.write_text(manifest_json, encoding="utf-8")
            print(f"[OK] Updated {dest}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
