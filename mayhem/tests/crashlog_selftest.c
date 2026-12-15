/*
 * Known-answer tests for the acrn_crashlog code the fuzz targets reach:
 * android_event_analyze() (Android history_event line parser),
 * and load_conf() on the shipped acrnprobe.xml.
 * Prints one "PASS <name>" / "FAIL <name>" line per check; mayhem/test.sh
 * counts them. Built with the project's normal flags by mayhem/build.sh.
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "load_conf.h"
#include "android_events.h"

static int failed;

static void check(int ok, const char *name)
{
	printf("%s %s\n", ok ? "PASS" : "FAIL", name);
	if (!ok)
		failed++;
}

static void test_android_event(void)
{
	const char line[] = "CRASH    0b34ae1afba54aee5cd0  2017-11-11/03:12:59  JAVACRASH /data/logs/crashlog0_xyz\n";
	const char expect[] = "0b34ae1afba54aee5cd0\0CRASH\0JAVACRASH\0/data/logs/crashlog0_xyz";
	char *res = NULL;
	size_t rsize = 0;
	int ret = android_event_analyze(line, strlen(line), &res, &rsize);

	check(ret == 0, "android_event_valid_returns_0");
	check(ret == 0 && rsize == sizeof(expect) && memcmp(res, expect, sizeof(expect)) == 0,
	      "android_event_fields");
	free(res);

	res = NULL;
	ret = android_event_analyze("crash lowercase is not an event\n", 31, &res, &rsize);
	check(ret == -1 && res == NULL, "android_event_invalid_rejected");

	/* key must be exactly 20 chars of [0-9a-z] */
	const char shortkey[] = "REBOOT 0b34ae1a 2017-11-11/03:12:59 POWER-ON rest\n";
	ret = android_event_analyze(shortkey, strlen(shortkey), &res, &rsize);
	check(ret == -1, "android_event_short_key_rejected");
}

static void test_conf(const char *path)
{
	struct trigger_t *t;
	int ret = load_conf(path);

	check(ret == 0, "load_conf_shipped_xml");
	t = get_trigger_by_name("t_pstore");
	check(t != NULL && t->type && !strcmp(t->type, "node"), "load_conf_trigger_t_pstore");
	check(conf.sender[0] && conf.sender[0]->name &&
	      !strcmp(conf.sender[0]->name, "crashlog"), "load_conf_sender_crashlog");
	check(get_trigger_by_name("no_such_trigger") == NULL, "load_conf_unknown_trigger");
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <acrnprobe.xml>\n", argv[0]);
		return 2;
	}
	test_android_event();
	test_conf(argv[1]);
	printf("DONE failed=%d\n", failed);
	return failed ? 1 : 0;
}
