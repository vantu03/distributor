# Distributor triplet: Windows arm64. Static archives and the static MSVC CRT
# (/MT) so setup, launcher and updater run without a VC++ redistributable.
set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE static)
