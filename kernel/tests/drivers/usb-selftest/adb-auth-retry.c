// SPDX-License-Identifier: LGPL-3.0-or-later
#include <string.h>
#include <kernel/core/initdata.h>
#include <kernel/task/task-api.h>
#include <mbedtls/bignum.h>
#include "../../../drivers/usb/gadget/adb/adb.h"
#include "usb-selftest-private.h"

/* Public test data, used only to construct disposable signing fixtures. */
static const char *const adb_test_primes[] = {
	"CE13A74CB3B92D40EB295C186AF4D15734788D5C544C89AE214A0FA08D8DDB4B"
	"20088CD50A09B99B76557E2EF1F07C6819FD9A55B19FA0659EC0A7A405DDCB01"
	"68EC910104F9A7F848C528FC7AA6435CE90759465834E924D6878C67B89B7C3F"
	"B39980FB909852C7DD65CCBE115A616865BEA0DD054E44204C4B34439BD13D25",
	"B751A5BC3413C188C1271AE4D2AB846FE341C77D5186729822B5EC7BF68A64CF"
	"4BD7C89D72A94290AD28E48CCAFB53E741766ED6B793AB60E036AAA733BA134A"
	"673ADB46EF047789941CB89C7E57687DAAE0AEB9C80760931E3ADC5A3373E99B"
	"4C5D44759C7510228EA47BAC14C88D89F116CF2B97940D3A7FA7DD9A87A7CC8D",
	"F4006CE9B407F715E9656F6820B6747B98E38527E2EACBD900C5F8FF2777B51D"
	"87499656BD0D9B1A026D05676587F9860CAD86F1D77EE2CE68B484B2CF8E4E5B"
	"EF8BE7C6D9F3475310FDCA717877D6EDBBB33894213308B8EF0185A6D2264CE2"
	"941EBB05FEBA0285F167BA992DC3FD889988F6D815CC9905E1C7C20F2F2BFA63",
};

struct adb_retry_ep {
	usb_ep ep;
	usb_request *pending;
};

struct adb_retry_test {
	usb_gadget gadget;
	usb_function function;
	struct adb_retry_ep out, in;
};

