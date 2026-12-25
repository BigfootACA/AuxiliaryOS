target-user-imaged-core += $(O)/user/imaged/cache.c.o
target-user-imaged-core += $(O)/user/imaged/server.c.o

target-user-imaged += $(O)/user/imaged/main.c.o
target-user-imaged += $(target-user-imaged-core)
target-user-imaged += $(O)/user/libgui.so
target-user-imaged += $(O)/user/liblvgl.so

$(O)/user/imaged.elf: $(target-user-imaged)

target-user-imaged-selftest += $(O)/user/imaged/tests/selftest.c.o
target-user-imaged-selftest += $(O)/user/imaged/tests/fixtures.S.o
$(O)/user/imaged/tests/fixtures.S.o $(O)/user/ktests/obj/user/imaged/tests/fixtures.S.o: \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.png \
	$(TOPDIR)/user/imaged/tests/fixtures/animated.webp \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.jpg \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.bmp \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.gif \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.qoi \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.tga \
	$(TOPDIR)/user/imaged/tests/fixtures/red-blue.ppm
target-user-imaged-selftest += $(target-user-imaged-core)
target-user-imaged-selftest += $(O)/user/libgui.so
target-user-imaged-selftest += $(O)/user/liblvgl.so
