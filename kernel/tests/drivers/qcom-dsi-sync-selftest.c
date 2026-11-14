// SPDX-License-Identifier: LGPL-3.0-or-later
/* Native host transfers with distinct coherent mappings and RAM completion. */
#define TAG "qcom-dsi-sync-test"
#include "../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"
#include<kernel/core/of.h>
#include <kernel/soc/dma.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>
#include <stdio.h>

struct sync_fixture {
	qcom_dsi hosts[2];
	device devices[2];
	device_mem resources[2];
	uint32_t registers[2][0x300 / 4];
	uint8_t tree[8192];
	fdt holder;
	bool registered[2];
	task *observer;
	bool stop;
	bool inject_error;
	bool read;
	unsigned int observations;
	uint8_t expected[16];
	size_t packet_size;
};

static struct sync_fixture *retained;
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

static int add_endpoint(fdt tree, int parent, unsigned int port_id, unsigned int phandle,
			unsigned int remote)
{
	char name[24];
	int ports, port, endpoint;

	ports = of_subnode_offset(tree, parent, "ports");
	if (ports < 0)
		ports = fdt_add_subnode(tree, parent, "ports");
	if (ports < 0)
		return EIO;
	if (fdt_setprop_u32(tree, ports, "#address-cells", 1) ||
	    fdt_setprop_u32(tree, ports, "#size-cells", 0))
		return EIO;
	snprintf(name, sizeof(name), "port@%u", port_id);
	port = fdt_add_subnode(tree, ports, name);
	if (port < 0 || fdt_setprop_u32(tree, port, "reg", port_id))
		return EIO;
	endpoint = fdt_add_subnode(tree, port, "endpoint");
	if (endpoint < 0 || fdt_setprop_u32(tree, endpoint, "phandle", phandle) ||
	    fdt_setprop_u32(tree, endpoint, "remote-endpoint", remote))
		return EIO;
	return 0;
}

static int setup_graph(struct sync_fixture *fixture)
{
	fdt tree = fixture->tree;
	qcom_dsi *peer = NULL;
	int node, panel, r;

	fixture->holder = tree;
	if (fdt_create_empty_tree(tree, sizeof(fixture->tree)) ||
	    fdt_add_subnode(tree, 0, "dsi0") < 0 || fdt_add_subnode(tree, 0, "dsi1") < 0 ||
	    fdt_add_subnode(tree, 0, "panel") < 0)
		return EIO;
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &fixture->hosts[i];
		const char *path = i ? "/dsi1" : "/dsi0";

		node = of_path_offset(tree, path);
		if (node < 0 || fdt_setprop(tree, node, "qcom,dual-dsi-mode", NULL, 0) ||
		    fdt_setprop(tree, node, "qcom,sync-dual-dsi", NULL, 0) ||
		    (!i && fdt_setprop(tree, node, "qcom,master-dsi", NULL, 0)))
			return EIO;
		r = add_endpoint(tree, node, 1, 0x10 + i, 0x20 + i);
		if (r)
			return r;
		panel = of_path_offset(tree, "/panel");
		r = add_endpoint(tree, panel, i, 0x20 + i, 0x10 + i);
		if (r)
			return r;
		d->bond_peer = NULL;
	}
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &fixture->hosts[i];

		d->dev->of = (of_node){
		    .fdt = &fixture->holder,
		    .node = of_path_offset(tree, i ? "/dsi1" : "/dsi0"),
		};
		d->bonded = dsi_property_present(&d->dev->of, "qcom,dual-dsi-mode");
		d->bond_master = dsi_property_present(&d->dev->of, "qcom,master-dsi");
		d->sync_dual = dsi_property_present(&d->dev->of, "qcom,sync-dual-dsi");
		r = display_mipi_dsi_host_register(&d->host);
		if (r)
			return r;
		fixture->registered[i] = true;
	}
	fixture->hosts[1].sync_dual = false;
	check(dsi_resolve_bond(&fixture->hosts[0], &peer) == EINVAL && !peer,
	      "reject graph peers that disagree about synchronized command delivery");
	fixture->hosts[1].sync_dual = true;
	r = dsi_resolve_bond(&fixture->hosts[0], &peer);
	check(!r && peer == &fixture->hosts[1] && fixture->hosts[0].bond_master &&
		  !fixture->hosts[1].bond_master &&
		  fixture->hosts[1].bond_peer == &fixture->hosts[0],
	      "resolve native dual/sync properties through reciprocal mainline panel ports");
	return r;
}

