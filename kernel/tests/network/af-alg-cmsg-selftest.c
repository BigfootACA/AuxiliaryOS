/* SPDX-License-Identifier: GPL-2.0-only */
#define TAG "af-alg-cmsg-test"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<string.h>
#include<sys/socket.h>
#include<linux/if_alg.h>
#include<kernel/fs/filesystem.h>
#include<kernel/core/log.h>
#include<kernel/crypt/crypto.h>
#include<kernel/net/socket.h>
#include<kernel/task/task.h>
#include<kernel/tests/selftest.h>

#define ALG_CONTROL_SIZE 256
#define ALG_CMSG_HEADER_SIZE CMSG_SPACE(0)

typedef struct alg_control{
	struct cmsghdr first;
	uint8_t first_data[ALG_CONTROL_SIZE-2*ALG_CMSG_HEADER_SIZE];
	struct cmsghdr second;
}alg_control;

_Static_assert(sizeof(alg_control)==ALG_CONTROL_SIZE,
	"AF_ALG control fixture must fill the kernel control buffer");
_Static_assert(offsetof(alg_control,second)==
	CMSG_SPACE(sizeof(((alg_control*)0)->first_data)),
	"AF_ALG trailing header must follow the aligned first message");

static unsigned checks,failures;

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	log_error("failed: %s",message);
}

static int alg_socket(file **out, const char *type, const char *name)
{
	struct sockaddr_alg address = {
		.salg_family = AF_ALG,
	};
	socket_address socket_address = { .length = sizeof(address) };
	file *fo = NULL;
	int ret;

	memcpy(address.salg_type, type,
	       MIN(strlen(type), sizeof(address.salg_type) - 1));
	memcpy(address.salg_name, name,
	       MIN(strlen(name), sizeof(address.salg_name) - 1));
	memcpy(socket_address.data, &address, sizeof(address));
	ret = socket_create_file(AF_ALG, SOCK_SEQPACKET, 0, &fo);
	if (ret)
		return ret;
	ret = socket_bind(socket_from_file(fo), &socket_address);
	if (ret) {
		file_unref(fo);
		return ret;
	}
	*out = fo;
	return 0;
}

static int alg_set_key(socket *sock, const uint8_t *key, size_t length)
{
	socket_buffer option = {
		.address = (uintn_t)key,
		.length = length,
	};

	return socket_setsockopt(sock, SOL_ALG, ALG_SET_KEY, &option);
}

/* Ends the first request of the test as a signal would. */
struct alg_interrupter {
	task *owner;
	unsigned int left;
};

static bool alg_interrupter_supports(crypto_provider *provider,
				     crypto_algorithm algorithm)
{
	(void)provider;
	(void)algorithm;
	return true;
}

static bool alg_interrupter_accepts(crypto_provider *provider,
				    const crypto_request *request)
{
	struct alg_interrupter *state = provider->private;

	(void)request;
	return task_current() == state->owner && state->left;
}

static int alg_interrupter_submit(crypto_provider *provider,
				  crypto_request *request)
{
	struct alg_interrupter *state = provider->private;

	(void)request;
	state->left--;
	return EINTR;
}

/* One request, sent again when interrupted; returns how often it was sent. */
static int alg_request(const char *type, const char *name, uint8_t *result,
		       size_t *result_length)
{
	uint8_t key[16], data[32];
	socket_iovec iov = { .base = (uintn_t)data, .length = sizeof(data) };
	socket_message message = { .iov = &iov, .iov_count = 1,
		.length = sizeof(data) };
	size_t sent = 0;
	file *fo = NULL;
	int ret, count = 0;

	memset(key, 0x11, sizeof(key));
	memset(data, 0x22, sizeof(data));
	if (alg_socket(&fo, type, name))
		return 0;
	ret = alg_set_key(socket_from_file(fo), key, sizeof(key));
	while (!ret && count < 3) {
		count++;
		ret = socket_sendmsg(socket_from_file(fo), &message, &sent);
		if (ret != EINTR)
			break;
		ret = 0;
	}
	iov.base = (uintn_t)result;
	if (!ret)
		ret = socket_recvmsg(socket_from_file(fo), &message,
				     result_length);
	file_unref(fo);
	return ret ? 0 : count;
}

