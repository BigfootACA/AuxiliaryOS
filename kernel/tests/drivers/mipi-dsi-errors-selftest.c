// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "mipi-dsi-errors-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include <kernel/tests/selftest.h>

extern const display_mipi_dsi_host_ops dw_host_ops;
extern const display_mipi_dsi_host_ops dsi2_host_ops;

struct error_fixture {
	device devices[2];
	display_mipi_dsi_host host;
	display_mipi_dsi_device clients[2];
	qcom_dsi native;
	int reply;
};

static struct error_fixture *retained;
static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int transfer(display_mipi_dsi_host *host, uint8_t channel, uint8_t type, const void *tx,
		    size_t tx_len, void *rx, size_t rx_len)
{
	struct error_fixture *fixture = host->private;

	(void)channel;
	(void)type;
	(void)tx;
	(void)tx_len;
	(void)rx;
	(void)rx_len;
	return fixture->reply;
}

static const display_mipi_dsi_host_ops ops = {.transfer = transfer};

static int mipi_dsi_errors_selftest(void)
{
	struct error_fixture *fixture;
	uint8_t bytes[128] = {0};
	int r = 0;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	fixture->devices[0] = (device) {.id = "mipi-error-boundary"};
	fixture->devices[1] = (device) {.id = "mipi-native-error"};
	fixture->host = (display_mipi_dsi_host){
	    .dev = &fixture->devices[0],
	    .ops = &ops,
	    .private = fixture,
	};
	fixture->native.dev = &fixture->devices[1];
	fixture->native.max_data_lanes = 4;
	fixture->native.host = (display_mipi_dsi_host){
	    .dev = &fixture->devices[1],
	    .ops = &qcom_dsi_host_ops,
	    .private = &fixture->native,
	};
	for (unsigned int i = 0; i < 2; i++) {
		display_mipi_dsi_host *host = i ? &fixture->native.host : &fixture->host;

		r = display_mipi_dsi_host_register(host);
		if (r)
			goto out;
		r = display_mipi_dsi_device_init(&fixture->clients[i], &fixture->devices[i], host,
						 0, 4, MIPI_DSI_FMT_RGB888, 0);
		if (!r)
			r = display_mipi_dsi_attach(&fixture->clients[i]);
		if (r)
			goto out;
	}
	fixture->reply = 5;
	check(!display_mipi_dsi_dcs_write_buffer(&fixture->clients[0], bytes, 5),
	      "an exact byte count completes a DCS write");
	fixture->reply = -EIO;
	check(display_mipi_dsi_dcs_write_buffer(&fixture->clients[0], bytes, EIO) == EIO,
	      "EIO cannot masquerade as a successful five-byte write");
	check(display_mipi_dsi_generic_write(&fixture->clients[0], bytes, EIO) == EIO,
	      "generic write wrappers return native positive errno");
	fixture->reply = -ETIMEDOUT;
	check(display_mipi_dsi_dcs_write_buffer(&fixture->clients[0], bytes, ETIMEDOUT) ==
		  ETIMEDOUT,
	      "timeout cannot masquerade as a matching long byte count");
	fixture->reply = 4;
	check(display_mipi_dsi_dcs_write_buffer(&fixture->clients[0], bytes, 5) == EIO &&
		  display_mipi_dsi_generic_write(&fixture->clients[0], bytes, 5) == EIO,
	      "short writes fail with status rather than returning a partial count as errno");
	fixture->reply = 128;
	check(!display_mipi_dsi_picture_parameter_set(&fixture->clients[0], bytes),
	      "an exact PPS transfer succeeds");
	fixture->reply = -EIO;
	check(display_mipi_dsi_picture_parameter_set(&fixture->clients[0], bytes) == EIO,
	      "PPS errors cross the count/status boundary once");
	check(display_mipi_dsi_transfer(NULL, 0, bytes, 0, NULL, 0) == -EINVAL,
	      "the byte-count entry point uses negative validation errors");
	check(display_mipi_dsi_transfer(&fixture->clients[0], 0, bytes, (size_t)INT_MAX + 1, NULL,
					0) == -EOVERFLOW,
	      "reject counts that cannot fit the transfer return type");
	check(display_mipi_dsi_dcs_write_buffer(&fixture->clients[1], bytes, EINVAL) == EINVAL,
	      "the real unpowered Qualcomm host cannot acknowledge a twenty-two-byte command");
	check(dw_host_ops.transfer(NULL, 0, 0, bytes, EINVAL, NULL, 0) == -EINVAL &&
		  dsi2_host_ops.transfer(NULL, 0, 0, bytes, EINVAL, NULL, 0) == -EINVAL,
	      "both native DesignWare adapters use the same signed count boundary");
out:
	for (unsigned int i = 0; i < 2; i++) {
		display_mipi_dsi_host *host = i ? &fixture->native.host : &fixture->host;

		if (fixture->clients[i].attached)
			display_mipi_dsi_detach(&fixture->clients[i]);
		if (host->registered) {
			int cleanup = display_mipi_dsi_host_unregister(host);

			if (cleanup) {
				retained = fixture;
				return cleanup;
			}
		}
	}
	free(fixture);
	log_info("MIPI DSI error self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(mipi_dsi_errors, "mipi-dsi-errors", "MIPI DSI transfer error boundaries",
			 mipi_dsi_errors_selftest, SELFTEST_DEFAULT);
