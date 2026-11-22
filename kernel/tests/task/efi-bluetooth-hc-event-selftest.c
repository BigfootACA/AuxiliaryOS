#define TAG "efi-bluetooth-hc-event-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/bluetooth_hc.h>
#include <kernel/bluetooth/hci_vhci.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/timer.h>

struct event_wait_call {
	efi_domain *domain;
	uint64_t args[4];
	efi_status status;
};

enum event_wait_action { EVENT_WAIT_RECEIVE, EVENT_WAIT_CLOSE, EVENT_WAIT_REMOVE };

static int no_controller_check(void)
{
	const efi_guid guid = EFI_BLUETOOTH_HC_PROTOCOL_GUID;
	struct hci_dev *controller = hci_get_first_dev();
	if (controller) {
		hci_put_dev(controller);
		return EBUSY;
	}
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain)
		return ENOMEM;
	uintn_t handle = 0, page = 0, size = 8;
	int result = EIO;
	if (!efi_execution_tables_create(domain) &&
	    efi_protocol_first(domain, &guid, &handle) == EFI_NOT_FOUND &&
	    efi_domain_allocate_owned(domain, efi_bs_data, 1, VM_READ | VM_WRITE,
				      &page) == EFI_SUCCESS &&
	    !mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
		uint64_t args[] = { 0, page, page + 16, 1 };
		if (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) ==
		    EFI_INVALID_PARAMETER)
			result = 0;
	}
	if (page)
		(void)efi_domain_free_owned(domain, page, 1);
	if (efi_domain_destroy(domain))
		result = EIO;
	efi_domain_unref(domain);
	return result;
}

static int event_wait_worker(void *data)
{
	struct event_wait_call *call = data;
	call->status = efi_provider_invoke(call->domain, EFI_PROVIDER_BLUETOOTH_HC,
					   1, call->args);
	return 0;
}

static int event_wait_check(efi_domain *domain, struct hci_dev *controller,
	uintn_t interface, uintn_t page, enum event_wait_action mode, bool *removed)
{
	struct event_wait_call call = { .domain = domain, .args = { interface, page, page + 16, 0 } };
	uintn_t size = 32;
	uint8_t payload = 0;
	int code = -1;
	bool waiting = false;
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)))
		return EIO;
	task *thread = task_create_kernel_ex("efi-bt-receive", event_wait_worker, &call,
					     TASK_PRIORITY_DEFAULT, false);
	if (!thread)
		return ENOMEM;
	if (task_start(thread)) {
		task_free(thread);
		return EIO;
	}
	uint64_t start = timer_read_milliseconds();
	while (timer_read_milliseconds() - start < 1000) {
		sched_lock_acquire();
		waiting = thread->waiting == &controller->cmd_wait;
		sched_lock_release();
		if (waiting)
			break;
		task_msleep(1);
	}
	int action = 0;
	bool busy = true;
	if (waiting && mode == EVENT_WAIT_RECEIVE) {
		action = hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE,
					&payload, sizeof(payload));
		flush_workqueue(controller->rx_wq);
	} else if (waiting && mode == EVENT_WAIT_REMOVE) {
		busy = efi_domain_destroy(domain) == EBUSY;
		action = hci_vhci_destroy(controller);
		if (!action && removed)
			*removed = true;
	} else {
		action = hci_set_powered(controller, false);
	}
	if (action && mode == EVENT_WAIT_RECEIVE)
		(void)hci_set_powered(controller, false);
	if (task_join(thread, &code) || code || action || !waiting || !busy)
		return EIO;
	if (call.status != (mode == EVENT_WAIT_RECEIVE ? EFI_SUCCESS : EFI_DEVICE_ERROR))
		return EIO;
	if (mode == EVENT_WAIT_RECEIVE) {
		uint8_t event[3];
		if (mm_copy_from_user(domain->mm, &size, page, sizeof(size)) ||
		    size != sizeof(event) ||
		    mm_copy_from_user(domain->mm, event, page + 16, sizeof(event)) ||
		    event[0] != HCI_EV_INQUIRY_COMPLETE || event[1] != 1 || event[2] != payload)
			return EIO;
	}
	return 0;
}

