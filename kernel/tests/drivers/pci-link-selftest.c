// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "pci-link-test"
#include <errno.h>
#include <stdlib.h>
#include <kernel/core/log.h>
#include <kernel/time/timer.h>
#include "../../drivers/pci/pci-internal.h"
#include "pci-selftest.h"

struct link_fixture {
	pci_host_bridge host;
	pci_domain domain;
	pci_bus bus;
	pci_bus child;
	pci_dev dev;
	unsigned int reads, status_reads;
	unsigned int active_after;
	uint32_t capability;
	uint16_t flags;
	uint32_t next_id;
	unsigned int id_reads;
	int fail_offset;
};

static unsigned int passed, failed;

static void check(bool success, const char *description)
{
	if (success)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int link_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
		     unsigned int where, unsigned int size, uint32_t *value)
{
	struct link_fixture *fixture = host->sysdata;

	fixture->reads++;
	if (devfn || (int)where == fixture->fail_offset)
		return EIO;
	if (bus == 1 && where == PCI_VENDOR_ID && size == 4) {
		fixture->id_reads++;
		*value = fixture->next_id;
		return 0;
	}
	if (bus)
		return EIO;
	if (where == fixture->dev.pcie_cap + PCI_EXP_FLAGS && size == 2)
		*value = fixture->flags;
	else if (where == fixture->dev.pcie_cap + PCI_EXP_LNKCAP && size == 4)
		*value = fixture->capability;
	else if (where == fixture->dev.pcie_cap + PCI_EXP_LNKSTA && size == 2) {
		fixture->status_reads++;
		*value = fixture->status_reads > fixture->active_after ?
			PCI_EXP_LNKSTA_DLLLA : 0;
	} else {
		return EINVAL;
	}
	return 0;
}

static void reset_fixture(struct link_fixture *fixture)
{
	*fixture = (struct link_fixture) { 0 };
	fixture->host.sysdata = fixture;
	fixture->host.ops.read = link_read;
	fixture->domain.host = &fixture->host;
	fixture->bus.domain = &fixture->domain;
	fixture->child.domain = &fixture->domain;
	fixture->child.number = 1;
	fixture->child.self = &fixture->dev;
	fixture->dev.bus = &fixture->bus;
	fixture->dev.pcie_cap = 0x80;
	fixture->flags = PCI_EXP_TYPE_DOWNSTREAM << 4;
	fixture->capability = PCI_EXP_LNKCAP_DLLLARC | 3;
	fixture->fail_offset = -1;
	fixture->next_id = 0x02201179;
}

