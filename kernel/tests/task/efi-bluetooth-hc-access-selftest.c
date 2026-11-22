#define TAG "efi-bluetooth-hc-access-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/bluetooth_hc.h>
#include <kernel/bluetooth/hci_vhci.h>
#include <kernel/core/log.h>
#include <kernel/task/task.h>
#include <kernel/task/task-api.h>
#include <kernel/tests/selftest.h>

struct hc_access_observer {
	unsigned commands;
	bool enabled;
};

static int observe_send(struct hci_dev *controller, const struct sk_buff *packet,
	void *data)
{
	struct hc_access_observer *observed = data;
	(void)controller;
	if (__atomic_load_n(&observed->enabled, __ATOMIC_ACQUIRE) &&
	    hci_skb_pkt_type(packet) == HCI_COMMAND_PKT && packet->len >= 3 &&
	    bt_get_le16(packet->data) == HCI_OP_READ_LOCAL_VERSION)
		__atomic_add_fetch(&observed->commands, 1, __ATOMIC_RELAXED);
	return ENOSYS;
}

static const struct hci_vhci_ops observer = { .send = observe_send };

static int hc_access_selftest(void)
{
	const efi_guid guid = EFI_BLUETOOTH_HC_PROTOCOL_GUID;
	const uint8_t command[] = {
		HCI_OP_READ_LOCAL_VERSION & 0xff, HCI_OP_READ_LOCAL_VERSION >> 8, 0,
	};
	struct hc_access_observer observed = {0};
	struct hci_dev *controller = hci_vhci_create(&observer, &observed);
	task *caller = task_current();
	efi_domain *domain = NULL;
	uintn_t handle = 0, interface = 0, page = 0, size = sizeof(command);
	int result = EIO;

	if (!controller || !caller || hci_set_powered(controller, true)) {
		log_error("FAIL: Bluetooth access test cannot prepare controller");
		goto out;
	}
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain) ||
	    efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &interface) != EFI_SUCCESS ||
	    !interface || efi_domain_allocate_owned(domain, efi_bs_data, 1,
						VM_READ | VM_WRITE, &page) != EFI_SUCCESS ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    mm_copy_to_user(domain->mm, page + 16, command, sizeof(command))) {
		log_error("FAIL: Bluetooth access test cannot prepare EFI protocol");
		goto out;
	}
	uint64_t arguments[] = { interface, page, page + 16, HCI_INIT_TIMEOUT };
	uid_t saved_euid = caller->euid;
	gid_t saved_egid = caller->egid;
	uint32_t saved_ngroups = caller->ngroups;
	uint64_t saved_capabilities = caller->cap_effective;
	__atomic_store_n(&observed.enabled, true, __ATOMIC_RELEASE);
	caller->euid = 65534;
	caller->egid = 65534;
	caller->ngroups = 0;
	caller->cap_effective = 0;
	efi_status status = efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, arguments);
	caller->euid = saved_euid;
	caller->egid = saved_egid;
	caller->ngroups = saved_ngroups;
	caller->cap_effective = saved_capabilities;
	if (status != EFI_ACCESS_DENIED || __atomic_load_n(&observed.commands, __ATOMIC_RELAXED)) {
		log_error("FAIL: EFI Bluetooth HC permits an unauthorized command");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, arguments) != EFI_SUCCESS ||
	    !__atomic_load_n(&observed.commands, __ATOMIC_RELAXED)) {
		log_error("FAIL: EFI Bluetooth HC denies the authorized controller command");
		goto out;
	}
	size = 32;
	uint64_t event_arguments[] = { interface, page, page + 128, 1000 };
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)))
		goto out;
	caller->euid = 65534;
	caller->egid = 65534;
	caller->ngroups = 0;
	caller->cap_effective = 0;
	status = efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, event_arguments);
	caller->euid = saved_euid;
	caller->egid = saved_egid;
	caller->ngroups = saved_ngroups;
	caller->cap_effective = saved_capabilities;
	if (status != EFI_ACCESS_DENIED ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, event_arguments) != EFI_SUCCESS) {
		log_error("FAIL: EFI Bluetooth HC does not protect event delivery");
		goto out;
	}
	log_info("EFI Bluetooth HC access self test done: 3 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	if (controller && hci_vhci_destroy(controller) && !result)
		result = EIO;
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_bluetooth_hc_access, "efi-bluetooth-hc-access",
			 "EFI Bluetooth HC access", hc_access_selftest, SELFTEST_EXPLICIT);
