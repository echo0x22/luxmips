/* reference for the page's QR encoder: ../luxterm/qrcodegen.c. Lines "LEVEL MASK TEXT" on stdin
 * (LEVEL L or M, MASK 0-7 or -1 for automatic) -> "SIZE BITS" (rows of 0/1, joined) or "-" */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "qrcodegen.h"
int main(void)
{
	static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
	char line[512], lvl;
	int mask, off;

	while (fgets(line, sizeof(line), stdin)) {
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "%c %d %n", &lvl, &mask, &off) < 2)
			return 2;
		if (!qrcodegen_encodeText(line + off, tmp, qr, lvl == 'L' ? qrcodegen_Ecc_LOW : qrcodegen_Ecc_MEDIUM, 1, 6,
					  (enum qrcodegen_Mask)mask, false)) {
			puts("-");
			continue;
		}
		int n = qrcodegen_getSize(qr);
		printf("%d ", n);
		for (int y = 0; y < n; y++)
			for (int x = 0; x < n; x++)
				putchar(qrcodegen_getModule(qr, x, y) ? '1' : '0');
		putchar('\n');
	}
	return 0;
}
