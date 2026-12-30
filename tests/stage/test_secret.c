/* SPDX-License-Identifier: GPL-2.0-or-later
 * Keys, passwords and addresses do not get into the log, and everything else does (stage/secret.h).
 * Project maintainer: EreCore (Dean Schroeder)
 */
#include <stdio.h>
#include <string.h>

#include "../../stage/secret.h"

static const struct { const char *in, *out; } lines[] = {
	/* what an app writes while somebody signs in (all of it made up) */
	{ "D GmsHttpFormClient: Token=aas_et/AKppINbmade0up1made2up3-made_up==&Email=some.one%40gmail.com&service=ac2dm",
	  "D GmsHttpFormClient: Token=<hidden>&Email=<mail>&service=ac2dm" },
	{ "D GmsHttpFormClient: Auth=ya29.a0AfmadeUp1-2_3madeUpmadeUp", "D GmsHttpFormClient: Auth=<hidden>" },
	{ "oauth_token=oauth2_4/0AdQmade1up2made3up4", "oauth_token=<hidden>" },
	{ "Token=aas_et%2FAKppINbmade0up1made2up3&x=1", "Token=<hidden>&x=1" },
	{ "code 4/0AVGmadeup1madeup2madeup3 and 1//0gmadeup1madeup2madeup3.", "code <hidden> and <hidden>" },
	{ "androidId=3f1c9ab0d2e4f567", "androidId=<hidden>" },
	{ "Authorization: Bearer eyJhbGciOiJSUzI1NiJ9.eyJtYWRlIjoidXAifQ.sig", "Authorization: Bearer <hidden>" },
	{ "Authorization: Bearer 0123456789abcdef0123", "Authorization: Bearer <hidden>" },
	{ "{\"access_token\":\"abcdefgh12345678ijkl\",\"n\":3}", "{\"access_token\":\"<hidden>\",\"n\":3}" },
	{ "{\"password\" : \"x1\"}", "{\"password\" : \"**\"}" },
	{ "password=secret user=x", "password=****** user=x" },
	{ "Passwd: \"a-much-longer-one\"", "Passwd: \"<hidden>\"" },
	{ "mail a@b.de, some.one+x@mail.example.org!", "mail <mail>, <mail>!" },
	/* and what has to stay readable */
	{ "ActivityRecord{token=android.os.BinderProxy@18bfaa2 t28}", "ActivityRecord{token=android.os.BinderProxy@18bfaa2 t28}" },
	{ "android.hardware.graphics.composer@2.4::IComposer", "android.hardware.graphics.composer@2.4::IComposer" },
	{ "/data/dalvik-cache/arm64/system@framework@boot.art", "/data/dalvik-cache/arm64/system@framework@boot.art" },
	{ "/system/lib64/hw/mapper@4.0-impl.so", "/system/lib64/hw/mapper@4.0-impl.so" },
	{ "x@y.apk@classes.vdex", "x@y.apk@classes.vdex" },
	{ "'/data/resource-cache/data@com.example.app@idmap'", "'/data/resource-cache/data@com.example.app@idmap'" },
	{ "/data/dalvik-cache/arm64/system@app@org.example.home@x", "/data/dalvik-cache/arm64/system@app@org.example.home@x" },
	{ "Proc: token=Token{9d1c2a u0 org.example/.App}, session=12", "Proc: token=Token{9d1c2a u0 org.example/.App}, session=12" },
	{ "GmsAuth: token: null, sid=", "GmsAuth: token: null, sid=" },
	{ "SystemServiceRegistry: No service published for: wifi", "SystemServiceRegistry: No service published for: wifi" },
	{ "@ = : %40 %4 a@ @b.de password=", "@ = : %40 %4 a@ @b.de password=" },
	{ "", "" },
};

int main(void)
{
	int bad = 0;
	for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
		char b[400];
		snprintf(b, sizeof(b), "%s", lines[i].in);
		secret_hide(b);
		if (strcmp(b, lines[i].out)) {
			printf("%zu: '%s'\n     became '%s'\n    instead of '%s'\n", i, lines[i].in, b, lines[i].out);
			bad++;
		}
	}
	/* one that is as long as a line can be, with the key where it used to be cut in two */
	static char l[4400], key[300];
	memset(l, 'x', 990);
	strcpy(l + 990, " Auth=ya29.");
	for (size_t i = 0; i < sizeof(key) - 1; i++)
		key[i] = "aB3-_9"[i % 6];
	strcat(l, key);
	strcat(l, " end");
	secret_hide(l);
	if (strcmp(l + 990, " Auth=<hidden> end")) {
		printf("long: '%s'\n", l + 990);
		bad++;
	}
	puts(bad ? "FAILED" : "ok");
	return bad != 0;
}
