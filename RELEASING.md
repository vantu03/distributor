# Releasing Distributor

All build, verification, SDK packaging, and release steps run locally via CLI
commands. Distributor does **not** use GitHub Actions, OIDC, or automated
publishing workflows.

## 1. Build and Verify Native SDK (Per Host Platform)

```sh
export VCPKG_ROOT=/opt/vcpkg
cmake --preset linux-x64-release
cmake --build build/linux-x64-release
ctest --preset linux-x64-release --output-on-failure
```

Confirm all 11 test suites pass, including `distributor.abi_symbols`,
`distributor.e2e`, `distributor.delta_packagers`, and `distributor.installed_sdk`.

## 2. Package the Native SDK Archive

```sh
cd build/linux-x64-release
cpack -G TGZ
sha256sum distributor-sdk-*.tar.gz lib/libdistributor.so.1
```

Record the archive and library SHA-256 digests in
`bindings/dart/DISTRIBUTOR_SDK.json` before cutting a public Dart/Flutter
release.

## 3. Verify Dart and Flutter Bindings

```sh
cd bindings/dart
dart pub get
dart analyze
dart test --reporter=expanded

cd ../../integrations/flutter
flutter pub get
flutter analyze
flutter test --reporter=expanded
```

## 4. Tag and Publish Manually

Git tags and GitHub Releases (hosting the CPack SDK archives) are created
manually after review. Dart/Flutter packages (`distributor` and
`distributor_flutter_sdk`) are only published manually via `dart pub publish`
after explicit approval and verification that package names do not collide with
legacy packages.
