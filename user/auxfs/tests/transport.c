#include "../transport.h"

#include <assert.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>

int main(void)
{
	struct auxfs_transport transport;
	char buffer[8];
	size_t count;
	int incoming[2], outgoing[2];

	signal(SIGPIPE, SIG_IGN);
	assert(pipe(incoming) == 0 && pipe(outgoing) == 0);
	assert(auxfs_transport_init(&transport, incoming[0], outgoing[1]) == 0);
	assert(write(incoming[1], "abc", 3) == 3);
	assert(auxfs_transport_read(&transport, buffer, 3,
		auxfs_transport_clock(&transport) + 1000, &count) == 0);
	assert(count == 3 && memcmp(buffer, "abc", 3) == 0);
	assert(auxfs_transport_write(&transport, "xy", 2,
		auxfs_transport_clock(&transport) + 1000, &count) == 0);
	assert(count == 2 && read(outgoing[0], buffer, sizeof(buffer)) == 2);
	assert(memcmp(buffer, "xy", 2) == 0);
	close(incoming[1]);
	assert(auxfs_transport_read(&transport, buffer, sizeof(buffer),
		auxfs_transport_clock(&transport) + 1000, &count) != 0);
	assert(transport.dead && count == 0);
	assert(auxfs_transport_write(&transport, "x", 1,
		auxfs_transport_clock(&transport) + 1000, &count) != 0);
	assert(count == 0);
	close(incoming[0]);
	close(outgoing[0]);
	close(outgoing[1]);

	assert(pipe(incoming) == 0 && pipe(outgoing) == 0);
	assert(auxfs_transport_init(&transport, incoming[0], outgoing[1]) == 0);
	assert(auxfs_transport_read(&transport, buffer, sizeof(buffer),
		auxfs_transport_clock(&transport) + 20, &count) != 0);
	assert(transport.dead && count == 0);
	assert(write(incoming[1], "x", 1) == 1);
	assert(auxfs_transport_read(&transport, buffer, sizeof(buffer),
		auxfs_transport_clock(&transport) + 1000, &count) != 0);
	assert(count == 0);
	close(incoming[0]);
	close(incoming[1]);
	close(outgoing[0]);
	close(outgoing[1]);
	return 0;
}
