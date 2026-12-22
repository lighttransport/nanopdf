/* SPDX-License-Identifier: Apache-2.0
 * replay_main.c — standalone driver: runs LLVMFuzzerTestOneInput over every
 * file named on the command line (seed corpus / crash reproducers). Used for
 * the ctest replay in normal and Safe-C builds, where libFuzzer is absent.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "npdf-safec.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);

static int run_file(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "replay: cannot open %s\n", path);
    return 0;
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  if (n < 0) {
    fclose(f);
    return 0;
  }
  size_t size = (size_t)n;
  uint8_t *_Owned _Nullable buf = (uint8_t *)malloc(size ? size : 1);
  if (!buf) {
    fclose(f);
    return 0;
  }
  size_t got = fread(npdf_mut_bytes_view(buf, size), 1, size, f);
  fclose(f);
  LLVMFuzzerTestOneInput(npdf_bytes_view(buf, got), got);
  free(_Take(buf));
  return 1;
}

int main(int argc, char **argv) {
  int ok = 0;
  for (int i = 1; i < argc; i++) ok += run_file(argv[i]);
  printf("replayed %d input(s)\n", ok);
  return ok == argc - 1 ? 0 : 1;
}
