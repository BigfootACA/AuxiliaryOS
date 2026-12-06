#ifndef AUXFS_TRANSPORT_H
#define AUXFS_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

struct auxfs_transport {
	int input;
	int output;
	int dead;
};

int auxfs_transport_init(struct auxfs_transport *transport, int input, int output);
uint64_t auxfs_transport_clock(void *context);
int auxfs_transport_read(void *context, void *buffer, size_t length,
	uint64_t deadline, size_t *transferred);
int auxfs_transport_write(void *context, const void *buffer, size_t length,
	uint64_t deadline, size_t *transferred);

#endif
