/* tests for blockcfg: the dwmblocks files pdwmbar reads */
#include "blockcfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int fails;

#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);   \
			fails++;                                                  \
		}                                                                 \
	} while (0)

static void put(const char *dir, const char *name, const char *text)
{
	char path[512];
	FILE *f;

	snprintf(path, sizeof path, "%s/%s", dir, name);
	f = fopen(path, "w");
	if (!f) {
		perror(path);
		exit(1);
	}
	fputs(text, f);
	fclose(f);
}

int main(void)
{
	char dir[] = "/tmp/test_blockcfg.XXXXXX", sub[600], cfg[600];
	BlockList l;

	/* the PC running the tests may have phyOS's own block files */
	setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", "/nonexistent/system", 1);
	if (!mkdtemp(dir)) return 1;
	snprintf(sub, sizeof sub, "%s/statusbar", dir);
	mkdir(sub, 0755);
	snprintf(cfg, sizeof cfg, "%s/dwmblocks.cfg", dir);

	/* the layout pOS-make-bar and physettings write */
	put(dir, "dwmblocks.cfg",
	    "# made by pOS-make-bar\n"
	    "blocks = (\n"
	    "@include \"statusbar/pOS-clock.cfg\",\n"
	    "@include \"statusbar/pOS-battery.cfg\",\n"
	    "@include \"statusbar/missing.cfg\",\n"
	    "  { cmd = \"echo \\\"hi\\\" | tr a-z A-Z\"; interval = 5; signal = 0; } // inline\n"
	    ");\n");
	put(sub, "pOS-clock.cfg", "{\ncmd = \"pOS-clock\";\ninterval = 60;\nsignal = 1;\n}\n");
	put(sub, "pOS-battery.cfg", "/* c comment */ { cmd = \"pOS-battery\"; interval = 5; signal = 3; }");
	CHECK(blockcfg_load(&l, cfg) == 0);
	CHECK(l.n == 3);
	if (l.n == 3) {
		CHECK(!strcmp(l.v[0].name, "pOS-clock"));
		CHECK(!strcmp(l.v[0].cmd, "pOS-clock"));
		CHECK(l.v[0].interval == 60 && l.v[0].signal == 1 && l.v[0].critical == -1);
		CHECK(!strcmp(l.v[1].name, "pOS-battery"));
		CHECK(l.v[1].critical == 20); /* the battery default */
		CHECK(!strcmp(l.v[2].cmd, "echo \"hi\" | tr a-z A-Z"));
		CHECK(!strcmp(l.v[2].name, "echo"));
	}
	CHECK(l.error && strstr(l.error, "missing.cfg")); /* a missing file is reported */
	blockcfg_free(&l);

	/* critical given, signal out of range, long command (dwmblocks cut at 49) */
	put(dir, "dwmblocks.cfg",
	    "blocks = ( { cmd = \"/usr/bin/pOS-volume --with-a-very-long-argument-list-that-dwmblocks-cut\";"
	    " interval = 0; signal = 99; critical = 15; } );");
	CHECK(blockcfg_load(&l, cfg) == 0);
	CHECK(l.n == 1);
	if (l.n == 1) {
		CHECK(!strcmp(l.v[0].name, "pOS-volume"));
		CHECK(strlen(l.v[0].cmd) > 60);
		CHECK(l.v[0].signal == 0);
		CHECK(l.v[0].critical == 15);
	}
	blockcfg_free(&l);

	/* audio: pOS-volume follows volume changes unless it says no */
	put(sub, "pOS-volume.cfg", "{ cmd = \"pOS-volume\"; interval = 0; signal = 10; }");
	put(dir, "dwmblocks.cfg",
	    "blocks = ( @include \"statusbar/pOS-volume.cfg\",\n"
	    "  { cmd = \"/usr/local/bin/pOS-volume\"; audio = false; },\n"
	    "  { cmd = \"my-volume\"; audio = true; },\n"
	    "  { cmd = \"my-mic\"; audio = 1; signal = 4; },\n"
	    "  { cmd = \"pOS-clock\"; } );");
	CHECK(blockcfg_load(&l, cfg) == 0);
	CHECK(l.n == 5);
	if (l.n == 5) {
		CHECK(l.v[0].audio == 1 && l.v[0].signal == 10);
		CHECK(l.v[1].audio == 0);
		CHECK(l.v[2].audio == 1);
		CHECK(l.v[3].audio == 1 && l.v[3].signal == 4);
		CHECK(l.v[4].audio == 0);
	}
	blockcfg_free(&l);

	/* an include missing from the user's folder comes from the shipped files;
	 * a user file with the same name wins */
	{
		char sys[] = "/tmp/test_blockcfg_sys.XXXXXX", ssub[600];

		if (!mkdtemp(sys)) return 1;
		snprintf(ssub, sizeof ssub, "%s/statusbar", sys);
		mkdir(ssub, 0755);
		put(ssub, "pOS-gpu.cfg", "{ cmd = \"pOS-gpu\"; interval = 5; signal = 12; }");
		put(ssub, "pOS-clock.cfg", "{ cmd = \"shipped-clock\"; interval = 60; signal = 1; }");
		setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", sys, 1);
		put(sub, "pOS-clock.cfg", "{ cmd = \"pOS-clock\"; interval = 60; signal = 1; }");
		put(dir, "dwmblocks.cfg",
		    "blocks = ( @include \"statusbar/pOS-clock.cfg\", @include \"statusbar/pOS-gpu.cfg\","
		    " @include \"statusbar/nowhere.cfg\" );");
		CHECK(blockcfg_load(&l, cfg) == 0);
		CHECK(l.n == 2);
		if (l.n == 2) {
			CHECK(!strcmp(l.v[0].cmd, "pOS-clock"));
			CHECK(!strcmp(l.v[1].name, "pOS-gpu") && l.v[1].signal == 12);
		}
		CHECK(l.error && strstr(l.error, "nowhere.cfg"));
		blockcfg_free(&l);
		setenv("PHYOS_DWMBLOCKS_SYSTEM_DIR", "/nonexistent/system", 1);
		snprintf(ssub, sizeof ssub, "rm -rf '%s'", sys);
		if (system(ssub) != 0) fails++;
	}

	/* broken files */
	put(dir, "dwmblocks.cfg", "blocks = ( { cmd = \"x\"; ");
	CHECK(blockcfg_load(&l, cfg) < 0 && l.error);
	blockcfg_free(&l);
	CHECK(blockcfg_load(&l, "/nonexistent/dwmblocks.cfg") < 0 && l.error);
	blockcfg_free(&l);

	/* percent */
	CHECK(blockcfg_percent("\xef\x89\x80 15%") == 15);
	CHECK(blockcfg_percent("C 100%") == 100);
	CHECK(blockcfg_percent("12:34") == -1);
	CHECK(blockcfg_percent("v2 at 7%") == 7);

	put(dir, "x", "");
	snprintf(cfg, sizeof cfg, "rm -rf '%s'", dir);
	if (system(cfg) != 0) fails++;
	if (fails) {
		fprintf(stderr, "test_blockcfg: %d failed\n", fails);
		return 1;
	}
	puts("test_blockcfg: ok");
	return 0;
}
