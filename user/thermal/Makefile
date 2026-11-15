target-user-thermal-core += $(O)/user/thermal/model.c.o
target-user-thermal-core += $(O)/user/thermal/service.c.o

target-user-thermal-status += $(O)/user/thermal/main.c.o
target-user-thermal-status += $(target-user-thermal-core)
$(O)/user/thermal-status.elf: $(target-user-thermal-status)

target-user-thermal-status-selftest += $(O)/user/thermal/tests/selftest.c.o
target-user-thermal-status-selftest += $(target-user-thermal-core)
$(O)/user/thermal-status-selftest.elf: $(target-user-thermal-status-selftest)
thermal-status-selftest: $(O)/user/thermal-status-selftest.elf
.PHONY: thermal-status-selftest
