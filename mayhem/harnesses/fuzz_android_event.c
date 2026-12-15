/*
 * libFuzzer harness: acrnprobe's parser for a User VM's Android
 * history_event line (android_event_analyze). In production acrnprobe reads
 * logs/history_event out of the guest's disk image (VM-controlled) and hands
 * every new line to android_event_analyze() via sender.c; the line is a
 * pointer into the mmap'd file with its length, so the harness passes the
 * fuzz bytes the same way (a NUL is appended only so the error-path log
 * format "%s" stays inside the buffer, as the file mapping does in practice).
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "android_events.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	char *msg = malloc(size + 1);
	char *result = NULL;
	size_t rsize = 0;

	if (!msg)
		return 0;
	memcpy(msg, data, size);
	msg[size] = '\0';
	if (android_event_analyze(msg, size, &result, &rsize) == 0)
		free(result);
	free(msg);
	return 0;
}
