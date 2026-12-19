# SPDX-License-Identifier: LGPL-3.0-or-later
target-kernel-drivers-sound += \
	$(if $(CONFIG_VIRTIO_SND),$(O)/kernel/drivers/sound/virtio-snd.c.o)
$(O)/kernel/drivers/sound/builtin.a: $(target-kernel-drivers-sound)
target-kernel-drivers += $(O)/kernel/drivers/sound/builtin.a
