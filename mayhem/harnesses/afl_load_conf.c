/*
 * AFL file-input harness: acrnprobe's XML configuration loader
 * (load_conf, misc/debug_tools/acrn_crashlog/acrnprobe/load_conf.c), the
 * same call acrnprobe's main() makes on its -c config file. load_conf()
 * fills the process-global `conf` and never frees it, so each input runs in
 * its own process (AFL fork server) instead of an in-process loop.
 */
#include <stdio.h>
#include "load_conf.h"

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <acrnprobe.xml>\n", argv[0]);
		return 2;
	}
	return load_conf(argv[1]) == 0 ? 0 : 1;
}
