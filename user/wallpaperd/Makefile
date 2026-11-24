target-user-wallpaperd-core += $(O)/user/wallpaperd/storage.c.o
target-user-wallpaperd-core += $(O)/user/wallpaperd/server.c.o

target-user-wallpaperd += $(O)/user/wallpaperd/main.c.o
target-user-wallpaperd += $(target-user-wallpaperd-core)
target-user-wallpaperd += $(O)/user/libgui.so
target-user-wallpaperd += $(O)/user/libconf.so

$(O)/user/wallpaperd.elf: $(target-user-wallpaperd)

target-user-wallpaperd-selftest += $(O)/user/wallpaperd/tests/selftest.c.o
target-user-wallpaperd-selftest += $(target-user-wallpaperd-core)
target-user-wallpaperd-selftest += $(O)/user/libgui.so
target-user-wallpaperd-selftest += $(O)/user/libconf.so

$(O)/user/wallpaperd-selftest.elf: $(target-user-wallpaperd-selftest)
