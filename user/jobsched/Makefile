target-user-jobsched-selftest += $(O)/user/jobsched/tests/selftest.c.o
target-user-jobsched-selftest += $(O)/user/jobsched/policy.c.o
target-flags-user-jobsched-policy.c.o += -DJOBSCHED_SELFTEST

$(O)/user/jobsched-selftest.elf: $(target-user-jobsched-selftest)

jobsched-selftest: $(O)/user/jobsched-selftest.elf
.PHONY: jobsched-selftest
