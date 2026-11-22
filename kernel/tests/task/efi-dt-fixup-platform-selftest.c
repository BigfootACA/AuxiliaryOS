#define TAG "efi-dt-fixup-platform-test"
#include "../../uefi/execution/execution-private.h"
#include "../../uefi/providers/provider-private.h"
#include <efi/protocols/dt_fixup.h>
#include <kernel/mm/memory.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>

#define PLATFORM_RESERVATION_BASE UINT64_C(0x70000000)
#define PLATFORM_RESERVATION_SIZE UINT64_C(0x00100000)

static bool platform_reservation_in_map(efi_domain *domain)
{
	size_t count = 16384;
	uintn_t key;
	efi_memory_descriptor *map = malloc(count * sizeof(*map));
	if (!map)
		return false;
	efi_status status = efi_domain_get_memory_map(domain, map, &count, &key);
	bool found = false;
	if (status == EFI_SUCCESS)
		for (size_t index = 0; index < count; index++) {
			uintn_t base = map[index].physical_start.uintn;
			if (base <= PLATFORM_RESERVATION_BASE &&
			    (PLATFORM_RESERVATION_BASE - base) / PAGE_SIZE < map[index].pages &&
			    map[index].pages - (PLATFORM_RESERVATION_BASE - base) / PAGE_SIZE >=
				    PLATFORM_RESERVATION_SIZE / PAGE_SIZE &&
			    map[index].type == efi_reserved_memory_type) {
				found = true;
				break;
			}
		}
	free(map);
	return found;
}

