# SPDX-License-Identifier: LGPL-3.0-or-later

TOPDIR := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))/../..)
O ?= $(TOPDIR)
override O := $(abspath $(O))
LINUX_SRC ?= /mnt/linux-mainline
INBOX_SRC ?= /mnt/remote/linux/linux-arm-msm-inbox-1
POSTED_SRC ?= $(O)/ref/posted
CC ?= gcc
HOSTCC ?= gcc
DTC ?= dtc

FAMILIES := msm8916 msm8998 sdm660 sdm845 sm8150 sm8250 sm8350 sm8450 \
	sm8550 sm8650 sm8750 kaanapali maili hawi sc8180x sc8280xp hamoa \
	glymur kodiak milos
POSTED_FAMILIES := maili hawi
OUT := $(O)/pm-fixtures
DTBS := $(addprefix $(OUT)/,$(addsuffix .dtb,$(FAMILIES)))
CHECKER := $(OUT)/qcom-pm-check
POSTED_STAMP := $(OUT)/posted.stamp
LIBFDT := $(TOPDIR)/libs/libfdt/upstream/libfdt
LIBFDT_SRCS := $(addprefix $(LIBFDT)/,fdt.c fdt_ro.c fdt_rw.c fdt_sw.c \
	fdt_wip.c fdt_strerror.c fdt_check.c fdt_addresses.c fdt_empty_tree.c \
	fdt_overlay.c)
CPPFLAGS := -E -P -nostdinc -undef -D__DTS__ \
	-include $(LINUX_SRC)/include/dt-bindings/gpio/gpio.h \
	-x assembler-with-cpp -I$(POSTED_SRC)/include -I$(LINUX_SRC)/include \
	-I$(POSTED_SRC)/arch/arm64/boot/dts/qcom \
	-I$(LINUX_SRC)/arch/arm64/boot/dts/qcom
DTCFLAGS := -f -@ -I dts -O dtb \
	-i $(POSTED_SRC)/arch/arm64/boot/dts/qcom \
	-i $(LINUX_SRC)/arch/arm64/boot/dts/qcom

.PHONY: all check inventory initramfs posted clean
all: $(POSTED_STAMP) $(DTBS) $(CHECKER)

$(OUT):
	@mkdir -p $@

posted:
	@TOPDIR=$(TOPDIR) POSTED_SRC=$(POSTED_SRC) INBOX_SRC=$(INBOX_SRC) \
		$(TOPDIR)/utils/qcom-pm-fixtures/extract-posted.sh

$(POSTED_STAMP): $(TOPDIR)/utils/qcom-pm-fixtures/sources.tsv | $(OUT)
	@ok=1; while read -r family source commit path hash; do \
		test "$$source" = posted || continue; \
		file=$(POSTED_SRC)/$$path; \
		if ! test -r "$$file" || \
			test "$$(sha256sum "$$file" | cut -d' ' -f1)" != "$$hash"; then \
			ok=0; break; \
		fi; done <$<; \
	if test "$$ok" = 0; then \
		TOPDIR=$(TOPDIR) POSTED_SRC=$(POSTED_SRC) INBOX_SRC=$(INBOX_SRC) \
			$(TOPDIR)/utils/qcom-pm-fixtures/extract-posted.sh; \
	fi; \
	touch $@

$(OUT)/%.pp.dts: $(TOPDIR)/utils/qcom-pm-fixtures/%.dts | $(OUT)
	@echo "  CPP     $*.dts"
	@$(CC) $(CPPFLAGS) $< -o $@

$(OUT)/%.dtb: $(OUT)/%.pp.dts | $(OUT)
	@echo "  DTC     $*.dtb"
	@if ! $(DTC) $(DTCFLAGS) -o $@ $< 2>$@.err; then cat $@.err; exit 1; fi
	@if grep 'ERROR (' $@.err | grep -qv phandle_references; then \
		cat $@.err; exit 1; \
	fi
	@if test -s $@.err; then \
		printf '  NOTE    %s keeps real unresolved non-PM phandles\n' "$*"; \
	fi

$(CHECKER): $(TOPDIR)/utils/qcom-pm-fixtures/check.c $(LIBFDT_SRCS) | $(OUT)
	@echo "  HOSTCC  qcom-pm-check"
	@$(HOSTCC) -std=gnu11 -Wall -Wextra -Werror -I$(LIBFDT) \
		$(TOPDIR)/utils/qcom-pm-fixtures/check.c $(LIBFDT_SRCS) -o $@

$(OUT)/sources.tsv: $(TOPDIR)/utils/qcom-pm-fixtures/sources.tsv | $(OUT)
	@cp $< $@

$(OUT)/manifest.tsv: $(OUT)/sources.tsv
	@echo "  MANIFEST"
	@awk 'NR==1{print;next} {root=($$2=="linux")?"$(LINUX_SRC)":"$(POSTED_SRC)"; \
		path=root "/" $$4; \
		cmd="sha256sum " path " | cut -d\" \" -f1"; cmd | getline hash; close(cmd); \
		if(hash!=$$5){print "source hash mismatch: " path > "/dev/stderr"; exit 1} \
		print $$0}' $< >$@

check: all $(OUT)/manifest.tsv
	@missing=0; for family in $(FAMILIES); do \
		if ! $(CHECKER) --check $(TOPDIR)/utils/qcom-pm-fixtures/expected.tsv \
			$$family $(OUT)/$$family.dtb; then missing=1; fi; \
	done; exit $$missing

inventory: all
	@printf '# family category state count\n'
	@for family in $(FAMILIES); do \
		$(CHECKER) --inventory $$family $(OUT)/$$family.dtb | tail -n +2; \
	done

$(OUT)/initramfs.dir: all $(OUT)/manifest.tsv $(O)/test-initramfs.cpio
	@echo "  CPIO    pm-fixtures.cpio"
	@rm -rf $@
	@mkdir -p $@/fixtures/qcom-pm
	@(cd $@ && cpio -idmu --quiet <$(O)/test-initramfs.cpio)
	@cp $(DTBS) $(TOPDIR)/utils/qcom-pm-fixtures/expected.tsv \
		$(OUT)/manifest.tsv $@/fixtures/qcom-pm/
	@(cd $@ && find . -mindepth 1 | sort | cpio --create --quiet \
		--format=newc) >$(OUT)/pm-fixtures.cpio

initramfs: $(OUT)/initramfs.dir

clean:
	@rm -rf $(OUT)/*.dtb $(OUT)/*.pp.dts $(OUT)/*.err $(CHECKER) \
		$(OUT)/manifest.tsv $(OUT)/sources.tsv $(OUT)/pm-fixtures.cpio \
		$(OUT)/initramfs.dir $(POSTED_STAMP)
