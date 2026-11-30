/*
 * sweetlog: mirror SpringBoard's unified-log output to /dev/console, which on this port is
 * the panel console (the same channel sweetprobe uses). Injected as a launchd job, because
 * the window server and SpringBoard are platform binaries we cannot inject into.
 *
 * Falls back to "log show" when "log stream" cannot run (older logd, no streaming support).
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *kPredicate = "process == \"SpringBoard\"";

int
main(void)
{
	int con = open("/dev/console", O_WRONLY | O_NOCTTY | O_NONBLOCK);

	if (con < 0) {
		return 1;
	}
	(void)write(con, "SWEETLOG: starting log stream for SpringBoard\n", 47);
	if (dup2(con, 1) < 0 || dup2(con, 2) < 0) {
		return 1;
	}
	execl("/usr/bin/log", "log", "stream", "--style", "compact",
	    "--predicate", kPredicate, (char *)NULL);
	execl("/usr/bin/log", "log", "show", "--last", "10m", "--style", "compact",
	    "--predicate", kPredicate, (char *)NULL);
	(void)write(con, "SWEETLOG: cannot exec /usr/bin/log\n", 36);
	return 1;
}