static void test_reset_vendor(struct link_fixture *fixture)
{
	struct pci_vendor_retry retry;
	uint32_t id;
	int r;

	reset_fixture(fixture);
	id = UINT32_MAX;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      !fixture->reads && !retry.waited_ms,
	      "a scan without a preceding reset has no ready retry");
	fixture->host.scan_after_reset = true;
	id = 0x02201179;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      !fixture->reads && !retry.waited_ms,
	      "a responding endpoint has no ready retry");
	id = 0xabcd0001;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      !fixture->reads && !retry.waited_ms,
	      "RRS belongs to the independent vendor retry budget");
	id = UINT32_MAX;
	check(!pci_wait_reset_vendor(&fixture->child, 1, &id, &retry) && !fixture->reads,
	      "later functions do not start a new ready window");
	check(!pci_wait_reset_vendor(&fixture->child, 8, &id, &retry) && !fixture->reads,
	      "ordinary slots do not start a new ready window");
	check(!pci_wait_reset_vendor(&fixture->bus, 0, &id, &retry) && !fixture->reads,
	      "the root bus has no parent link to wait for");
	r = pci_wait_reset_vendor(&fixture->child, 0, &id, &retry);
	check(!r && id == fixture->next_id && fixture->id_reads == 1 &&
	      retry.attempts == 2 && retry.waited_ms == 1,
	      "an empty first probe can become a real endpoint on an active link");
	reset_fixture(fixture);
	fixture->host.scan_after_reset = true;
	fixture->next_id = 0xffff0001;
	id = 0;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      id == 0xffff0001 && retry.attempts == 2 && retry.waited_ms == 1,
	      "a zero response may transition to RRS without nesting its budget");
	reset_fixture(fixture);
	fixture->host.scan_after_reset = true;
	fixture->active_after = 1;
	id = UINT32_MAX;
	check(pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) == ENODEV &&
	      !fixture->id_reads && !retry.waited_ms,
	      "an inactive reporting link does not retry empty configuration");
	reset_fixture(fixture);
	fixture->host.scan_after_reset = true;
	fixture->capability = 3;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      !fixture->status_reads && !fixture->id_reads,
	      "the conservative link delay is not followed by another ready window");
	reset_fixture(fixture);
	fixture->host.scan_after_reset = true;
	fixture->flags = 5 << 4;
	check(!pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) &&
	      fixture->reads == 1 && !fixture->id_reads,
	      "a switch upstream port does not own a downstream ready window");
	reset_fixture(fixture);
	fixture->host.scan_after_reset = true;
	fixture->fail_offset = PCI_VENDOR_ID;
	check(pci_wait_reset_vendor(&fixture->child, 0, &id, &retry) == EIO &&
	      retry.attempts == 2 && retry.waited_ms == 1,
	      "a failed ready read stops immediately");
}

int pci_link_selftest(void)
{
	const unsigned int offsets[] = { PCI_EXP_FLAGS, PCI_EXP_LNKCAP, PCI_EXP_LNKSTA };
	struct link_fixture *fixture = malloc(sizeof(*fixture));
	uint64_t started;

	if (!fixture)
		return ENOMEM;
	passed = failed = 0;
	check(pci_bridge_wait_ready(NULL) == EINVAL, "a null bridge is rejected");
	reset_fixture(fixture);
	fixture->dev.pcie_cap = 0;
	check(!pci_bridge_wait_ready(&fixture->dev) && !fixture->reads,
	      "a conventional bridge has no PCIe accesses");
	for (unsigned int type = 0; type < 16; type++) {
		if (type == PCI_EXP_TYPE_ROOT_PORT || type == PCI_EXP_TYPE_DOWNSTREAM)
			continue;
		reset_fixture(fixture);
		fixture->flags = type << 4;
		check(!pci_bridge_wait_ready(&fixture->dev) && fixture->reads == 1,
		      "only root and downstream ports use secondary link registers");
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++) {
		reset_fixture(fixture);
		fixture->fail_offset = fixture->dev.pcie_cap + offsets[i];
		check(pci_bridge_wait_ready(&fixture->dev) == EIO &&
		      fixture->reads == i + 1,
		      "a configuration failure stops further link accesses");
	}
	reset_fixture(fixture);
	started = timer_read_milliseconds();
	check(!pci_bridge_wait_ready(&fixture->dev) && fixture->status_reads == 1,
	      "an active downstream link is accepted");
	check(timer_read_milliseconds() - started >= 100,
	      "configuration follows the minimum link activation delay");
	reset_fixture(fixture);
	fixture->flags = PCI_EXP_TYPE_ROOT_PORT << 4;
	fixture->active_after = 2;
	check(!pci_bridge_wait_ready(&fixture->dev) && fixture->status_reads == 3,
	      "a root link may become active during bounded polling");
	reset_fixture(fixture);
	fixture->capability = 1;
	started = timer_read_milliseconds();
	check(!pci_bridge_wait_ready(&fixture->dev) && !fixture->status_reads &&
	      fixture->reads == 2,
	      "a port without active reporting does not interpret DLLLA");
	check(timer_read_milliseconds() - started >= 1100,
	      "a port without reporting receives the conservative reset delay");
	test_reset_vendor(fixture);
	free(fixture);
	log_info("PCI link self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}