static int observe_transfer(void *arg)
{
	struct sync_fixture *fixture = arg;
	qcom_dsi *first = &fixture->hosts[0], *second = &fixture->hosts[1];
	unsigned int count = fixture->read ? 2 : 1;
	int result = 0;

	selftest_wait_while_state(!__atomic_load_n(&fixture->stop, __ATOMIC_ACQUIRE),
		"stop=0 observations=%u expected=%u", fixture->observations, count) {
		if (dsi_read(first, DSI_TRIG_DMA) &&
		    (fixture->read || dsi_read(second, DSI_TRIG_DMA))) {
			if (dsi_read(first, DSI_DMA_BASE) != (uint32_t)first->tx_dma)
				result = EIO;
			if (!fixture->read &&
			    (first->tx_dma == second->tx_dma ||
			     dsi_read(second, DSI_DMA_BASE) != (uint32_t)second->tx_dma ||
			     dsi_read(first, DSI_DMA_LEN) != fixture->packet_size ||
			     dsi_read(second, DSI_DMA_LEN) != fixture->packet_size ||
			     memcmp(first->tx_buffer, fixture->expected, fixture->packet_size) ||
			     memcmp(second->tx_buffer, fixture->expected, fixture->packet_size)))
				result = EIO;
			/* RAM has no W1C/trigger side effects; inject only fresh completions. */
			dsi_write(first, DSI_TRIG_DMA, 0);
			if (fixture->read)
				dsi_write(first, DSI_RDBK_DATA(0),
					  (MIPI_DSI_RX_DCS_SHORT_1 << 24) | (0xa5U << 16));
			else
				dsi_write(second, DSI_TRIG_DMA, 0);
			fixture->observations++;
			if (fixture->inject_error) {
				dsi_write(first, DSI_ACK_ERR_STATUS, 1);
				dsi_write(first, DSI_INTR_CTRL,
					  DSI_IRQ_CMD_DMA_DONE | DSI_IRQ_ERROR);
			} else {
				dsi_write(first, DSI_INTR_CTRL, DSI_IRQ_CMD_DMA_DONE);
			}
			if (!fixture->read)
				dsi_write(second, DSI_INTR_CTRL, DSI_IRQ_CMD_DMA_DONE);
			if (fixture->observations == count)
				return result;
		}
		task_msleep(1);
	}
	return ECANCELED;
}

static int start_observer(struct sync_fixture *fixture, bool read, bool error)
{
	int r;

	fixture->read = read;
	fixture->inject_error = error;
	fixture->observations = 0;
	fixture->stop = false;
	fixture->observer = task_create_kernel_ex("dsi-ram-completion", observe_transfer, fixture,
						  TASK_PRIORITY_DEFAULT, false);
	if (!fixture->observer)
		return ENOMEM;
	r = task_start(fixture->observer);
	if (r) {
		task_free(fixture->observer);
		fixture->observer = NULL;
	}
	return r;
}

static int join_observer(struct sync_fixture *fixture, int *result)
{
	int r;

	__atomic_store_n(&fixture->stop, true, __ATOMIC_RELEASE);
	r = task_join(fixture->observer, result);
	if (!r)
		fixture->observer = NULL;
	return r;
}

static void reset_status(struct sync_fixture *fixture)
{
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &fixture->hosts[i];

		dsi_write(d, DSI_TRIG_DMA, 0);
		dsi_write(d, DSI_INTR_CTRL, 0);
		dsi_write(d, DSI_ACK_ERR_STATUS, 0);
		dsi_write(d, DSI_CTRL, DSI_CTRL_ENABLE);
		dsi_write(d, DSI_CMD_DMA_CTRL, DSI_CMD_DMA_LOW_POWER);
	}
}

