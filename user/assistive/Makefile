ifeq ($(TEST_FIXTURES),1)
target-flags-user-assistive-main.c.o += -DASSISTIVE_TEST_TRACE
target-flags-user-assistive-consumer.c.o += -DASSISTIVE_TEST_TRACE
endif
target-user-assistive += $(O)/user/assistive/main.c.o
target-user-assistive += $(O)/user/assistive/consumer.c.o
target-user-assistive += $(O)/user/libgui.so
target-user-assistive += $(O)/user/liblvgl.so

$(O)/user/assistive.elf: $(target-user-assistive)

target-user-assistive-selftest += $(O)/user/assistive/tests/selftest.c.o
target-user-assistive-selftest += $(O)/user/gui/tests/window-fake.c.o
target-user-assistive-selftest += $(O)/user/assistive/consumer.c.o
target-user-assistive-selftest += $(O)/user/libgui.so
target-user-assistive-selftest += $(O)/user/liblvgl.so

$(O)/user/assistive-selftest.elf: $(target-user-assistive-selftest)

assistive-selftest: $(O)/user/assistive-selftest.elf
.PHONY: assistive-selftest
