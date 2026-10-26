libfdt-core := fdt_strerror fdt_overlay fdt_rw fdt_addresses fdt_sw \
	fdt_check fdt fdt_ro fdt_wip fdt_empty_tree
target-libs-libfdt += $(addprefix $(O)/libs/libfdt/upstream/libfdt/,$(addsuffix .c.o,$(libfdt-core)))
target-flags-libs-libfdt += -fPIC \
	-include $(TOPDIR)/libs/libfdt/libfdt_env.h \
	-I$(TOPDIR)/libs/libfdt \
	-I$(TOPDIR)/libs/libfdt/upstream/libfdt
$(O)/libs/libfdt/builtin.a: $(target-libs-libfdt)
target-libs += $(O)/libs/libfdt/builtin.a
default-incs += -I$(TOPDIR)/libs/libfdt \
	-I$(TOPDIR)/libs/libfdt/upstream/libfdt
