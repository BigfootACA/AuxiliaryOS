target-libs-libfdt += $(O)/libs/libfdt/fdt_strerror.c.o
target-flags-libs-libfdt += -fPIC
target-libs-libfdt += $(O)/libs/libfdt/fdt_overlay.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_rw.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_addresses.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_sw.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_check.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_ro.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_wip.c.o
target-libs-libfdt += $(O)/libs/libfdt/fdt_empty_tree.c.o
$(O)/libs/libfdt/builtin.a: $(target-libs-libfdt)
target-libs += $(O)/libs/libfdt/builtin.a
default-incs += -I$(TOPDIR)/libs/libfdt
