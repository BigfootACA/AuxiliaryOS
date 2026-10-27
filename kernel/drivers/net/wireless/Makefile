obj-y :=
obj-$(CONFIG_MAC80211_HWSIM) += virtual/mac80211_hwsim.c.o
target-kernel-drivers-net += $(addprefix $(O)/kernel/drivers/net/wireless/,$(obj-y))
ifneq ($(filter y,$(CONFIG_ATH10K) $(CONFIG_ATH11K) $(CONFIG_ATH12K)),)
include $(TOPDIR)/kernel/drivers/net/wireless/ath/common/Makefile
endif
include $(if $(CONFIG_ATH12K),$(TOPDIR)/kernel/drivers/net/wireless/ath/ath12k/Makefile)
include $(if $(CONFIG_ATH11K),$(TOPDIR)/kernel/drivers/net/wireless/ath/ath11k/Makefile)
include $(if $(CONFIG_ATH10K),$(TOPDIR)/kernel/drivers/net/wireless/ath/ath10k/Makefile)
include $(if $(CONFIG_AIC8800),$(TOPDIR)/kernel/drivers/net/wireless/aic8800/Makefile)