static int run_transfers(struct sync_fixture *fixture)
{
	static const uint8_t payload[] = {0xb2, 0x91, 0x7f, 0xaa, 0x55};
	const uint8_t read_command = 0x0a;
	qcom_dsi *first = &fixture->hosts[0], *second = &fixture->hosts[1];
	uint8_t reply = 0;
	bool transfers_good = true;
	int r, observed, joined;

	r = dsi_build_command_packet(fixture->expected, sizeof(fixture->expected), 0,
				     MIPI_DSI_DCS_LONG_WRITE, payload, sizeof(payload), false,
				     &fixture->packet_size);
	if (r)
		return r;
	r = qcom_dsi_host_ops.transfer_flags(&first->host, 0, MIPI_DSI_DCS_LONG_WRITE, payload,
					     sizeof(payload), NULL, 0, MIPI_DSI_MSG_USE_LPM);
	check(r == (int)sizeof(payload) && !first->transfer_sequence &&
		  !second->transfer_sequence && !dsi_read(first, DSI_TRIG_DMA) &&
		  !dsi_read(second, DSI_TRIG_DMA),
	      "the non-trigger host acknowledges the duplicate without starting either DMA");
	for (unsigned int path = 0; path < 3; path++) {
		qcom_dsi *sender = path == 1 ? first : second;

		reset_status(fixture);
		first->downstream = second->downstream = !!path;
		first->bond_master = path != 2;
		second->bond_master = path == 2;
		r = start_observer(fixture, false, false);
		if (r)
			return r;
		r = qcom_dsi_host_ops.transfer_flags(&sender->host, 0, MIPI_DSI_DCS_LONG_WRITE,
						     payload, sizeof(payload), NULL, 0,
						     MIPI_DSI_MSG_USE_LPM);
		joined = join_observer(fixture, &observed);
		if (joined)
			return joined;
		transfers_good &= r == (int)sizeof(payload) && !observed &&
				  fixture->observations == 1;
		if (!path) {
			r = qcom_dsi_host_ops.transfer_flags(&first->host, 0,
							     MIPI_DSI_DCS_LONG_WRITE, payload,
							     sizeof(payload), NULL, 0,
							     MIPI_DSI_MSG_USE_LPM);
			transfers_good &= r == (int)sizeof(payload) &&
					  first->transfer_sequence == 1 &&
					  second->transfer_sequence == 1 &&
					  !dsi_read(first, DSI_TRIG_DMA) &&
					  !dsi_read(second, DSI_TRIG_DMA);
		}
	}
	first->downstream = second->downstream = false;
	first->bond_master = true;
	second->bond_master = false;
	check(transfers_good,
	      "stage native and single-host downstream writes in distinct coherent mappings");
	check(!first->transfer_active && !second->transfer_active && !first->dma_dirty &&
		  !second->dma_dirty && first->transfer_sequence == 3 &&
		  second->transfer_sequence == 3 && dsi_read(first, DSI_CTRL) == DSI_CTRL_ENABLE &&
		  dsi_read(second, DSI_CTRL) == DSI_CTRL_ENABLE &&
		  dsi_read(first, DSI_CMD_DMA_CTRL) == DSI_CMD_DMA_LOW_POWER &&
		  dsi_read(second, DSI_CMD_DMA_CTRL) == DSI_CMD_DMA_LOW_POWER,
	      "retire both commands and restore each controller's previous mode");
	reset_status(fixture);
	dsi_write(second, DSI_LANE_STATUS, 0);
	r = qcom_dsi_host_ops.transfer_flags(&second->host, 0, MIPI_DSI_DCS_LONG_WRITE, payload,
					     sizeof(payload), NULL, 0, 0);
	check(r == -ETIMEDOUT && !dsi_read(first, DSI_TRIG_DMA) &&
		  !dsi_read(second, DSI_TRIG_DMA) && !first->transfer_active &&
		  !second->transfer_active && !first->dma_dirty && !second->dma_dirty &&
		  dsi_read(first, DSI_CTRL) == DSI_CTRL_ENABLE &&
		  dsi_read(first, DSI_CMD_DMA_CTRL) == DSI_CMD_DMA_LOW_POWER,
	      "a second-host prepare failure restores the first host before either trigger");
	dsi_write(second, DSI_LANE_STATUS, 0xf);
	reset_status(fixture);
	r = start_observer(fixture, false, true);
	if (r)
		return r;
	r = qcom_dsi_host_ops.transfer_flags(&second->host, 0, MIPI_DSI_DCS_LONG_WRITE, payload,
					     sizeof(payload), NULL, 0, 0);
	joined = join_observer(fixture, &observed);
	if (joined)
		return joined;
	check(r == -EIO && !observed && fixture->observations == 1 && !first->transfer_active &&
		  !second->transfer_active && !first->dma_dirty && !second->dma_dirty,
	      "an error on one link still drains and retires both submitted commands");
	reset_status(fixture);
	r = start_observer(fixture, true, false);
	if (r)
		return r;
	r = qcom_dsi_host_ops.transfer_flags(&first->host, 0, MIPI_DSI_DCS_READ, &read_command, 1,
					     &reply, 1, MIPI_DSI_MSG_USE_LPM);
	joined = join_observer(fixture, &observed);
	if (joined)
		return joined;
	check(r == 1 && reply == 0xa5 && !observed && fixture->observations == 2 &&
		  !dsi_read(second, DSI_TRIG_DMA) && !first->dma_dirty && !second->dma_dirty,
	      "a synchronized link keeps maximum-return and readback on the addressed host");
	reset_status(fixture);
	memset(first->tx_buffer, 0xa6, DSI_TX_BUFFER_SIZE);
	first->dma_dirty = true;
	dsi_write(first, DSI_STATUS0, DSI_STATUS_CMD_DMA_BUSY);
	r = qcom_dsi_host_ops.transfer_flags(&second->host, 0, MIPI_DSI_DCS_LONG_WRITE, payload,
					     sizeof(payload), NULL, 0, 0);
	check(r == -EBUSY && ((uint8_t *)first->tx_buffer)[0] == 0xa6 &&
		  !dsi_read(first, DSI_TRIG_DMA) && !dsi_read(second, DSI_TRIG_DMA),
	      "a retained DMA prevents synchronized payload reuse before either trigger");
	r = dsi_release_resources(first);
	check(r == ETIMEDOUT && first->powered && first->dma_dirty && first->tx_buffer &&
		  dma_is_coherent_allocation(first->dev, first->tx_dma, DSI_TX_BUFFER_SIZE),
	      "a reset that leaves DMA busy retains its controller and coherent allocation");
	dsi_write(first, DSI_STATUS0, 0);
	r = dsi_release_resources(first);
	check(!r && !first->powered && !first->dma_dirty && !first->tx_buffer,
	      "checked resource retirement succeeds once the retained DMA becomes idle");
	return 0;
}

