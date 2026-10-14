// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "pci-rrs-test"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/log.h>
#include "../../drivers/pci/pci-internal.h"
#include "pci-selftest.h"

struct retry_fixture {
	pci_host_bridge host;
	pci_domain domain;
	pci_bus bus;
	pci_dev dev;
	uint32_t ids[2];
	unsigned int id_count, id_reads, reads, writes;
	uint16_t flags, capability, control;
	uint8_t function;
	int fail_offset;
	int write_error;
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

static int retry_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
		      unsigned int where, unsigned int size, uint32_t *value)
{
	struct retry_fixture *fixture = host->sysdata;

	fixture->reads++;
	errno = EFAULT;
	if (bus != fixture->bus.number || devfn != fixture->function)
		return EINVAL;
	if ((int)where == fixture->fail_offset)
		return EIO;
	if (where == PCI_VENDOR_ID && size == 4) {
		unsigned int index = fixture->id_reads++;

		index = MIN(index, fixture->id_count - 1U);
		*value = fixture->ids[index];
		return 0;
	}
	if (size != 2)
		return EINVAL;
	if (where == fixture->dev.pcie_cap + PCI_EXP_FLAGS)
		*value = fixture->flags;
	else if (where == fixture->dev.pcie_cap + PCI_EXP_RTCAP)
		*value = fixture->capability;
	else if (where == fixture->dev.pcie_cap + PCI_EXP_RTCTL)
		*value = fixture->control;
	else
		return EINVAL;
	return 0;
}

static int retry_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
		       unsigned int where, unsigned int size, uint32_t value)
{
	struct retry_fixture *fixture = host->sysdata;

	fixture->writes++;
	errno = EFAULT;
	if (bus != fixture->bus.number || devfn != fixture->function || size != 2 ||
	    where != fixture->dev.pcie_cap + PCI_EXP_RTCTL)
		return EINVAL;
	if (fixture->write_error)
		return fixture->write_error;
	fixture->control = (uint16_t)value;
	return 0;
}

static void reset_fixture(struct retry_fixture *fixture)
{
	memzero(fixture, sizeof(*fixture));
	fixture->host.sysdata = fixture;
	fixture->host.ops.read = retry_read;
	fixture->host.ops.write = retry_write;
	fixture->domain.host = &fixture->host;
	fixture->bus.domain = &fixture->domain;
	fixture->bus.number = 7;
	fixture->dev.bus = &fixture->bus;
	fixture->dev.pcie_cap = 0x70;
	fixture->flags = PCI_EXP_TYPE_ROOT_PORT << 4;
	fixture->capability = PCI_EXP_RTCAP_RRS_SV;
	fixture->control = 5;
	fixture->fail_offset = -1;
	fixture->id_count = 1;
	fixture->ids[0] = 1;
}

static void test_visibility(struct retry_fixture *fixture)
{
	const unsigned int offsets[] = { PCI_EXP_FLAGS, PCI_EXP_RTCAP, PCI_EXP_RTCTL };
	int r;

	reset_fixture(fixture);
	errno = ERANGE;
	r = pci_enable_rrs_sv(&fixture->dev);
	check(!r && fixture->writes == 1 && fixture->control == 0x15 && errno == ERANGE,
	      "root visibility uses a word RMW and preserves other controls and errno");
	r = pci_enable_rrs_sv(&fixture->dev);
	check(!r && fixture->writes == 1 && errno == ERANGE,
	      "an already enabled root is not written again");
	reset_fixture(fixture);
	fixture->dev.pcie_cap = 0;
	check(!pci_enable_rrs_sv(&fixture->dev) && !fixture->reads && !fixture->writes,
	      "a conventional PCI device has no root capability accesses");
	reset_fixture(fixture);
	fixture->flags = 0;
	check(!pci_enable_rrs_sv(&fixture->dev) && fixture->reads == 1 && !fixture->writes,
	      "an endpoint does not access root-only registers");
	reset_fixture(fixture);
	fixture->capability = 0;
	check(!pci_enable_rrs_sv(&fixture->dev) && fixture->reads == 2 && !fixture->writes,
	      "an unsupported root is not written");
	for (unsigned int i = 0; i < ARRAY_SIZE(offsets); i++) {
		reset_fixture(fixture);
		fixture->fail_offset = fixture->dev.pcie_cap + offsets[i];
		errno = ERANGE;
		check(pci_enable_rrs_sv(&fixture->dev) == EIO && !fixture->writes &&
		      fixture->control == 5 && errno == ERANGE,
		      "optional capability read errors retain the root and original errno");
	}
	reset_fixture(fixture);
	fixture->write_error = EIO;
	errno = ERANGE;
	check(pci_enable_rrs_sv(&fixture->dev) == EIO && fixture->writes == 1 &&
	      fixture->control == 5 && errno == ERANGE,
	      "a failed optional RMW preserves the original control and errno");
}

