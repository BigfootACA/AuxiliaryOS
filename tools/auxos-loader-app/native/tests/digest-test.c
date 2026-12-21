// SPDX-License-Identifier: GPL-2.0
#include <errno.h>
#include <stdio.h>
#include "digest.h"

int main(void)
{
	int r = akl_verify_sha256("payload", sizeof("payload") - 1, NULL);

	if (r != -EINVAL) {
		fprintf(stderr, "digest-test: missing expected hash returned %d\n", r);
		return 1;
	}
	puts("digest-test: NULL expected hash rejected");
	return 0;
}
