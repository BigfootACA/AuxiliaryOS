# SPDX-License-Identifier: LGPL-3.0-or-later

QCOM_SERIAL_DT_SOURCE ?= $(if $(wildcard /mnt/linux-mainline/arch/arm64/boot/dts/qcom),/mnt/linux-mainline,/mnt/remote/linux-mainline)
QCOM_SERIAL_DT_POSTED ?=
QCOM_SERIAL_CPP ?= cpp
QCOM_SERIAL_DTC ?= dtc
QCOM_SERIAL_DT_OUT := $(O)/kernel/tests/drivers/qcom-serial-fixtures
QCOM_SERIAL_DT_SOURCE_DIR := $(QCOM_SERIAL_DT_SOURCE)/arch/arm64/boot/dts/qcom
QCOM_SERIAL_DT_INPUTS := $(if $(strip $(QCOM_SERIAL_DT_POSTED)),\
	$(QCOM_SERIAL_DT_POSTED),$(wildcard $(QCOM_SERIAL_DT_SOURCE_DIR)/*.dts))
QCOM_SERIAL_DT_SCRIPT := $(TOPDIR)/utils/qcom-serial-fixtures.sh
-include $(wildcard $(QCOM_SERIAL_DT_OUT)/fixtures/*.d)

QCOM_SERIAL_DT_FIXTURE_DIR := $(dir $(lastword $(MAKEFILE_LIST)))

$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.dts: \
		$(QCOM_SERIAL_DT_FIXTURE_DIR)downstream-gpi.dts
	@mkdir -p $(@D)
	cp $< $@

$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.pp.dts: \
		$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.dts
	$(QCOM_SERIAL_CPP) -E -P -nostdinc -undef -D__DTS__ \
		-x assembler-with-cpp \
		-I$(QCOM_SERIAL_DT_SOURCE)/include \
		-I$(QCOM_SERIAL_DT_SOURCE)/arch/arm64/boot/dts \
		-I$(QCOM_SERIAL_DT_SOURCE)/arch/arm64/boot/dts/qcom \
		-I$(QCOM_SERIAL_DT_SOURCE)/scripts/dtc/include-prefixes \
		$< -o $@

$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.dtb: \
		$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.pp.dts
	$(QCOM_SERIAL_DTC) -q -@ -I dts -O dtb -o $@ $<

$(QCOM_SERIAL_DT_OUT)/fixtures/GPI_DOWNSTREAM: \
		$(QCOM_SERIAL_DT_OUT)/fixtures/downstream-gpi.dtb
	@echo /fixtures/downstream-gpi.dtb >$@

$(QCOM_SERIAL_DT_OUT)/fixtures/PLATFORMS: $(QCOM_SERIAL_DT_SCRIPT) $(QCOM_SERIAL_DT_INPUTS)
	@mkdir -p $(@D)
	sh $(QCOM_SERIAL_DT_SCRIPT) $(@D) "$(QCOM_SERIAL_DT_SOURCE)" "$(QCOM_SERIAL_DT_POSTED)"

qcom-serial-dt-fixtures: $(QCOM_SERIAL_DT_OUT)/fixtures/PLATFORMS \
	$(QCOM_SERIAL_DT_OUT)/fixtures/GPI_DOWNSTREAM

qcom-serial-dt-cpio: $(QCOM_SERIAL_DT_OUT)/serial-fixtures.cpio

$(QCOM_SERIAL_DT_OUT)/serial-fixtures.cpio: $(QCOM_SERIAL_DT_OUT)/fixtures/PLATFORMS \
	$(QCOM_SERIAL_DT_OUT)/fixtures/GPI_DOWNSTREAM
	@cd $(QCOM_SERIAL_DT_OUT) && find fixtures -mindepth 1 ! -name '*.dts' ! -name '*.pp.dts' | \
		sort | cpio --create --quiet --format=newc --owner=0:0 >serial-fixtures.cpio

.PHONY: qcom-serial-dt-fixtures qcom-serial-dt-cpio