static void alg_interrupt_test(const char *type, const char *name)
{
	static const crypto_provider_ops ops = {
		.supports = alg_interrupter_supports,
		.accepts = alg_interrupter_accepts,
		.submit = alg_interrupter_submit,
	};
	struct alg_interrupter state = { .owner = task_current(), .left = 1 };
	crypto_provider provider = { .name = "af-alg-interrupt-test",
		.ops = &ops, .priority = UINT_MAX, .private = &state };
	uint8_t whole[32] = {0}, again[32] = {0};
	size_t whole_length = 0, again_length = 0;
	int count;

	check(alg_request(type, name, whole, &whole_length) == 1,
	      "send a request nothing interrupts");
	if (crypto_provider_register(&provider)) {
		check(false, "register the interrupting provider");
		return;
	}
	count = alg_request(type, name, again, &again_length);
	check(!crypto_provider_unregister(&provider),
	      "unregister the interrupting provider");
	check(count == 2 && whole_length == again_length &&
	      !memcmp(whole, again, sizeof(whole)),
	      "a request sent again after EINTR has the result of a whole one");
}

static int alg_cmsg_selftest(void)
{
	alg_control control;
	file *fo = NULL;
	socket_message message = {
		.control = {
			.address = (uintn_t)&control,
			.length = sizeof(control),
		},
		.control_length = sizeof(control),
	};
	uint8_t key[16], block[16] = {0}, output[16];
	uint32_t iv_length = 16;
	socket_iovec block_iov = { .base = (uintn_t)block, .length = sizeof(block) };
	socket_message block_message = { .iov = &block_iov, .iov_count = 1,
		.length = sizeof(block) };
	socket_iovec output_iov = { .base = (uintn_t)output,
		.length = sizeof(output) };
	socket_message output_message = { .iov = &output_iov, .iov_count = 1,
		.length = sizeof(output) };
	size_t sent = 0;
	int ret;

	memset(&control, 0, sizeof(control));
	control.first.cmsg_len = sizeof(control.first) + sizeof(control.first_data);
	control.first.cmsg_level = SOL_ALG;
	control.first.cmsg_type = ALG_SET_IV;
	control.second.cmsg_len = SIZE_MAX;
	control.second.cmsg_level = SOL_ALG;
	control.second.cmsg_type = ALG_SET_OP;
	ret = alg_socket(&fo, "hash", "sha256");
	if (ret)
		return ret;
	log_debug("rejecting oversized ancillary length");
	ret = socket_sendmsg(socket_from_file(fo), &message, &sent);
	check(ret == EINVAL, "reject an ancillary length beyond the control buffer");
	file_unref(fo);
	memset(&control, 0, sizeof(control));
	control.first.cmsg_len = CMSG_LEN(sizeof(uint32_t) + 16);
	control.first.cmsg_level = SOL_ALG;
	control.first.cmsg_type = ALG_SET_IV;
	memcpy(CMSG_DATA(&control.first), &iv_length, sizeof(iv_length));
	memset((uint8_t *)CMSG_DATA(&control.first) + sizeof(iv_length), 0x5a, 16);
	memset(key, 0x11, sizeof(key));
	ret = alg_socket(&fo, "skcipher", "cbc(aes)");
	if (ret)
		return ret;
	ret = alg_set_key(socket_from_file(fo), key, sizeof(key));
	if (ret)
		goto cipher_done;
	log_debug("rejecting an invalid trailing ancillary message");
	ret = socket_sendmsg(socket_from_file(fo), &message, &sent);
	check(ret == EINVAL,
	      "reject a control sequence with an invalid trailing header");
	ret = socket_sendmsg(socket_from_file(fo), &block_message, &sent);
	if (!ret)
		ret = socket_recvmsg(socket_from_file(fo), &output_message, &sent);
	check(ret == EINVAL, "a rejected control sequence does not retain its IV");
cipher_done:
	file_unref(fo);
	alg_interrupt_test("hash", "hmac(sha256)");
	alg_interrupt_test("hash", "cmac(aes)");
	alg_interrupt_test("skcipher", "ecb(aes)");
	log_info("af-alg cmsg self test done: %u passed, %u failed", checks,
		 failures);
	return failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(af_alg_cmsg,"af-alg-cmsg",
	"AF_ALG ancillary length bounds and interrupted requests",alg_cmsg_selftest,
	SELFTEST_ALLOW_ENOTSUP);
