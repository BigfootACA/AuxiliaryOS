#ifndef _KERNEL_REBOOT_H
#define _KERNEL_REBOOT_H
#ifdef __cplusplus
extern "C"{
#endif
#define REBOOT_PRIO_EARLY  0x0000000000000000
#define REBOOT_PRIO_PRE    0x4000000000000000
#define REBOOT_PRIO_ACTION 0x8000000000000000
#define REBOOT_PRIO_POST   0xc000000000000000
#define REBOOT_PRIO_FIRMWARE (REBOOT_PRIO_ACTION+0xffffffffULL)
#define REBOOT_PRIO_FIRMWARE_FALLBACK (REBOOT_PRIO_FIRMWARE+1ULL)
#define REBOOT_NOTIFY_WATCHDOG_BACKSTOP (1U<<0)
typedef enum kern_reboot_mode kern_reboot_mode;
typedef struct kern_reboot_notify_data kern_reboot_notify_data;
typedef void(*kern_reboot_notify)(kern_reboot_notify_data*data);
enum kern_reboot_mode{
	REBOOT_REBOOT_COLD = 0x62ca8558903e4270ULL,
	REBOOT_REBOOT_WARM = 0x37f501a9a5243cbeULL,
	REBOOT_HALT        = 0xb32714e72192c18bULL,
	REBOOT_POWER_OFF   = 0x38c3fd17c39f0059ULL,
	REBOOT_SUSPEND     = 0xee73297e44058b6aULL,
	REBOOT_HIBERNATE   = 0x7f811e9963863ee4ULL,
	REBOOT_EXECUTE     = 0xdff5ba914b4b4db2ULL,
};
extern int kern_reboot(kern_reboot_mode mode);
/* Flush filesystem and delayed writeback state before an orderly shutdown. */
extern int kern_reboot_sync_filesystems(void);
extern int kern_restart_with_fallback(const char *reason, const char *fallback);
/* A firmware action reports whether a reversible suspend was accepted. */
extern void kern_reboot_suspend_result(int error);
#if defined(HAVE_bool)
extern bool kern_reboot_watchdog_enabled(void);
extern bool kern_reboot_watchdog_expired(void);
extern unsigned kern_reboot_watchdog_flags(kern_reboot_mode mode,bool expired,bool panicking);
/* Last-resort reset when no reboot action notifier ran. */
extern bool arch_reset_fallback_supported(void);
extern bool arch_reset_fallback(void);
#endif
#if defined(HAVE_size_t)
extern int kern_reboot_with(kern_reboot_mode mode,const void*arg,size_t len);
/* reboot_timeout= deadline: milliseconds left (0 when none), and cancel it. */
extern unsigned long long kern_reboot_timeout_remaining_ms(void);
extern int kern_reboot_timeout_cancel(void);
/* Moves a pending deadline to seconds after boot, which must still be ahead. */
extern int kern_reboot_timeout_set(unsigned seconds);
/* Selftests: a deadline with no worker behind it, only where none is pending; EBUSY otherwise. */
extern int kern_reboot_timeout_test_arm(unsigned seconds);
/* Selftests: register and unregister answer EBUSY, as once a reboot has begun. */
extern void kern_reboot_notify_test_freeze(bool frozen);
/* Test-only action suppression for non-destructive reboot-path checks. */
extern void kern_reboot_notify_test_no_action(bool no_action);
struct kern_reboot_notify_data{
	kern_reboot_mode mode;
	uint64_t priority;
	const void*arg;
	size_t len;
	/* Alternate name for restart-mode providers that lack the primary mapping. */
	const char *fallback;
	void*data;
	unsigned flags;
};
#define HAVE_kern_reboot_notify_data
#endif
#if defined(HAVE_uint64_t)
extern int kern_reboot_notify_register(uint64_t priority,kern_reboot_notify func,void*data);
extern int kern_reboot_notify_unregister(uint64_t priority,kern_reboot_notify func,void*data);
#endif
#ifdef __cplusplus
}
#endif
#endif
