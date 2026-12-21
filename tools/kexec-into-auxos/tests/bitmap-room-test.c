// SPDX-License-Identifier: GPL-2.0
#include <stdio.h>
#include <stdlib.h>

size_t bitmap_room(const char *iomem);

int main(int argc, char **argv)
{
	size_t fallback, span;

	if (argc != 2) {
		fprintf(stderr, "usage: %s IOMEM\n", argv[0]);
		return 2;
	}
	fallback = bitmap_room("none");
	span = bitmap_room(argv[1]);
	printf("bitmap-room: fallback=%zu span=%zu\n", fallback, span);
	return fallback == span ? 0 : 1;
}
