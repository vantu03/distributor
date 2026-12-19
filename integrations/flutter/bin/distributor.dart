// SPDX-License-Identifier: MIT
import 'dart:io';

import 'package:distributor_flutter/src/cli/distributor_cli.dart';

Future<void> main(List<String> args) async {
  exitCode = await runDistributorCli(args);
}
