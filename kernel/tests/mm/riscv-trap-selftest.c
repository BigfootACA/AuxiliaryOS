// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "riscv-trap-test"
#include <defines.h>
#include <errno.h>
#include <stdint.h>
#include <kernel/core/log.h>
#include <kernel/mm/fault.h>
#include <kernel/tests/selftest.h>

extern void arch_trap_vector(void);

static int riscv_trap_test(void)
{
	uintn_t stvec, entry = (uintn_t)arch_trap_vector;
	volatile uint8_t *page;
	size_t populated;

	asm volatile("csrr %0,stvec" : "=r"(stvec));
	if ((entry & 3) || (stvec & 3) || (stvec & ~(uintn_t)3) != entry) {
		log_error("invalid trap vector: entry=%p stvec=%p",
			(void *)entry, (void *)stvec);
		return EIO;
	}
	populated = vmalloc_populated();
	page = vmalloc(PAGE_SIZE);
	if (!page)
		return ENOMEM;
	*page = 0x5a;
	if (*page != 0x5a || vmalloc_populated() != populated + PAGE_SIZE) {
		log_error("vmalloc translation fault was not handled by the trap vector");
		vfree((void *)page);
		return EIO;
	}
	vfree((void *)page);
	log_debug("trap vector at %p handles vmalloc faults", (void *)entry);
	return 0;
}

REGISTER_SELFTEST(riscv_trap, "riscv-trap", "mm_selftest",
	"RISC-V trap vector and vmalloc fault self test", riscv_trap_test,
	SELFTEST_DEFAULT);
