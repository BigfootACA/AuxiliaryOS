// SPDX-License-Identifier: LGPL-3.0-or-later
/* Checked command writes must survive refused and unacknowledged changes. */
#define TAG "pci-command-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/log.h>
#include <kernel/pci/pci.h>
#include <kernel/tests/selftest.h>

struct command_fixture {
	pci_host_bridge host;
	pci_bus bus;
	pci_dev dev;
	uint64_t ram[512];
	uint16_t command;
	unsigned int reads, writes, read_error_at;
	int write_error;
	bool ignore_write, apply_error;
};

static struct command_fixture command_test;
static unsigned int command_checks, command_failures;

static void command_check(bool condition, const char *message)
{
	command_checks++;
	if (!condition) {
		command_failures++;
		log_error("PCI command self-test: %s", message);
	}
}

static int command_read(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			unsigned int where, unsigned int size, uint32_t *value)
{
	struct command_fixture *test = host->sysdata;

	if (bus || devfn || where != PCI_COMMAND || size != 2)
		return EINVAL;
	test->reads++;
	if (test->reads == test->read_error_at)
		return ETIMEDOUT;
	*value = test->command;
	return 0;
}

static int command_write(pci_host_bridge *host, uint8_t bus, uint8_t devfn,
			 unsigned int where, unsigned int size, uint32_t value)
{
	struct command_fixture *test = host->sysdata;

	if (bus || devfn || where != PCI_COMMAND || size != 2)
		return EINVAL;
	test->writes++;
	if (!test->ignore_write && (!test->write_error || test->apply_error))
		test->command = value;
	return test->write_error;
}

static void command_reset(void)
{
	struct command_fixture *test = &command_test;

	memzero(test, sizeof(*test));
	test->host.sysdata = test;
	test->host.ops.read = command_read;
	test->host.ops.write = command_write;
	test->host.domain.host = &test->host;
	test->bus.domain = &test->host.domain;
	test->dev.bus = &test->bus;
	test->dev.resource[0] = (struct pci_resource) {
		.size = sizeof(test->ram), .flags = PCI_RESOURCE_MEM,
		.virt = test->ram, .assigned = true,
	};
	test->command = 0x0500;
}

static int pci_command_selftest(void)
{
	struct command_fixture *test = &command_test;
	unsigned int reads, writes;
	int r;

	command_checks = command_failures = 0;
	command_reset();
	command_check(pci_set_master_checked(NULL) == EINVAL &&
		      pci_clear_master_checked(NULL) == EINVAL &&
		      pci_disable_device_checked(NULL) == EINVAL &&
		      pci_enable_device(NULL) == EINVAL,
		      "null endpoints cannot issue command accesses");
	r = pci_set_master_checked(&test->dev);
	command_check(!r && test->command == 0x0504 && test->reads == 2 && test->writes == 1,
		      "bus mastering is acknowledged and preserves unrelated command bits");
	reads = test->reads;
	writes = test->writes;
	command_check(!pci_set_master_checked(&test->dev) && test->reads == reads + 1 &&
		      test->writes == writes, "an already enabled bit performs no redundant write");
	command_check(!pci_clear_master_checked(&test->dev) && test->command == 0x0500,
		      "checked master clear preserves unrelated flags");
	test->command |= PCI_COMMAND_IO | PCI_COMMAND_MEMORY | PCI_COMMAND_MASTER;
	command_check(!pci_disable_device_checked(&test->dev) && test->command == 0x0504,
		      "decode shutdown clears both spaces while preserving the separate master bit");
	command_check(!pci_enable_device(&test->dev) && test->command == 0x0506,
		      "a real assigned RAM BAR enables memory without inventing I/O decode");

	command_reset();
	test->read_error_at = 1;
	command_check(pci_set_master_checked(&test->dev) == ETIMEDOUT && !test->writes &&
		      test->command == 0x0500, "initial read refusal leaves hardware untouched");
	command_reset();
	test->write_error = EIO;
	command_check(pci_set_master_checked(&test->dev) == EIO && test->reads == 1 &&
		      test->writes == 1 && test->command == 0x0500,
		      "write failure propagates without a false completion");
	command_reset();
	test->write_error = EIO;
	test->apply_error = true;
	command_check(pci_set_master_checked(&test->dev) == EIO && test->command == 0x0504,
		      "an applied write with failed completion remains observable for cleanup");
	test->write_error = 0;
	command_check(!pci_clear_master_checked(&test->dev) && test->command == 0x0500,
		      "the same endpoint can finish checked cleanup after an uncertain write");
	command_reset();
	test->ignore_write = true;
	command_check(pci_set_master_checked(&test->dev) == EIO && test->command == 0x0500,
		      "acknowledged but ignored master write is rejected by readback");
	command_reset();
	test->read_error_at = 2;
	command_check(pci_set_master_checked(&test->dev) == ETIMEDOUT && test->command == 0x0504,
		      "readback refusal reports an error after the hardware change");
	test->read_error_at = 0;
	command_check(!pci_clear_master_checked(&test->dev) && test->command == 0x0500,
		      "readback failure retains an endpoint usable for master-clear retry");

	command_reset();
	test->dev.resource[0].assigned = false;
	command_check(pci_enable_device(&test->dev) == ENOSPC && !test->reads && !test->writes,
		      "unassigned resources block decode before hardware access");
	command_reset();
	test->dev.resource[0].virt = NULL;
	command_check(pci_enable_device(&test->dev) == ENOMEM && !test->reads && !test->writes,
		      "an unmapped BAR blocks decode before hardware access");
	command_reset();
	test->ignore_write = true;
	command_check(pci_enable_device(&test->dev) == EIO && test->command == 0x0500,
		      "resource enable also verifies the actual decode bits");
	command_reset();
	test->command = 0x0507;
	test->ignore_write = true;
	command_check(pci_disable_device_checked(&test->dev) == EIO && test->command == 0x0507,
		      "ignored decode shutdown cannot masquerade as quiescence");
	test->ignore_write = false;
	command_check(!pci_disable_device_checked(&test->dev) && test->command == 0x0504,
		      "decode shutdown succeeds when retried on the retained endpoint");
	command_reset();
	test->dev.removed = true;
	command_check(pci_set_master_checked(&test->dev) == ENODEV &&
		      pci_clear_master_checked(&test->dev) == ENODEV &&
		      pci_disable_device_checked(&test->dev) == ENODEV &&
		      pci_enable_device(&test->dev) == ENODEV && !test->reads && !test->writes,
		      "retired endpoints cannot access a freed configuration owner");
	command_reset();
	pci_set_master(&test->dev);
	pci_clear_master(&test->dev);
	pci_disable_device(&test->dev);
	command_check(test->command == 0x0500,
		      "legacy void entry points preserve their successful behavior");
	log_info("PCI command RAM self test done: %u checks, %u failures",
		 command_checks, command_failures);
	return command_failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(pci_command, "pci-command", "Checked PCI command RAM self test",
			 pci_command_selftest, SELFTEST_DEFAULT);
