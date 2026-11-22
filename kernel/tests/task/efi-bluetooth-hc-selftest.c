/* SPDX-License-Identifier: LGPL-3.0-or-later */

#define TAG "efi-bluetooth-hc-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/bluetooth_hc.h>
#include <kernel/bluetooth/hci_vhci.h>
#include <kernel/tests/selftest.h>

struct controller_observer {
	completion command;
	unsigned status_commands;
	bool enabled;
};

static int observe_send(struct hci_dev *controller, const struct sk_buff *packet,
	void *data)
{
	struct controller_observer *observed = data;
	if (__atomic_load_n(&observed->enabled, __ATOMIC_ACQUIRE) &&
	    hci_skb_pkt_type(packet) == HCI_COMMAND_PKT && packet->len == 3 &&
	    bt_get_le16(packet->data) == 0xfcfd) {
		const uint8_t status[] = { 0x0c, 1, 0xfd, 0xfc };

		__atomic_add_fetch(&observed->status_commands, 1, __ATOMIC_RELAXED);
		return hci_vhci_event(controller, HCI_EV_CMD_STATUS, status, sizeof(status));
	}
	if (__atomic_load_n(&observed->enabled, __ATOMIC_ACQUIRE) &&
		hci_skb_pkt_type(packet) == HCI_COMMAND_PKT && packet->len >= 3 &&
		bt_get_le16(packet->data) == HCI_OP_READ_LOCAL_VERSION)
		complete(&observed->command);
	return ENOSYS;
}

static const struct hci_vhci_ops observer = { .send = observe_send };

