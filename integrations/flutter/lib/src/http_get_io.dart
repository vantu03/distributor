// SPDX-License-Identifier: MIT
// IO implementation of lightweight HTTP GET (Android, iOS, Linux, macOS, Windows).
import 'dart:convert';
import 'dart:io';

Future<String> httpGetText(
  Uri uri, {
  Map<String, String> headers = const {},
  Duration timeout = const Duration(seconds: 15),
}) async {
  final client = HttpClient()..connectionTimeout = timeout;
  try {
    final req = await client.getUrl(uri).timeout(timeout);
    for (final entry in headers.entries) {
      req.headers.set(entry.key, entry.value);
    }
    final res = await req.close().timeout(timeout);
    final body = await utf8.decodeStream(res).timeout(timeout);
    if (res.statusCode < 200 || res.statusCode >= 300) {
      throw HttpException('HTTP ${res.statusCode} for $uri', uri: uri);
    }
    return body;
  } finally {
    client.close();
  }
}