#ifdef CONFIG_FULL_SELFTEST
extern qcom_dsi_error_snapshot dsi_test_cleared;
extern int dsi_test_check_command_errors(qcom_dsi *d);

/* Nonfatal errors fail no command, yet they and their IRQ are cleared. */
static void phy_error_test(qcom_dsi *d)
{
	uint32_t fifo;
	int r;

	dsi_test_cleared = (qcom_dsi_error_snapshot){0};
	dsi_write(d, DSI_DLN0_PHY_ERR, 0x1000U);
	dsi_write(d, DSI_INTR_CTRL, DSI_IRQ_ERROR);
	r = dsi_test_check_command_errors(d);
	check(!r && dsi_test_cleared.phy == 0x1000U && dsi_test_cleared.intr == DSI_IRQ_ERROR,
	      "a lone DLN0 PHY error is cleared without failing the command");
	dsi_write(d, DSI_DLN0_PHY_ERR, 0);
	dsi_write(d, DSI_INTR_CTRL, 0);
	/* A nonfatal video-path FIFO flag while streaming is cleared too. */
	fifo = dsi_read(d, DSI_FIFO_STATUS);
	d->streaming = true;
	dsi_test_cleared = (qcom_dsi_error_snapshot){0};
	dsi_write(d, DSI_FIFO_STATUS, fifo | 0x80000000U);
	dsi_write(d, DSI_INTR_CTRL, DSI_IRQ_ERROR);
	r = dsi_test_check_command_errors(d);
	check(!r && dsi_test_cleared.fifo == 0x80000000U && dsi_test_cleared.intr == DSI_IRQ_ERROR,
	      "a nonfatal video FIFO flag is cleared without failing the command");
	d->streaming = false;
	dsi_write(d, DSI_FIFO_STATUS, fifo);
	dsi_write(d, DSI_INTR_CTRL, 0);
}
#endif

