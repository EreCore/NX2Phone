/* SPDX-License-Identifier: GPL-2.0-or-later
 * Programs that are back at once are not ended for ever (stage/again.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <string.h>

#include "../../stage/again.h"

#define S(x) ((uint64_t)((x) * 1e9))
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void)
{
	static struct again a;
	static const char gms[] = "com.google.android.gms";

	/* run 0076: it was ended at these moments, and the next one had started so long after each */
	static const double ended[] = { 841.459, 845.476, 849.303, 851.519, 853.532, 855.744, 857.955 };
	static const double started[] = { 700.0, 842.360, 846.171, 850.045, 852.253, 854.227, 856.553 };
	int went = 0;
	for (size_t i = 0; i < sizeof(ended) / sizeof(ended[0]); i++) {
		if (again_held(&a, gms, S(started[i])))
			break;
		again_ended(&a, gms, S(started[i]), S(ended[i]));
		went++;
	}
	CHECK(went == 2);                       /* twenty times without this */
	CHECK(again_held(&a, gms, S(846.171)));
	CHECK(!again_held(&a, "com.google.android.gms:ui", S(846.171)));        /* somebody else */

	/* Nobody holds it any more, and it is started much later: it goes like everybody */
	CHECK(!again_held(&a, gms, S(1000)));
	again_ended(&a, gms, S(1000), S(1010));
	CHECK(!again_held(&a, gms, S(1010.7)));

	/* The user opens an app again just after it was ended, once: that does not make it one that is held */
	again_ended(&a, "org.example", S(10), S(2000));
	CHECK(!again_held(&a, "org.example", S(2002)));
	again_ended(&a, "org.example", S(2002), S(2100));
	CHECK(!again_held(&a, "org.example", S(2130)));

	/* More names than places: the oldest goes, nobody else is touched, and long names fit */
	char name[100];
	for (int i = 0; i < 40; i++) {
		snprintf(name, sizeof(name), "org.example.a.very.long.name.that.does.not.fit.into.its.place.by.far%d", i);
		again_ended(&a, name, S(1), S(3000 + i));
		snprintf(name, sizeof(name), "n%d", i);
		again_ended(&a, name, S(1), S(3000 + i));
	}
	CHECK(!again_held(&a, "n39", S(3040)));
	again_ended(&a, "n39", S(3040), S(3041));
	CHECK(again_held(&a, "n39", S(3042)));
	CHECK(!again_held(&a, "", S(3042)));
	puts("ok");
	return 0;
}
