#define TAG "efi-dt-fixup-seed-test"
#include "../../uefi/providers/rng/rng-private.h"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/discovery.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/dt_fixup.h>
#include <efi/protocols/rng.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <stdlib.h>

static int dt_fixup_seed_selftest(void)
{
	const efi_guid fixup_guid = EFI_DT_FIXUP_PROTOCOL_GUID;
	const efi_guid rng_guid = EFI_RNG_PROTOCOL_GUID;
	efi_domain *domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	uintn_t handle = 0, interface = 0, page = 0, rng_handle = 0;
	uintn_t size = 15 * PAGE_SIZE;
	uint8_t *tree = zalloc(size);
	uint8_t seed[16] = {1, 2, 3, 4, 5, 6, 7, 8};
	int result = EIO;

	if (!domain || !tree) {
		if (domain) {
			(void)efi_domain_destroy(domain);
			efi_domain_unref(domain);
		}
		free(tree);
		return ENOMEM;
	}
	if (efi_execution_tables_create(domain))
		goto out;
	uintn_t flags = spinlock_lock_irqsave(&domain->discovery_lock);
	while (domain->discovery_present &&
	       (domain->discovery_pending || domain->discovery_running)) {
		if (wait_queue_wait_guarded_irqsave(&domain->discovery_wait,
				&domain->discovery_lock, &flags)) {
			spinlock_unlock_irqrestore(&domain->discovery_lock, flags);
			task_yield();
			flags = spinlock_lock_irqsave(&domain->discovery_lock);
		}
	}
	spinlock_unlock_irqrestore(&domain->discovery_lock, flags);
	efi_rng_state *rng = efi_provider_state(domain, EFI_PROVIDER_RNG);
	if (rng && rng->published) {
		efi_protocol_remove_handle(domain, rng->handle);
		rng->published = false;
	}
	if (efi_protocol_first(domain, &rng_guid, &rng_handle) == EFI_SUCCESS || rng_handle ||
	    efi_protocol_first(domain, &fixup_guid, &handle) != EFI_SUCCESS || !handle ||
	    efi_protocol_lookup(domain, handle, &fixup_guid, &interface) != EFI_SUCCESS ||
	    !interface || efi_domain_allocate_owned(domain, efi_bs_data, 16,
						VM_READ | VM_WRITE, &page) != EFI_SUCCESS ||
	    fdt_create_empty_tree(tree, size)) {
		log_error("FAIL: DT seed test cannot prepare the no-RNG fixup protocol");
		goto out;
	}
	int chosen = fdt_add_subnode(tree, 0, "chosen");
	if (chosen < 0 || fdt_setprop_string(tree, chosen, "bootargs", "test=1") ||
	    fdt_setprop(tree, chosen, "rng-seed", seed, sizeof(seed)) ||
	    fdt_setprop(tree, chosen, "kaslr-seed", seed, sizeof(seed)) || fdt_pack(tree) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    mm_copy_to_user(domain->mm, page + PAGE_SIZE, tree, size))
		goto out;
	uint64_t arguments[] = { interface, page + PAGE_SIZE, page, EFI_DT_APPLY_FIXUPS };
	if (efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, arguments) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, tree, page + PAGE_SIZE, size) ||
	    fdt_check_full(tree, size)) {
		log_error("FAIL: DT seed fixup did not complete");
		goto out;
	}
	chosen = fdt_path_offset(tree, "/chosen");
	int length = 0;
	const char *bootargs = chosen < 0 ? NULL : fdt_getprop(tree, chosen, "bootargs", &length);
	if (chosen < 0 || !bootargs || length != sizeof("test=1") ||
	    memcmp(bootargs, "test=1", sizeof("test=1")) ||
	    fdt_getprop(tree, chosen, "rng-seed", NULL) ||
	    fdt_getprop(tree, chosen, "kaslr-seed", NULL)) {
		log_error("FAIL: DT fixup retains caller-controlled seeds without EFI RNG");
		goto out;
	}
	if (fdt_create_empty_tree(tree, size) || fdt_pack(tree) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    mm_copy_to_user(domain->mm, page + PAGE_SIZE, tree, size) ||
	    efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, arguments) != EFI_SUCCESS ||
	    mm_copy_from_user(domain->mm, tree, page + PAGE_SIZE, size) ||
	    fdt_check_full(tree, size) || fdt_path_offset(tree, "/chosen") < 0) {
		log_error("FAIL: DT fixup does not create the chosen node");
		goto out;
	}
	log_info("EFI DT seed fixup self test done: 2 passed, 0 failed");
	result = 0;
out:
	if (page)
		(void)efi_domain_free_owned(domain, page, 16);
	(void)efi_domain_destroy(domain);
	efi_domain_unref(domain);
	free(tree);
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup_seed, "efi-dt-fixup-seed", "EFI DT seed fixup",
			 dt_fixup_seed_selftest, SELFTEST_EXPLICIT);
