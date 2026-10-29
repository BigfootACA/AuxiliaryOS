include $(TOPDIR)/kernel/drivers/connections/pinctrl/sunxi/sunxi-pinctrl/Makefile
target-kernel-drivers-connections-pinctrl-sunxi += $(O)/kernel/drivers/connections/pinctrl/sunxi/sunxi-pinctrl-data/sun8i-h3.c.o
target-kernel-drivers-connections-pinctrl-sunxi += $(O)/kernel/drivers/connections/pinctrl/sunxi/sunxi-pinctrl-data/sun50i-h616.c.o
target-kernel-drivers-connections-pinctrl-sunxi += $(O)/kernel/drivers/connections/pinctrl/sunxi/sunxi-pinctrl-data/suniv-f1c100s.c.o
$(O)/data/pinctrl/%.dtb.o: $(O)/data/pinctrl/%.dtb $(lastword $(MAKEFILE_LIST))
	@mkdir -p $(@D)
	@cd $(@D) && $(LD) -r -b binary $(notdir $<) -o $(notdir $@).raw && \
		$(OBJCOPY) --set-section-alignment .data=8 $(notdir $@).raw $(notdir $@) && \
		rm -f $(notdir $@).raw
$(O)/kernel/drivers/connections/pinctrl/sunxi/builtin.a: $(target-kernel-drivers-connections-pinctrl-sunxi)
