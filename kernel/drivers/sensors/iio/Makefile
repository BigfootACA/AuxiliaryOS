target-kernel-drivers-sensors-iio += $(O)/kernel/drivers/sensors/iio/core.c.o
obj-y :=
obj-$(CONFIG_IIO_ST_MAGN) += st-magn.c.o
target-kernel-drivers-sensors-iio += $(addprefix $(O)/kernel/drivers/sensors/iio/,$(obj-y))
$(O)/kernel/drivers/sensors/iio/builtin.a: $(target-kernel-drivers-sensors-iio)
target-kernel-drivers-sensors += $(O)/kernel/drivers/sensors/iio/builtin.a
