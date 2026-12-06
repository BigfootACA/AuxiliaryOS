// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <linux/fuse.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void read_reply(int fd, uint64_t unique, const void *payload,
	size_t payload_size)
{
	unsigned char received[sizeof(fuse_out_header) + 256];
	fuse_out_header *header = (void *)received;
	ssize_t length;

	length = recv(fd, received, sizeof(received), 0);
	assert(length == (ssize_t)(sizeof(*header) + payload_size));
	assert(header->len == (uint32_t)length);
	assert(header->error == 0 && header->unique == unique);
	assert(!memcmp(received + sizeof(*header), payload, payload_size));
}

static void test_payload_reply(uint64_t unique, size_t payload_size)
{
	unsigned char payload[256];
	int pair[2];

	assert(payload_size <= sizeof(payload));
	for (size_t index = 0; index < payload_size; index++)
		payload[index] = (unsigned char)(index ^ 0xa5);
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	assert(auxfs_fuse_reply(pair[0], unique, 0, payload, payload_size) == 0);
	read_reply(pair[1], unique, payload, payload_size);
	close(pair[0]);
	close(pair[1]);
}

static void test_lookup_reply(void)
{
	test_payload_reply(0x1001, sizeof(fuse_entry_out));
}

static void test_getattr_reply(void)
{
	test_payload_reply(0x1002, sizeof(fuse_attr_out));
}

static void test_read_reply(void)
{
	test_payload_reply(0x1003, 37);
}

static void test_oneway_request(uint32_t opcode)
{
	char received;
	int pair[2];

	assert(auxfs_fuse_request_is_oneway(opcode));
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	assert(recv(pair[1], &received, sizeof(received), MSG_DONTWAIT) < 0);
	assert(errno == EAGAIN || errno == EWOULDBLOCK);
	close(pair[0]);
	close(pair[1]);
}

static void test_forget_request(void)
{
	test_oneway_request(FUSE_FORGET);
}

static void test_batch_forget_request(void)
{
	test_oneway_request(FUSE_BATCH_FORGET);
}

static void test_interrupt_request(void)
{
	test_oneway_request(FUSE_INTERRUPT);
}

int main(void)
{
	test_lookup_reply();
	test_getattr_reply();
	test_read_reply();
	test_forget_request();
	test_batch_forget_request();
	test_interrupt_request();
	return 0;
}