static int adb_retry_sign(unsigned int key, const uint8_t *token,
			  uint8_t *signature, char *public_key)
{
	static const char alphabet[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	static const uint8_t sha1_prefix[] = {
		0, 0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b,
		0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14,
	};
	mbedtls_mpi p, q, n, e, d, x;
	mbedtls_mpi *const all[] = { &p, &q, &n, &e, &d, &x };
	uint8_t encoded[ADB_RSA_KEY_SIZE] = { 0 };
	uint8_t padded[ADB_RSA_SIGNATURE_SIZE];
	int r;

	for (size_t i = 0; i < ARRAY_SIZE(all); i++)
		mbedtls_mpi_init(all[i]);
	r = mbedtls_mpi_read_string(&p, 16, adb_test_primes[key]);
	if (!r)
		r = mbedtls_mpi_read_string(&q, 16, adb_test_primes[
			(key + 1) % ARRAY_SIZE(adb_test_primes)]);
	if (!r)
		r = mbedtls_mpi_mul_mpi(&n, &p, &q);
	if (!r)
		r = mbedtls_mpi_lset(&e, 65537);
	if (!r && public_key) {
		uint32_t low, inv = 1;

		encoded[0] = 64;
		r = mbedtls_mpi_write_binary_le(&n, encoded + 8, ADB_RSA_SIGNATURE_SIZE);
		low = usb_get_le32(encoded + 8);
		for (unsigned int i = 0; i < 5; i++)
			inv *= 2U - low * inv;
		inv = usb_cpu_to_le32(0U - inv);
		memcpy(encoded + 4, &inv, sizeof(inv));
		if (!r)
			r = mbedtls_mpi_lset(&x, 1);
		if (!r)
			r = mbedtls_mpi_shift_l(&x, 4096);
		if (!r)
			r = mbedtls_mpi_mod_mpi(&x, &x, &n);
		if (!r)
			r = mbedtls_mpi_write_binary_le(&x, encoded + 264, ADB_RSA_SIGNATURE_SIZE);
		if (!r)
			r = mbedtls_mpi_write_binary_le(&e, encoded + 520, 4);
		if (!r) {
			uint32_t bits = 0;
			unsigned int count = 0;

			for (size_t i = 0; i < sizeof(encoded); i++) {
				bits = (bits << 8) | encoded[i];
				count += 8;
				while (count >= 6) {
					count -= 6;
					*public_key++ = alphabet[(bits >> count) & 63U];
				}
			}
			*public_key++ = alphabet[(bits << (6 - count)) & 63U];
			*public_key++ = '=';
			*public_key = 0;
		}
	}
	if (!r && signature) {
		size_t prefix = sizeof(padded) - ADB_AUTH_TOKEN_SIZE - sizeof(sha1_prefix);

		memset(padded, 0xff, prefix);
		padded[0] = 0;
		padded[1] = 1;
		memcpy(padded + prefix, sha1_prefix, sizeof(sha1_prefix));
		memcpy(padded + prefix + sizeof(sha1_prefix), token, ADB_AUTH_TOKEN_SIZE);
		r = mbedtls_mpi_sub_int(&p, &p, 1);
		if (!r)
			r = mbedtls_mpi_sub_int(&q, &q, 1);
		if (!r)
			r = mbedtls_mpi_mul_mpi(&p, &p, &q);
		if (!r)
			r = mbedtls_mpi_inv_mod(&d, &e, &p);
		if (!r)
			r = mbedtls_mpi_read_binary(&x, padded, sizeof(padded));
		if (!r)
			r = mbedtls_mpi_exp_mod(&x, &x, &d, &n, NULL);
		if (!r)
			r = mbedtls_mpi_write_binary(&x, signature, ADB_RSA_SIGNATURE_SIZE);
	}
	for (size_t i = 0; i < ARRAY_SIZE(all); i++)
		mbedtls_mpi_free(all[i]);
	return r;
}

static int adb_retry_enable(usb_ep *ep, const usb_endpoint_descriptor *desc,
			    const usb_ss_endpoint_comp_descriptor *comp)
{
	(void)ep;
	(void)desc;
	(void)comp;
	return 0;
}

static int adb_retry_disable(usb_ep *ep)
{
	struct adb_retry_ep *endpoint = container_of(ep, struct adb_retry_ep, ep);
	usb_request *request = __atomic_exchange_n(&endpoint->pending, NULL, __ATOMIC_ACQ_REL);

	if (request)
		usb_gadget_giveback_request(ep, request, ESHUTDOWN, 0);
	return 0;
}

static int adb_retry_queue(usb_ep *ep, usb_request *request)
{
	struct adb_retry_ep *endpoint = container_of(ep, struct adb_retry_ep, ep);
	usb_request *empty = NULL;

	return __atomic_compare_exchange_n(&endpoint->pending, &empty, request,
					   false, __ATOMIC_RELEASE, __ATOMIC_RELAXED) ?
	       0 : EBUSY;
}

static const usb_ep_ops adb_retry_ops = {
	.enable = adb_retry_enable,
	.disable = adb_retry_disable,
	.queue = adb_retry_queue,
};

static usb_request *adb_retry_wait(struct adb_retry_ep *endpoint)
{
	for (unsigned int i = 0; i < 1000; i++) {
		usb_request *request = __atomic_load_n(&endpoint->pending, __ATOMIC_ACQUIRE);

		if (request)
			return request;
		task_msleep(1);
	}
	return NULL;
}

static bool adb_retry_transfer(struct adb_retry_ep *endpoint, void *data, size_t length)
{
	if (!adb_retry_wait(endpoint))
		return false;
	usb_request *request = __atomic_exchange_n(&endpoint->pending, NULL, __ATOMIC_ACQ_REL);
	bool in = endpoint->ep.address & USB_DIR_IN;
	bool ok = in ? length == request->length : length <= request->length;

	if (ok && in)
		memcpy(data, request->buf, length);
	else if (ok)
		memcpy(request->buf, data, length);
	usb_gadget_giveback_request(&endpoint->ep, request, ok ? 0 : EIO, ok ? length : 0);
	return ok;
}

static bool adb_retry_send(struct adb_retry_test *test, uint32_t command,
			   uint32_t arg0, uint32_t arg1, void *data, size_t length)
{
	adb_message msg = {
		.command = usb_cpu_to_le32(command),
		.arg0 = usb_cpu_to_le32(arg0),
		.arg1 = usb_cpu_to_le32(arg1),
		.data_length = usb_cpu_to_le32(length),
		.magic = usb_cpu_to_le32(command ^ UINT32_MAX),
	};

	return adb_retry_transfer(&test->out, &msg, sizeof(msg)) &&
	       (!length || adb_retry_transfer(&test->out, data, length));
}

static bool adb_retry_receive(struct adb_retry_test *test, uint32_t command,
			      void *data, size_t capacity)
{
	adb_message msg;
	size_t length;

	if (!adb_retry_transfer(&test->in, &msg, sizeof(msg)) ||
	    usb_get_le32(&msg.command) != command ||
	    usb_get_le32(&msg.magic) != (command ^ UINT32_MAX))
		return false;
	length = usb_get_le32(&msg.data_length);
	if (command == ADB_COMMAND_AUTH &&
	    (usb_get_le32(&msg.arg0) != ADB_AUTH_TOKEN || usb_get_le32(&msg.arg1) ||
	     length != ADB_AUTH_TOKEN_SIZE))
		return false;
	return length && length <= capacity && adb_retry_transfer(&test->in, data, length);
}

static void adb_retry_exchange(struct adb_retry_test *test, bool trusted)
{
	adb_state *state = test->function.private;
	uint8_t token[ADB_AUTH_TOKEN_SIZE], next[ADB_AUTH_TOKEN_SIZE];
	uint8_t signature[ADB_RSA_SIGNATURE_SIZE];
	char key[701], banner[512];
	bool fresh = true;
	bool ok = adb_retry_send(test, ADB_COMMAND_CNXN, ADB_PROTOCOL_VERSION,
				 ADB_MAX_PAYLOAD, NULL, 0) &&
		  adb_retry_receive(test, ADB_COMMAND_AUTH, token, sizeof(token));

	check(ok, "receive the initial AUTH token over bulk IN");
	if (!ok)
		return;
	for (unsigned int i = 0; i < (trusted ? 1U : ARRAY_SIZE(adb_test_primes)); i++) {
		ok = !adb_retry_sign(i, token, signature, NULL) &&
		     adb_retry_send(test, ADB_COMMAND_AUTH, ADB_AUTH_SIGNATURE, 0,
				    signature, sizeof(signature)) &&
		     adb_retry_receive(test, ADB_COMMAND_AUTH, next, sizeof(next));
		check(ok, "send a new AUTH challenge after an untrusted signature");
		if (!ok)
			return;
		fresh &= memcmp(token, next, sizeof(token)) != 0;
		memcpy(token, next, sizeof(token));
	}
	check(fresh, "use a fresh AUTH token for every rejected signature");
	if (trusted) {
		check(!adb_retry_sign(1, token, signature, NULL) &&
		      adb_retry_send(test, ADB_COMMAND_AUTH, ADB_AUTH_SIGNATURE, 0,
				     signature, sizeof(signature)) &&
		      adb_retry_receive(test, ADB_COMMAND_CNXN, banner, sizeof(banner)),
		      "authorize the second host key over the USB gadget");
		return;
	}
	ok = !adb_retry_sign(0, NULL, NULL, key) &&
	     adb_retry_send(test, ADB_COMMAND_AUTH, ADB_AUTH_RSAPUBLICKEY, 0,
			    key, sizeof(key)) &&
	     adb_retry_wait(&test->out) && state->auth_id && !state->connected;
	check(ok, "offer the first signing key for confirmation after three rejections");
	if (ok)
		check(!adb_test_authorize(state, state->auth_id, true) &&
		      adb_retry_receive(test, ADB_COMMAND_CNXN, banner, sizeof(banner)),
		      "authorize the offered key through the portal");
}

void test_usb_adb_auth_retry(void)
{
	struct adb_retry_test test = {
		.gadget = { .speed = USB_SPEED_HIGH },
		.out.ep = { .ops = &adb_retry_ops, .address = 1,
			    .caps = { .type_bulk = true, .dir_out = true } },
		.in.ep = { .ops = &adb_retry_ops, .address = USB_DIR_IN | 1,
			   .caps = { .type_bulk = true, .dir_in = true } },
	};
	const usb_function_driver *driver = NULL;
	file *tmp = NULL, *root = NULL, *etc = NULL, *adb = NULL, *keys = NULL;
	char key[701];
	size_t written = 0;
	int r;

	FOREACH_INITDATA(INITDATA_USB_FUNCTION, item) {
		const usb_function_driver *candidate = item.data->value;

		if (!strcmp(candidate->name, "adb"))
			driver = candidate;
	}
	check(driver, "find the registered ADB gadget function");
	if (!driver)
		return;
	test.function = (usb_function){
		.gadget = &test.gadget, .driver = driver, .endpoint_count = 2,
		.endpoints = { &test.out.ep, &test.in.ep },
	};
	r = file_open(NULL, &tmp, "/tmp", FILE_READ | FILE_DIR);
	if (!r)
		r = file_mkdir(tmp, &root, "adb-auth-retry-test", 0700);
	file_unref(tmp);
	if (!r)
		r = file_mkdir(root, &etc, "etc", 0700);
	if (!r)
		r = file_mkdir(etc, &adb, "adb", 0700);
	check(!r, "create a private root for ADB test trust");
	if (r)
		goto done;
	r = driver->bind(&test.function);
	check(!r, "bind the ADB gadget to the test endpoints");
	if (r)
		goto done;
	adb_state *state = test.function.private;

	state->no_auth = false;
	for (unsigned int i = 0; i < 2; i++) {
		r = driver->set_configuration(&test.function, 1);
		if (!r)
			r = task_set_root(state->daemon, root);
		check(!r, "configure the ADB test endpoints and isolate the key store");
		if (r)
			break;
		adb_retry_exchange(&test, i != 0);
		(void)driver->set_configuration(&test.function, 0);
		if (i)
			break;
		r = adb_retry_sign(1, NULL, NULL, key);
		if (!r)
			r = file_create(adb, &keys, "adb_keys", FILE_WRITE | FILE_EXCL, 0600);
		if (!r)
			r = file_write(keys, key, sizeof(key) - 1, &written);
		check(!r && written == sizeof(key) - 1,
		      "install the second test key in the allowlist");
		if (r || written != sizeof(key) - 1)
			break;
	}
	driver->unbind(&test.function);
done:
	file *const paths[] = { keys, adb, etc, root };

	for (size_t i = 0; i < ARRAY_SIZE(paths); i++)
		if (paths[i]) {
			(void)file_remove(paths[i]);
			file_unref(paths[i]);
		}
}
