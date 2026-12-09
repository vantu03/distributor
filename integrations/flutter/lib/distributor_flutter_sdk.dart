// SPDX-License-Identifier: MIT
// Thin, headless Flutter integration over package:distributor.
//
// Zero duplicate native Core linkage: desktop updates flow directly through
// package:distributor's single libdistributor CodeAsset. Mobile, Store and
// Web targets use pure-Dart providers without bundling desktop native libs.
export 'package:distributor/distributor.dart';

export 'src/distribution.dart';
export 'src/update_controller.dart';
