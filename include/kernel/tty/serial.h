#ifndef _KERNEL_DRIVER_SERIAL_H
#define _KERNEL_DRIVER_SERIAL_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/tty/serial-config.h>

typedef struct serial_driver serial_driver;
typedef struct serial_tty serial_tty;
#if defined(HAVE_bool)
typedef int(*serial_getc)(device*dev,bool nonblock,uint8_t*c);
typedef int(*serial_putc)(device*dev,bool nonblock,uint8_t c);
typedef size_t(*serial_read)(device*dev,bool nonblock,uint8_t*str,size_t len);
typedef ssize_t(*serial_write)(device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags);
/* Log callbacks may make bounded hardware progress and must not wait forever. */
typedef ssize_t(*serial_log_write)(device*dev,const char*str,size_t len);
typedef uint64_t(*serial_log_dropped)(device*dev);
typedef log_backend**(*serial_log_replay_slot)(device*dev);
typedef void(*serial_log_replay_wake_cb)(device*dev);
typedef int(*serial_data_rx_wait)(device*dev,bool nonblock);
typedef void(*serial_data_rx_cancel)(device*dev);
typedef int(*serial_data_tx_wait)(device*dev,bool nonblock);
typedef int(*serial_data_tx_drain)(device*dev);
/* Must be lock-free; called with the device lock held before a drain. */
typedef bool (*serial_data_tx_drain_ready)(device *dev);
typedef int(*serial_get_configuration)(device*dev,serial_configuration*configuration);
typedef int(*serial_set_configuration)(device*dev,const serial_configuration*requested,serial_configuration*actual);
typedef int(*serial_get_control)(device*dev,uint32_t*control);
typedef int(*serial_set_control)(device*dev,uint32_t control);
/* Hands the registers to another owner, or takes them back and reprograms
 * them; output written meanwhile is held and sent on return. */
typedef int(*serial_lend)(device*dev,bool lent);
/* While lent: whether the borrower may be driving the port. When it cannot,
 * output goes out as firmware's own console would, without reprogramming or
 * cancelling; while it can, output is held. */
typedef int(*serial_lent_active)(device*dev,bool active);

/* Expanded by the serial core before a driver write() is called. */
#define SERIAL_WRITE_ONLCR BIT(0)
#define SERIAL_TASK_WRITE_CONTEXT 1

#if defined(HAVE_driver)
struct serial_tty{
	const char*name_prefix;
	unsigned index;
	unsigned major;
	unsigned minor;
	unsigned count;
};

struct serial_driver{
	driver driver;
	serial_tty tty;
	serial_getc getc;
	serial_putc putc;
	serial_read read;
	serial_write write;
	/* Task-context writer serializes its own port and may sleep. */
	serial_write task_write;
	/* A panic-safe writer may only try locks and hardware progress. */
	serial_log_write log_write;
	bool log_write_panic_safe;
	serial_log_dropped log_dropped;
	serial_log_replay_slot log_replay_slot;
	serial_log_replay_wake_cb log_replay_wake;
	serial_data_rx_wait rx_wait;
	serial_data_rx_wait rx_event_wait;
	serial_data_rx_cancel rx_event_cancel;
	serial_data_tx_wait tx_wait;
	serial_data_tx_drain tx_drain;
	serial_data_tx_drain_ready tx_drain_ready;
	serial_get_configuration get_configuration;
	serial_set_configuration set_configuration;
	serial_get_control get_control;
	serial_set_control set_control;
	serial_lend lend;
	serial_lent_active lent_active;
};
#endif
#endif

#if defined(HAVE_log_level)
extern int serial_logger_register(device*dev,log_level level);
extern int serial_logger_register_locked(device*dev,log_level level);
extern int serial_logger_register_replay_locked(device*dev,log_level level);
#endif
extern int serial_logger_unregister(device*dev);
/* Caller pins backing; asynchronous console drains run without serial locks. */
extern int serial_call_drain(device*dev);
extern int serial_call_drain_locked(device*dev);
extern void serial_drain_all(void);
#ifdef CONFIG_FULL_SELFTEST
typedef struct serial_drain_test_hook{
	void(*callback)(device*dev,void*data);
	void*data;
	device*target;
}serial_drain_test_hook;
extern void serial_drain_test_set_hook(const serial_drain_test_hook*hook);
extern void serial_drain_test_remove_hook(void);
extern unsigned serial_drain_test_active(void);
#endif
/* Caller pins the device and driver backing; this helper takes no dev->lock, including during DEVICE_REMOVING. */
/* Cancellation only wakes RX waiters; drain them before reclaiming the backing. */
extern int serial_call_rx_cancel(device*dev);
/* Caller pins backing through these potentially sleeping, driver-serialized callbacks. */
extern int serial_call_get_configuration(device*dev,serial_configuration*configuration);
extern int serial_call_set_configuration(device*dev,const serial_configuration*requested,serial_configuration*actual);
extern int serial_call_get_control(device*dev,uint32_t*control);
extern int serial_call_set_control(device*dev,uint32_t control);
#if defined(HAVE_bool)
#if defined(HAVE_uint8_t)
/* A blocking wait requires a caller-owned device/backing pin through cancellation and drain. */
extern int serial_call_rx_event_wait(device*dev,bool nonblock);
extern int serial_call_getc(device*dev,bool nonblock,uint8_t*c);
extern int serial_call_getc_locked(device*dev,bool nonblock,uint8_t*c);
extern int serial_call_putc(device*dev,bool nonblock,uint8_t c);
extern int serial_call_putc_locked(device*dev,bool nonblock,uint8_t c);
#endif
#if defined(HAVE_ssize_t)
#if defined(HAVE_size_t)
extern ssize_t serial_call_read(device*dev,bool nonblock,uint8_t*str,size_t len);
extern ssize_t serial_call_read_locked(device*dev,bool nonblock,uint8_t*str,size_t len);
extern ssize_t serial_call_write(device*dev,bool nonblock,uint8_t*str,size_t len);
extern ssize_t serial_call_write_locked(device*dev,bool nonblock,uint8_t*str,size_t len);
/* Caller pins device backing; task_write executes without serial spinlocks. */
extern ssize_t serial_call_write_flags(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
);
extern ssize_t serial_call_write_flags_locked(
	device*dev,bool nonblock,uint8_t*str,size_t len,uint32_t flags
);
#endif
extern ssize_t serial_print(device*dev,const char*str);
extern ssize_t serial_print_locked(device*dev,const char*str);
extern ssize_t serial_print_first(const char*str);
extern bool ramoops_write_atomic(const char*str,size_t len);
#if defined(cdecl_attr_printf)
extern ssize_t serial_printf(device*dev,const char*fmt,...) cdecl_attr_printf(2,3);
#endif
#endif
#endif
#endif