static int bluetooth_hc_event_selftest(void)
{
	const efi_guid guid = EFI_BLUETOOTH_HC_PROTOCOL_GUID;
	struct hci_dev *controller;
	efi_domain *domain = NULL;
	uintn_t handle = 0, interface = 0, page = 0;
	uint8_t payload = 0, event[3] = {0};
	int result = EIO;
	int absence = no_controller_check();

	if (absence && absence != EBUSY) {
		log_error("FAIL: Bluetooth HC is accessible without a controller");
		return EIO;
	}
	if (absence == EBUSY)
		log_info("no-controller Bluetooth HC check skipped: controller present");
	controller = hci_vhci_create(NULL, NULL);
	if (!controller)
		return ENODEV;
	if (hci_set_powered(controller, true))
		goto out;
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain) ||
	    efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &interface) != EFI_SUCCESS ||
	    !interface || efi_domain_allocate_owned(domain, efi_bs_data, 1,
						 VM_READ | VM_WRITE, &page) != EFI_SUCCESS) {
		log_error("FAIL: Bluetooth event test cannot initialize controller");
		goto out;
	}
	if (hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE, &payload, sizeof(payload))) {
		log_error("FAIL: Bluetooth event test cannot inject controller event");
		goto out;
	}
	flush_workqueue(controller->rx_wq);
	uintn_t size = sizeof(event);
	uint64_t args[] = { interface, page, page + 16, 1000 };

	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)))
		goto out;
	size = 1;
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_BUFFER_TOO_SMALL ||
	    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size != sizeof(event)) {
		log_error("FAIL: Bluetooth event short buffer loses its required size");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) || size != sizeof(event) ||
	    mm_copy_from_user(domain->mm, event, page + 16, sizeof(event)) ||
	    event[0] != HCI_EV_INQUIRY_COMPLETE || event[1] != 1 || event[2] != payload) {
		log_error("FAIL: EFI Bluetooth HC does not deliver controller events");
		goto out;
	}
	if (hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE, &payload, 0))
		goto out;
	flush_workqueue(controller->rx_wq);
	size = sizeof(event);
	args[3] = 10;
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_TIMEOUT) {
		log_error("FAIL: Bluetooth HC delivered a malformed controller event");
		goto out;
	}
	uint8_t incomplete = 1;
	if (hci_vhci_event(controller, 0x13, &incomplete, sizeof(incomplete)))
		goto out;
	flush_workqueue(controller->rx_wq);
	size = sizeof(event);
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_TIMEOUT) {
		log_error("FAIL: Bluetooth HC delivered malformed completed-packets event");
		goto out;
	}
	args[3] = 1000;
	const uint8_t inquiry[] = { 0x01, 0x04, 5, 0x33, 0x8b, 0x9e, 1, 0 };
	uint8_t response[32];
	for (unsigned index = 0; index < 32; index++) {
		size = sizeof(inquiry);
		args[2] = page + 16;
		if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
		    mm_copy_to_user(domain->mm, page + 16, inquiry, sizeof(inquiry)) ||
		    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 0, args) != EFI_SUCCESS)
			goto out;
		flush_workqueue(controller->rx_wq);
		for (unsigned reply = 0; reply < 2; reply++) {
			size = sizeof(response);
			if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
			    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
			    mm_copy_from_user(domain->mm, &size, page, sizeof(size)) ||
			    size < 2 || size > sizeof(response) ||
			    mm_copy_from_user(domain->mm, response, page + 16, size) ||
			    response[0] != (reply ? HCI_EV_INQUIRY_RESULT_WITH_RSSI : HCI_EV_CMD_STATUS)) {
				log_error("FAIL: Bluetooth HC reverses command and controller event order");
				goto out;
			}
		}
	}
	for (unsigned index = 0; index < 65; index++)
		if (hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE, &payload, sizeof(payload)))
			goto out;
	flush_workqueue(controller->rx_wq);
	for (unsigned index = 0; index < 64; index++) {
		size = sizeof(event);
		if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
		    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS)
			goto out;
	}
	size = sizeof(event);
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_DEVICE_ERROR) {
		log_error("FAIL: Bluetooth HC silently drops an event when its queue is full");
		goto out;
	}
	if (hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE, &payload, sizeof(payload)))
		goto out;
	flush_workqueue(controller->rx_wq);
	size = sizeof(event);
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, event, page + 16, sizeof(event)) ||
	    event[0] != HCI_EV_INQUIRY_COMPLETE || event[1] != 1 || event[2] != payload) {
		log_error("FAIL: Bluetooth HC does not recover after reporting event loss");
		goto out;
	}
	size = sizeof(event);
	args[3] = 30;
	if (mm_copy_to_user(domain->mm, page, &size, sizeof(size)))
		goto out;
	uint64_t started = timer_read_milliseconds();
	efi_status timeout = efi_provider_invoke(domain, EFI_PROVIDER_BLUETOOTH_HC, 1, args);
	if (timeout != EFI_TIMEOUT || timer_read_milliseconds() - started < args[3]) {
		log_error("FAIL: Bluetooth HC receive event does not wait for its timeout");
		goto out;
	}
	for (unsigned index = 0; index < 32; index++)
		if (event_wait_check(domain, controller, interface, page, EVENT_WAIT_RECEIVE, NULL)) {
			log_error("FAIL: Bluetooth HC indefinite receive does not wake for an event");
			goto out;
		}
	if (event_wait_check(domain, controller, interface, page, EVENT_WAIT_CLOSE, NULL)) {
		log_error("FAIL: Bluetooth HC indefinite receive does not wake on controller close");
		goto out;
	}
	(void)efi_domain_free_owned(domain, page, 1);
	page = 0;
	if (efi_domain_destroy(domain)) {
		log_error("FAIL: Bluetooth event domain teardown failed");
		goto out;
	}
	efi_domain_unref(domain);
	domain = NULL;
	if (hci_set_powered(controller, true))
		goto out;
	if (hci_vhci_event(controller, HCI_EV_INQUIRY_COMPLETE, &payload, sizeof(payload)))
		goto out;
	flush_workqueue(controller->rx_wq);
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain) ||
	    efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &interface) != EFI_SUCCESS ||
	    efi_domain_allocate_owned(domain, efi_bs_data, 1,
				      VM_READ | VM_WRITE, &page) != EFI_SUCCESS) {
		log_error("FAIL: Bluetooth HC removal fixture could not initialize");
		goto out;
	}
	bool removed = false;
	int removal = event_wait_check(domain, controller, interface, page,
				       EVENT_WAIT_REMOVE, &removed);
	if (removed)
		controller = NULL;
	if (removal) {
		log_error("FAIL: Bluetooth HC removal does not drain a waiting call safely");
		goto out;
	}
	if (efi_domain_free_owned(domain, page, 1) != EFI_SUCCESS) {
		log_error("FAIL: Bluetooth HC buffer cannot be released after removal");
		goto out;
	}
	page = 0;
	if (efi_domain_destroy(domain)) {
		log_error("FAIL: Bluetooth HC domain cannot be released after removal");
		goto out;
	}
	efi_domain_unref(domain);
	domain = NULL;
	log_info("EFI Bluetooth HC event self test done: %u passed, 0 failed",
		 absence == EBUSY ? 12U : 13U);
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

REGISTER_DRIVER_SELFTEST(efi_bluetooth_hc_event, "efi-bluetooth-hc-event",
			 "EFI Bluetooth HC controller event", bluetooth_hc_event_selftest,
			 SELFTEST_EXPLICIT);
