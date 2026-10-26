libfdt-core := fdt_strerror fdt_overlay fdt_rw fdt_addresses fdt_sw \
	fdt_check fdt fdt_ro fdt_wip fdt_empty_tree
target-libs-libfdt += $(addprefix $(O)/libs/libfdt/upstream/libfdt/,$(addsuffix .c.o,$(libfdt-core)))
target-flags-libs-libfdt += -fPIC \
	-I$(TOPDIR)/libs/libfdt/upstream/libfdt
$(O)/libs/libfdt/builtin.a: $(target-libs-libfdt)
target-libs += $(O)/libs/libfdt/builtin.a
default-incs += -I$(TOPDIR)/libs/libfdt/upstream/libfdt

libfdt-env-selftest := $(O)/libs/libfdt/tests/env-selftest
$(libfdt-env-selftest): $(TOPDIR)/libs/libfdt/tests/env-selftest.c
	@mkdir -p $(@D)
	@echo "  HOSTCC  $$(realpath --relative-to=$(O) $@)"
	@$(HOSTCC) -std=c11 -Wall -Wextra -Werror \
		-I$(TOPDIR)/libs/libfdt/upstream/libfdt $< -o $@
.PHONY: libfdt-selftest
libfdt-selftest: $(libfdt-env-selftest)
	@$<