static int qcom_dsi_sync_selftest(void)
{
	struct sync_fixture *fixture;
	int r = 0, cleanup;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &fixture->hosts[i];

		d->dev = &fixture->devices[i];
		snprintf(d->dev->id, sizeof(d->dev->id), "dsi-sync-test-%u", i);
		d->dev->res = &fixture->resources[i];
		d->dev->res->real = 0x10000000U + i * 0x1000U;
		d->base = (uint8_t *)fixture->registers[i];
		d->length = sizeof(fixture->registers[i]);
		d->host = (display_mipi_dsi_host){
		    .dev = d->dev,
		    .ops = &qcom_dsi_host_ops,
		    .private = d,
		};
		d->bonded = d->sync_dual = d->powered = d->host_registered = true;
		d->bond_master = !i;
		d->bond_peer = &fixture->hosts[!i];
		d->lanes = d->max_data_lanes = 4;
		d->is_6g = true;
		d->hw_version = DSI_6G_VERSION_2_8;
		d->dma_trigger = DSI_TRIG_DMA_SW;
		spinlock_init(&d->irq_lock);
		completion_init(&d->transfer_done, "dsi-sync-test");
		dsi_write(d, DSI_FIFO_STATUS,
			  DSI_FIFO_DLN0_LP_EMPTY | DSI_FIFO_DLN_HS_EMPTY(0) |
			      DSI_FIFO_DLN_HS_EMPTY(1) | DSI_FIFO_DLN_HS_EMPTY(2) |
			      DSI_FIFO_DLN_HS_EMPTY(3));
		dsi_write(d, DSI_LANE_STATUS, 0xf);
		r = dma_set_mask_and_coherent(d->dev, UINT32_MAX);
		if (r)
			goto out;
		d->tx_buffer = dma_alloc_coherent(d->dev, DSI_TX_BUFFER_SIZE, &d->tx_dma);
		if (!d->tx_buffer) {
			r = errno ?: ENOMEM;
			goto out;
		}
	}
	r = setup_graph(fixture);
	if (r)
		goto out;
	reset_status(fixture);
#ifdef CONFIG_FULL_SELFTEST
	phy_error_test(&fixture->hosts[0]);
#endif
	r = run_transfers(fixture);
out:
	if (fixture->observer) {
		int result;

		cleanup = join_observer(fixture, &result);
		if (cleanup) {
			retained = fixture;
			return cleanup;
		}
	}
	for (unsigned int i = 0; i < 2; i++) {
		qcom_dsi *d = &fixture->hosts[i];

		/* RAM has no DMA engine; retire the injected busy state after checking it. */
		if (d->base)
			dsi_write(d, DSI_STATUS0, 0);
		cleanup = dsi_release_resources(d);
		if (cleanup) {
			retained = fixture;
			return cleanup;
		}
	}
	for (unsigned int i = 0; i < 2; i++) {
		if (!fixture->registered[i])
			continue;
		cleanup = display_mipi_dsi_host_unregister(&fixture->hosts[i].host);
		if (cleanup) {
			retained = fixture;
			return cleanup;
		}
		fixture->registered[i] = false;
	}
	free(fixture);
	log_info("Qualcomm DSI sync self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dsi_sync, "qcom-dsi-sync", "Qualcomm synchronized DSI transfers",
			 qcom_dsi_sync_selftest, SELFTEST_DEFAULT);
