/* SPDX-License-Identifier: GPL-2.0-only */
/* The module matrix LuxMenu's phone_qr() draws for a text: the same encoder and
 * the same parameters as ui/cast.c. Prints one line of 0/1 per row (test_pairing.py
 * compares it with the modules of a screenshot). */
#include "../../luxterm/qrcodegen.h"
#include <stdio.h>

int main(int argc, char **argv) {
  static uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(8)],
      tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
  int n;

  if (argc != 2 ||
      !qrcodegen_encodeText(argv[1], tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 8,
                            qrcodegen_Mask_AUTO, false))
    return 1;
  n = qrcodegen_getSize(qr);
  for (int y = 0; y < n; y++) {
    for (int x = 0; x < n; x++)
      putchar(qrcodegen_getModule(qr, x, y) ? '1' : '0');
    putchar('\n');
  }
  return 0;
}
