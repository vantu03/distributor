// SPDX-License-Identifier: MIT
// Conditional HTTP GET helper so distributor_flutter_sdk compiles cleanly on
// Flutter Web without importing dart:io unconditionally.
export 'http_get_stub.dart' if (dart.library.io) 'http_get_io.dart';