static int dt_fixup_platform_selftest(void)
{
	const efi_guid guid = EFI_DT_FIXUP_PROTOCOL_GUID;
	memory_map host;
	efi_domain *domain = NULL;
	uintn_t handle = 0, interface = 0, page = 0;
	uint8_t tree[512] = {0};
	uintn_t size = sizeof(tree);
	int result = EIO;

	if (!mm_lookup_phy_map_item(&host, PLATFORM_RESERVATION_BASE) ||
	    host.type != MEM_RESERVED || host.base > PLATFORM_RESERVATION_BASE ||
	    host.size < PLATFORM_RESERVATION_BASE - host.base + PLATFORM_RESERVATION_SIZE) {
		log_error("FAIL: DT platform test requires the reserved-memory fixture");
		return EIO;
	}
	domain = efi_domain_create(10, EFI_EXECUTION_EL0);
	if (!domain || efi_execution_tables_create(domain) ||
	    efi_protocol_first(domain, &guid, &handle) != EFI_SUCCESS ||
	    efi_protocol_lookup(domain, handle, &guid, &interface) != EFI_SUCCESS ||
	    efi_domain_allocate_owned(domain, efi_bs_data, 1,
				      VM_READ | VM_WRITE, &page) != EFI_SUCCESS ||
	    fdt_create_empty_tree(tree, sizeof(tree)) ||
	    fdt_add_mem_rsv(tree, PLATFORM_RESERVATION_BASE, PLATFORM_RESERVATION_SIZE) ||
	    fdt_pack(tree) || mm_copy_to_user(domain->mm, page, &size, sizeof(size)) ||
	    mm_copy_to_user(domain->mm, page + 256, tree, sizeof(tree))) {
		log_error("FAIL: DT platform test cannot prepare the protocol");
		goto out;
	}
	uint64_t args[] = { interface, page + 256, page, EFI_DT_RESERVE_MEMORY };
	efi_status status = efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args);
	if (status != EFI_SUCCESS) {
		log_error("FAIL: DT fixup rejects a platform reserved-memory range: %#zx", status);
		goto out;
	}
	if (!platform_reservation_in_map(domain) ||
	    efi_provider_user_range(domain->mm, PLATFORM_RESERVATION_BASE, PAGE_SIZE, VM_READ)) {
		log_error("FAIL: DT fixup exposes or omits a platform reserved-memory range");
		goto out;
	}
	if (!mm_lookup_phy_map_item(&host, PLATFORM_RESERVATION_BASE + PLATFORM_RESERVATION_SIZE) ||
	    (host.type == MEM_RESERVED && host.flags.bits.nomap)) {
		log_error("FAIL: DT platform test requires unreserved memory after its fixture");
		goto out;
	}
	if (fdt_create_empty_tree(tree, sizeof(tree)) ||
	    fdt_add_mem_rsv(tree, PLATFORM_RESERVATION_BASE + PLATFORM_RESERVATION_SIZE - PAGE_SIZE,
			    2 * PAGE_SIZE) || fdt_pack(tree) ||
	    mm_copy_to_user(domain->mm, page + 256, tree, sizeof(tree)) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
		log_error("FAIL: DT platform test cannot prepare the boundary case");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_NOT_FOUND) {
		log_error("FAIL: DT fixup accepts a reservation extending into host memory");
		goto out;
	}
	if (mm_add_phy_mem_simple("efi-dt-test", MEM_RESERVED, PLATFORM_RESERVATION_BASE,
				  PLATFORM_RESERVATION_SIZE / 2, MEM_FLAG_RW | MEM_FLAG_NOMAP) ||
	    !mm_lookup_phy_map_item(&host, PLATFORM_RESERVATION_BASE) ||
	    host.size != PLATFORM_RESERVATION_SIZE / 2 ||
	    fdt_create_empty_tree(tree, sizeof(tree)) ||
	    fdt_add_mem_rsv(tree, PLATFORM_RESERVATION_BASE, PLATFORM_RESERVATION_SIZE) ||
	    fdt_pack(tree) || mm_copy_to_user(domain->mm, page + 256, tree, sizeof(tree)) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
		log_error("FAIL: DT platform test cannot prepare adjacent host reservations");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_SUCCESS) {
		log_error("FAIL: DT fixup rejects adjacent host no-map reservations");
		goto out;
	}
	uintn_t guest = PLATFORM_RESERVATION_BASE - PAGE_SIZE;
	if (efi_domain_allocate_pages(domain, allocate_address, efi_rs_data, 1, &guest) != EFI_SUCCESS ||
	    fdt_create_empty_tree(tree, sizeof(tree)) ||
	    fdt_add_mem_rsv(tree, guest, 2 * PAGE_SIZE) || fdt_pack(tree) ||
	    mm_copy_to_user(domain->mm, page + 256, tree, sizeof(tree)) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
		log_error("FAIL: DT platform test cannot prepare adjacent guest page");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_ACCESS_DENIED ||
	    efi_domain_free_pages(domain, guest, 1) != EFI_SUCCESS) {
		log_error("FAIL: DT fixup accepts a protected guest page beside host reservation");
		goto out;
	}
	if (efi_domain_allocate_pages(domain, allocate_address, efi_bs_data, 1, &guest) != EFI_SUCCESS ||
	    efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_SUCCESS ||
	    efi_domain_free_pages(domain, guest, 1) == EFI_SUCCESS) {
		log_error("FAIL: DT fixup does not reserve a guest page beside host reservation");
		goto out;
	}
	uintn_t next_guest = 0x58000000;
	for (; next_guest < 0x70000000; next_guest += 0x1000000) {
		status = efi_domain_allocate_pages(domain, allocate_address, efi_rs_data, 1, &next_guest);
		if (status == EFI_SUCCESS)
			break;
	}
	if (status != EFI_SUCCESS) {
		log_error("FAIL: DT platform host-first guest allocation returned %#zx", status);
		goto out;
	}
	if (fdt_create_empty_tree(tree, sizeof(tree)) ||
	    fdt_add_mem_rsv(tree, next_guest - PAGE_SIZE, 2 * PAGE_SIZE) || fdt_pack(tree) ||
	    mm_copy_to_user(domain->mm, page + 256, tree, sizeof(tree)) ||
	    mm_copy_to_user(domain->mm, page, &size, sizeof(size))) {
		log_error("FAIL: DT platform test cannot prepare host-first boundary");
		goto out;
	}
	if (efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_ACCESS_DENIED ||
	    efi_domain_free_pages(domain, next_guest, 1) != EFI_SUCCESS) {
		log_error("FAIL: DT fixup accepts protected guest page after host reservation");
		goto out;
	}
	if (efi_domain_allocate_pages(domain, allocate_address, efi_bs_data, 1, &next_guest) != EFI_SUCCESS ||
	    efi_provider_invoke(domain, EFI_PROVIDER_DT_FIXUP, 0, args) != EFI_SUCCESS) {
		log_error("FAIL: DT fixup rejects guest page after host reservation");
		goto out;
	}
	if (efi_domain_free_pages(domain, next_guest, 1) == EFI_SUCCESS) {
		log_error("FAIL: DT fixup does not reserve guest page after host reservation");
		goto out;
	}
	log_info("EFI DT platform reservation self test done: 7 passed, 0 failed");
	result = 0;
out:
	if (domain) {
		if (page)
			(void)efi_domain_free_owned(domain, page, 1);
		(void)efi_domain_destroy(domain);
		efi_domain_unref(domain);
	}
	return result;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup_platform, "efi-dt-fixup-platform",
			 "EFI DT platform reservation", dt_fixup_platform_selftest, SELFTEST_EXPLICIT);