static int bluetooth_hc_selftest(void)
{
	const efi_guid guid = EFI_BLUETOOTH_HC_PROTOCOL_GUID;
	struct controller_observer observed = {0};
	completion_init(&observed.command, "efi-bluetooth-command");
	struct hci_dev *controller = hci_vhci_create(&observer, &observed);
	efi_domain *domain = NULL;
	uintn_t interface = 0, page = 0, readonly = 0, large_acl = 0;
	int result;

	if (!controller)
		return ENODEV;
	result = hci_set_powered(controller, true);
	if (result)
		goto out;
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain) {
		result = ENOMEM;
		goto out;
	}
	result = efi_execution_tables_create(domain);
	if (!result && efi_protocol_first(domain, &guid, &interface) != EFI_SUCCESS)
		result = ENOENT;
	if (!result && !interface)
		result = EIO;
	if (!result && efi_domain_allocate_owned(domain, efi_bs_data, 1,
		VM_READ | VM_WRITE, &page) != EFI_SUCCESS)
		result = ENOMEM;
	if (!result) {
		const uint8_t command[] = {
			HCI_OP_READ_LOCAL_VERSION & 0xff, HCI_OP_READ_LOCAL_VERSION >> 8, 0,
		};
		uintn_t size = sizeof(command);
		uint64_t args[] = { interface, page, page + 16, HCI_INIT_TIMEOUT };
		__atomic_store_n(&observed.enabled, true, __ATOMIC_RELEASE);
		if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			mm_copy_to_user(domain->mm, page + 16, command, sizeof(command)) ||
			efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS)
			result = EIO;
		else if (wait_for_completion_timeout(&observed.command, 1000)) {
			log_error("FAIL: EFI Bluetooth command bypasses the observed controller");
			result = EIO;
		}
		if (!result) {
			uint8_t event[16] = {0};
			size = sizeof(event);
			args[2] = page + 128;
			args[3] = 1000;
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
				mm_copy_from_user(domain->mm, &size, page, sizeof(size)) ||
				size < 5 || size > sizeof(event) ||
				mm_copy_from_user(domain->mm, event, page + 128, size) ||
				event[0] != HCI_EV_CMD_COMPLETE ||
				bt_get_le16(event + 3) != HCI_OP_READ_LOCAL_VERSION) {
				log_error("FAIL: EFI Bluetooth command completion event is unavailable");
				result = EIO;
			}
		}
		if (!result) {
			uint8_t oversized[259] = { 0xfd, 0xfc, 0 };
			unsigned previous = __atomic_load_n(&observed.status_commands, __ATOMIC_RELAXED);

			size = sizeof(oversized);
			args[2] = page + 16;
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			    mm_copy_to_user(domain->mm, page + 16, oversized, sizeof(oversized)) ||
			    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) !=
				    EFI_INVALID_PARAMETER ||
			    __atomic_load_n(&observed.status_commands, __ATOMIC_RELAXED) != previous) {
				log_error("FAIL: EFI Bluetooth HC transmits an oversized command");
				result = EIO;
			}
		}
		if (!result) {
			const uint8_t status_command[] = { 0xfd, 0xfc, 0 };
			const uint8_t expected[] = { HCI_EV_CMD_STATUS, 4, 0x0c, 1, 0xfd, 0xfc };
			uint8_t event[sizeof(expected)] = {0};

			size = sizeof(status_command);
			args[2] = page + 16;
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			    mm_copy_to_user(domain->mm, page + 16, status_command, sizeof(status_command)) ||
			    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS) {
				log_error("FAIL: EFI Bluetooth HC loses controller command status");
				result = EIO;
			} else {
				args[2] = page + 128;
				size = 1;
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) !=
					    EFI_BUFFER_TOO_SMALL ||
				    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size < 5) {
					log_error("FAIL: EFI Bluetooth HC loses an event on a short buffer");
					result = EIO;
				}
				size = sizeof(event);
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
				    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) ||
				    size != sizeof(expected) ||
				    mm_copy_from_user(domain->mm, event, page + 128, sizeof(event)) ||
				    memcmp(event, expected, sizeof(event))) {
					log_error("FAIL: EFI Bluetooth HC alters controller command status event");
					result = EIO;
				}
			}
		}
		if (!result) {
			const uint8_t status_command[] = { 0xfd, 0xfc, 0 };
			const uint8_t expected[] = { HCI_EV_CMD_STATUS, 4, 0x0c, 1, 0xfd, 0xfc };
			uint8_t event[sizeof(expected)] = {0};
			unsigned previous = __atomic_load_n(&observed.status_commands, __ATOMIC_RELAXED);

			size = sizeof(status_command);
			args[2] = page + 16;
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			    mm_copy_to_user(domain->mm, page + 16, status_command, sizeof(status_command)))
				result = EIO;
			for (unsigned index = 0; !result && index < 64; index++)
				if (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS)
					result = EIO;
			if (!result && (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) !=
					EFI_OUT_OF_RESOURCES ||
			    __atomic_load_n(&observed.status_commands, __ATOMIC_RELAXED) != previous + 64))
				result = EIO;
			args[2] = page + 128;
			for (unsigned index = 0; !result && index < 64; index++) {
				size = sizeof(event);
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
				    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size != sizeof(event) ||
				    mm_copy_from_user(domain->mm, event, page + 128, sizeof(event)) ||
				    memcmp(event, expected, sizeof(event)))
					result = EIO;
			}
			if (result)
				log_error("FAIL: EFI Bluetooth HC queue limit or retention is incorrect");
		}
		if (!result) {
			const uint8_t first[] = {
				HCI_OP_READ_LOCAL_VERSION & 0xff, HCI_OP_READ_LOCAL_VERSION >> 8, 0,
			};
			const uint8_t second[] = { 0xfd, 0xfc, 0 };
			const uint8_t expected[] = { HCI_EV_CMD_STATUS, 4, 0x0c, 1, 0xfd, 0xfc };
			uint8_t event[32] = {0};

			size = sizeof(first);
			args[2] = page + 16;
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			    mm_copy_to_user(domain->mm, page + 16, first, sizeof(first)) ||
			    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS ||
			    mm_copy_to_user(domain->mm, page + 16, second, sizeof(second)) ||
			    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS) {
				log_error("FAIL: EFI Bluetooth HC cannot send consecutive commands");
				result = EIO;
			} else {
				size = sizeof(event);
				args[2] = page + 128;
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
				    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size < 5 ||
				    size > sizeof(event) ||
				    mm_copy_from_user(domain->mm, event, page + 128, size) ||
				    event[0] != HCI_EV_CMD_COMPLETE ||
				    bt_get_le16(event + 3) != HCI_OP_READ_LOCAL_VERSION) {
					log_error("FAIL: EFI Bluetooth HC loses queued command events");
					result = EIO;
				} else {
					size = sizeof(event);
					if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
					    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
					    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) ||
					    size != sizeof(expected) ||
					    mm_copy_from_user(domain->mm, event, page + 128, size) ||
					    memcmp(event, expected, sizeof(expected))) {
						log_error("FAIL: EFI Bluetooth HC reorders queued command events");
						result = EIO;
					}
				}
			}
		}
		if (!result) {
			const uint8_t command[] = {
				HCI_OP_READ_LOCAL_VERSION & 0xff, HCI_OP_READ_LOCAL_VERSION >> 8, 0,
			};
			uint8_t event[16] = {0};

			size = sizeof(command);
			if (efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
						      &readonly) != EFI_SUCCESS ||
			    mm_copy_to_user(domain->mm, readonly, command, sizeof(command)) ||
			    efi_domain_protect_owned(domain, readonly, 1, efi_bs_data, VM_READ) != EFI_SUCCESS ||
			    mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
				log_error("FAIL: Bluetooth test cannot prepare readonly command");
				result = EIO;
			} else {
				args[2] = readonly;
				if (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS) {
					log_error("FAIL: EFI Bluetooth HC rejects readonly command input");
					result = EIO;
				} else {
					size = sizeof(event);
					args[2] = page + 128;
					if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
					    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
					    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size < 5 ||
					    size > sizeof(event) ||
					    mm_copy_from_user(domain->mm, event, page + 128, size) ||
					    event[0] != HCI_EV_CMD_COMPLETE ||
					    bt_get_le16(event + 3) != HCI_OP_READ_LOCAL_VERSION) {
						log_error("FAIL: EFI Bluetooth HC readonly command response missing");
						result = EIO;
					}
				}
			}
		}
		if (!result) {
			const uint8_t malformed[][4] = {
				{ 0, 0, 0, 0 },
				{ 0, 0, 1, 0 },
			};
			const uintn_t lengths[] = { 3, 4 };
			args[2] = page + 16;
			for (unsigned index = 0; index < ARRAY_SIZE(lengths); index++) {
				size = lengths[index];
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    mm_copy_to_user(domain->mm, page + 16, malformed[index], size) ||
				    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 3, args) !=
					    EFI_INVALID_PARAMETER) {
					log_error("FAIL: EFI Bluetooth HC misclassifies a malformed ACL packet");
					result = EIO;
					break;
				}
			}
		}
		if (!result) {
			uint8_t *packet = zalloc(HCI_MAX_ACL_SIZE + 4U);
			size = HCI_MAX_ACL_SIZE + 4U;
			if (!packet || efi_domain_allocate_owned(domain, efi_bs_data, 2,
					VM_READ | VM_WRITE, &large_acl) != EFI_SUCCESS) {
				log_error("FAIL: Bluetooth test cannot prepare maximum ACL input");
				result = EIO;
			} else {
				bt_put_le16(packet + 2, HCI_MAX_ACL_SIZE);
				args[2] = large_acl;
				if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
				    mm_copy_to_user(domain->mm, large_acl, packet, size)) {
					log_error("FAIL: Bluetooth test cannot copy maximum ACL input");
					result = EIO;
				} else {
					efi_status status = efi_provider_invoke(domain,
						EFI_PROVIDER_BLUETOOTH_HC, 3, args);

					if (status != EFI_DEVICE_ERROR && status != EFI_ACCESS_DENIED) {
						log_error("FAIL: EFI Bluetooth HC rejects maximum ACL frame size");
						result = EIO;
					}
				}
			}
			free(packet);
		}
	}
	if (result)
		log_error("FAIL: virtual controller lacks EFI Bluetooth HC protocol");
	else
		log_info("EFI Bluetooth HC self test done: 12 passed, 0 failed");
out:
	if (domain) {
		if (large_acl)
			(void)efi_domain_free_owned(domain, large_acl, 2);
		if (readonly)
			(void)efi_domain_free_owned(domain, readonly, 1);
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (hci_vhci_destroy(controller) && !result)
		result = EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_bluetooth_hc, "efi-bluetooth-hc", "EFI Bluetooth HC protocol",
			 bluetooth_hc_selftest, SELFTEST_EXPLICIT);
