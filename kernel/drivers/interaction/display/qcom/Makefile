ifeq ($(CONFIG_DISPLAY_MSM),y)
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/qcom-dsi/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/dp/Makefile
include $(TOPDIR)/kernel/drivers/interaction/display/qcom/dpu/Makefile
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/mdss.c.o
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/mdss-perf.c.o
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/panel-dsc.c.o
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/panel-embedded.S.o
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/panels.S.o
endif

$(O)/kernel/drivers/interaction/display/qcom/panels.S.o: \
	$(TOPDIR)/kernel/drivers/interaction/display/qcom/panels/xiaomi-p81-boe.xml

panel-description-dtbs := $(patsubst $(TOPDIR)/%.dts,$(O)/%.dtb,$(sort $(wildcard $(TOPDIR)/data/panel/*.dts)))

$(O)/data/panel/embedded.bin: $(panel-description-dtbs) $(TOPDIR)/kernel/drivers/interaction/display/qcom/Makefile
	@mkdir -p $(@D)
	@echo "  PACK    $$(realpath --relative-to=$(O) $@)"
	@set -e; : > $@.tmp; for dtb in $(panel-description-dtbs);do \
		cat $$dtb >> $@.tmp; n=$$(stat -c %s $$dtb); \
		dd if=/dev/zero bs=1 count=$$(((8-n%8)%8)) status=none >> $@.tmp; \
	done; mv $@.tmp $@

$(O)/data/panel/%.dtb: data/panel/%.dts
	@mkdir -p $(@D)
	@echo "  DTC     $$(realpath --relative-to=$(O) $@)"
	@$(CPP) -x assembler-with-cpp -I$(TOPDIR)/include $< -o $@.tmp
	@dtc -I dts -O dtb -o $@ $@.tmp

$(O)/kernel/drivers/interaction/display/qcom/panel-embedded.S.o: $(O)/data/panel/embedded.bin
$(O)/kernel/drivers/interaction/display/qcom/panel-embedded.S.o: target-flags-kernel-drivers-interaction-display-qcom += -DOUTDIR=$(O)
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/format.c.o
ifeq ($(CONFIG_DISPLAY_MSM),y)
target-kernel-drivers-interaction-display-qcom += $(target-kernel-drivers-interaction-display-qcom-dp)
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/qcom-dsi/builtin.a
target-kernel-drivers-interaction-display-qcom += $(O)/kernel/drivers/interaction/display/qcom/dpu/builtin.a
endif
