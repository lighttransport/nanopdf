/* SPDX-License-Identifier: Apache-2.0
 * fuzz_pdfa.c — libFuzzer harness for the PDF/A checker: every part and the
 * strictest level.
 */
#include <stdint.h>

#include "npdf-pdfa.h"

int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size);
int LLVMFuzzerTestOneInput(const uint8_t *__counted_by(size) data, size_t size) {
  for (int part = 1; part <= 4; ++part) {
    npdf_pdfa_report report = {0};
    npdf_pdfa_check(data, size, part, part == 4 ? 'F' : 'A', &report);
    npdf_pdfa_report_destroy(&report);
  }
  return 0;
}
