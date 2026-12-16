// SPDX-License-Identifier: MIT
// Web/non-IO stub: callers on Web should pass a custom `fetcher` (e.g. using
// package:http or fetch) or use CustomApiUpdateProvider with their own client.

Future<String> httpGetText(
  Uri uri, {
  Map<String, String> headers = const {},
  Duration timeout = const Duration(seconds: 15),
}) {
  throw UnsupportedError(
    'Default dart:io HttpClient is unavailable on Web. Pass a custom `fetcher` '
    'to ManifestUpdateProvider or use CustomApiUpdateProvider.',
  );
}
