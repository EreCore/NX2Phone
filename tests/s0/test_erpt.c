/* SPDX-License-Identifier: GPL-2.0-or-later
 * The printer of Horizon's error reports against made-up data, whole and broken.
 * Project maintainer: EreCore (Dean Schroeder) */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int nx2p_erpt_print(const uint8_t *data, size_t len, void (*line)(const char *text, void *arg), void *arg);

static char out[65536];
static void add(const char *t, void *arg)
{
	(void)arg;
	if (strlen(out) + strlen(t) + 2 < sizeof(out)) {
		strcat(out, t);
		strcat(out, "\n");
	}
}
static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); puts(""); } } while (0)

int main(void)
{
	static const uint8_t whole[] = {
		0x87,
		0xa9, 'E', 'r', 'r', 'o', 'r', 'C', 'o', 'd', 'e', 0xa9, '2', '1', '6', '8', '-', '0', '0', '0', '2',
		0xa2, 'P', 'c', 0xcf, 0, 0, 0, 0x12, 0x34, 0x56, 0x78, 0x9a,
		0xa4, 'F', 'l', 'a', 'g', 0xc3,
		0xa1, 'n', 0xd1, 0xff, 0xfe,
		0xa3, 'R', 'e', 'g', 0x93, 1, 0xcd, 0x01, 0x00, 0xce, 0, 1, 0, 0,
		0xa3, 'B', 'i', 'n', 0xc4, 3, 0xde, 0xad, 0x00,
		0xa1, 'm', 0x81, 0xa1, 'k', 0xc0,
	};
	int n = nx2p_erpt_print(whole, sizeof(whole), add, NULL);
	CHECK(n == 7, "%d entries", n);
	CHECK(strstr(out, "  ErrorCode = 2168-0002\n"), "text: %s", out);
	CHECK(strstr(out, "  Pc = 0x123456789a\n"), "number");
	CHECK(strstr(out, "  Flag = true\n") && strstr(out, "  n = -2\n"), "bool, negative");
	CHECK(strstr(out, "  Reg = [1, 256, 0x10000]\n"), "array");
	CHECK(strstr(out, "  Bin = dead00\n") && strstr(out, "  m = {k: nil}\n"), "bytes, map");
	/* every shorter piece must be recognised as broken, without reading past its end */
	for (size_t l = 0; l < sizeof(whole); l++) {
		uint8_t *p = malloc(l ? l : 1);
		memcpy(p, whole, l);
		out[0] = 0;
		CHECK(nx2p_erpt_print(p, l, add, NULL) == -1, "cut at %zu", l);
		free(p);
	}
	/* noise must not crash or loop */
	srand(7);
	for (int i = 0; i < 200000; i++) {
		size_t l = (size_t)(rand() % 60) + 1;
		uint8_t *p = malloc(l);
		for (size_t k = 0; k < l; k++)
			p[k] = (uint8_t)rand();
		p[0] = 0x80 | (rand() & 15);
		out[0] = 0;
		(void)!nx2p_erpt_print(p, l, add, NULL);
		free(p);
	}
	printf("%s\n", failures ? "ERROR" : "OK");
	return failures != 0;
}
