/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"../backoff.h"
#include<stdio.h>

static unsigned failures;

static void check(bool condition,const char*message){
	if(condition)return;
	failures++;
	printf("FAIL: %s\n",message);
}

int main(void){
	desktop_shell_backoff backoff={0};
	uint64_t now=1000;
	unsigned tries=0;
	check(desktop_shell_backoff_due(&backoff,now),"a first call is due at once");
	desktop_shell_backoff_failed(&backoff,now);
	check(!desktop_shell_backoff_due(&backoff,now+DESKTOP_SHELL_BACKOFF_MIN_MS-1U)&&
		desktop_shell_backoff_due(&backoff,now+DESKTOP_SHELL_BACKOFF_MIN_MS),
		"a failure waits the shortest delay");
	/* A service that stays away for a minute is called a handful of times, not every frame. */
	for(uint64_t t=now;t<now+60000U;t+=50U)
		if(desktop_shell_backoff_due(&backoff,t)){
			tries++;
			desktop_shell_backoff_failed(&backoff,t);
		}
	check(tries<=12&&backoff.delay_ms==DESKTOP_SHELL_BACKOFF_MAX_MS,
		"repeated failures back off up to the longest delay");
	desktop_shell_backoff_reset(&backoff);
	check(desktop_shell_backoff_due(&backoff,now)&&!backoff.delay_ms,
		"a reconnect makes the next call due at once");
	if(failures){
		printf("desktop-shell backoff selftest: %u failure(s)\n",failures);
		return 1;
	}
	printf("desktop-shell backoff selftest: all checks passed\n");
	return 0;
}