static void test_retries(struct retry_fixture *fixture)
{
	const uint32_t absent[] = { 0, UINT32_MAX, 0x0000ffff, 0xffff0000 };
	struct pci_vendor_retry retry;
	uint32_t id;
	int r;

	reset_fixture(fixture);
	id = 0x02201179;
	check(!pci_wait_vendor_id(&fixture->bus, 0, &id, 3, &retry) &&
	      !fixture->reads && !retry.waited_ms && retry.attempts == 1,
	      "a valid initial ID needs no retry or sleep");
	for (unsigned int i = 0; i < ARRAY_SIZE(absent); i++) {
		reset_fixture(fixture);
		id = absent[i];
		check(pci_wait_vendor_id(&fixture->bus, 0, &id, 3, &retry) == ENODEV &&
		      !fixture->reads && !retry.waited_ms,
		      "an empty initial slot never waits for RRS");
	}
	reset_fixture(fixture);
	id = 1;
	check(pci_wait_vendor_id(&fixture->bus, 0, &id, 0, &retry) == ETIMEDOUT &&
	      !fixture->reads && !retry.waited_ms,
	      "a zero retry budget does not sleep or accept the reserved vendor");
	for (unsigned int function = 0; function < 2; function++) {
		reset_fixture(fixture);
		fixture->function = (uint8_t)function;
		fixture->ids[0] = 0xabcd0001;
		fixture->ids[1] = 0x02201179;
		fixture->id_count = 2;
		id = 0xffff0001;
		r = pci_wait_vendor_id(&fixture->bus, fixture->function, &id, 3, &retry);
		check(!r && id == 0x02201179 && fixture->id_reads == 2 &&
		      retry.waited_ms == 3 && retry.attempts == 3,
		      "both functions retry low-word RRS before accepting a real ID");
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(absent); i++) {
		reset_fixture(fixture);
		fixture->ids[0] = absent[i];
		id = 1;
		check(pci_wait_vendor_id(&fixture->bus, 0, &id, 3, &retry) == ENODEV &&
		      fixture->id_reads == 1 && retry.waited_ms == 1,
		      "a retry that becomes an empty slot is not registered");
	}
	reset_fixture(fixture);
	fixture->fail_offset = PCI_VENDOR_ID;
	id = 1;
	check(pci_wait_vendor_id(&fixture->bus, 0, &id, 3, &retry) == EIO &&
	      fixture->reads == 1 && retry.waited_ms == 1,
	      "a retry read error stops immediately");
	reset_fixture(fixture);
	id = 1;
	check(pci_wait_vendor_id(&fixture->bus, 0, &id, 3, &retry) == ETIMEDOUT &&
	      fixture->id_reads == 2 && retry.waited_ms == 3 && retry.attempts == 3,
	      "persistent RRS respects the exact total sleep budget");
	reset_fixture(fixture);
	fixture->ids[0] = 0x02201179;
	id = 1;
	check(!pci_wait_vendor_id(&fixture->bus, 0, &id, UINT_MAX, &retry) &&
	      fixture->id_reads == 1 && retry.waited_ms == 1,
	      "a large caller budget cannot overflow the first retry");
}

int pci_rrs_selftest(void)
{
	struct retry_fixture *fixture = zalloc(sizeof(*fixture));

	passed = 0;
	failed = 0;
	if (!fixture)
		return ENOMEM;
	test_visibility(fixture);
	test_retries(fixture);
	free(fixture);
	log_info("PCI RRS self test done: %u passed, %u failed", passed, failed);
	if (!failed)
		log_info("PCI RRS handling self test passed");
	return failed ? EIO : 0;
}
