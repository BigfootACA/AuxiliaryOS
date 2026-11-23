acpica-components := \
	tables namespace parser dispatcher executer events hardware resources utilities
ifeq ($(toolchain-only-goal),)
ifeq ($(wildcard libs/acpica/upstream/source/components/tables/tbinstal.c),)
$(error ACPICA submodule is not initialized; run git submodule update --init libs/acpica/upstream)
endif
endif
acpica-sources := $(foreach component,$(acpica-components), \
	$(wildcard libs/acpica/upstream/source/components/$(component)/*.c))
acpica-sources := $(filter-out \
	libs/acpica/upstream/source/components/resources/rsdump.c \
	libs/acpica/upstream/source/components/resources/rsdumpinfo.c, \
	$(acpica-sources))
target-libs-acpica := \
	$(addprefix $(O)/,$(patsubst %.c,%.c.o,$(acpica-sources))) \
	$(addprefix $(O)/libs/acpica/,$(addsuffix .c.o, \
		osl-memory osl-sync osl-work osl-time osl-irq osl-io osl-root osl-log))

acpica-includes := \
	-I$(TOPDIR)/libs/acpica/upstream/source/include \
	-I$(TOPDIR)/libs/acpica/upstream/source/include/platform
acpica-common-flags := \
	$(acpica-includes) \
	-D__linux__ \
	-include $(TOPDIR)/libs/acpica/platform.h
target-flags-libs-acpica += \
	$(acpica-common-flags) \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-but-set-variable
# ACPICA's shared ACPI_TO_INTEGER and ACPI_PTR_TO_PHYSADDR macros
# subtract a null pointer via ACPI_PTR_DIFF. Clang diagnoses that upstream
# idiom; GCC does not. This applies only to upstream objects.
target-flags-libs-acpica-upstream += \
	$(acpica-common-flags) \
	-fno-lto \
	-Wno-error \
	-Wno-unused-parameter \
	-Wno-unused-function \
	-Wno-unused-variable \
	-Wno-unused-but-set-variable \
	-Wno-sign-compare \
	-Wno-type-limits \
	-Wno-missing-braces \
	-Wno-format \
	$(call clang-only,-Wno-null-pointer-subtraction)

$(O)/libs/acpica/builtin.a: $(target-libs-acpica)
target-libs += $(O)/libs/acpica/builtin.a
