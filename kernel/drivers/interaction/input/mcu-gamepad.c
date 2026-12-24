/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Gamepad controls behind a microcontroller on a UART
 * (docs/design/uart-gamepad-mcu.md sections 5 and 7): a serdev driver of a
 * described serdev child, or of a live DT child, matching
 * "auxiliaryos,uart-gamepad-mcu". The MCU's power comes through the
 * pinctrl states of its power-node (or the child's own pinctrl); the only
 * frame ever written is the report configuration.
 */

#define TAG "mcu-gamepad"
#include<defines.h>
#include<errno.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/initdata.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/task/sync.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/firmware/machine-description.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/sync.h>
#include<kernel/task/task.h>
#include<kernel/task/workqueue.h>
#include<kernel/time/timer.h>
#include<kernel/tty/serdev.h>
#include"mcu-gamepad.h"
#include"mcu-gamepad-proto.h"

#define MCU_DEFAULT_BAUD 115200U
#define MCU_HELLO_WAIT_MS 2000U
#define MCU_SILENCE_MS 100U
#define MCU_WRITE_TIMEOUT_MS 200U
#define MCU_POWEROFF_FIRST_MS 1000U
#define MCU_POWEROFF_MAX_MS 60000U
#define MCU_DRAIN_MS 100U
#define MCU_STICK_NEUTRAL 2048
#define MCU_TRIGGER_NEUTRAL 4095

/* Button map bits, from the most significant, and the codes they report. */
static const uint16_t mcu_buttons[16]={
	BTN_EAST,BTN_SOUTH,BTN_WEST,BTN_NORTH,
	BTN_DPAD_RIGHT,BTN_DPAD_LEFT,BTN_DPAD_DOWN,BTN_DPAD_UP,
	KEY_BACK,BTN_MODE,BTN_THUMBR,BTN_THUMBL,
	BTN_START,BTN_SELECT,BTN_TR,BTN_TL,
};

/* ADC words in report order: L2, R2, left X/Y, right X/Y. */
static const uint16_t mcu_axes[6]={ABS_Z,ABS_RZ,ABS_X,ABS_Y,ABS_RX,ABS_RY};

/* The protocol's own layout: a trigger's value falls as it is pressed; stick signs are not yet measured. */
static const input_gamepad_axis mcu_layout_axes[6]={
	{ABS_X,INPUT_GAMEPAD_LEFT_X,INPUT_GAMEPAD_PRESSING_NONE,INPUT_GAMEPAD_SIGN_UNKNOWN},
	{ABS_Y,INPUT_GAMEPAD_LEFT_Y,INPUT_GAMEPAD_PRESSING_NONE,INPUT_GAMEPAD_SIGN_UNKNOWN},
	{ABS_RX,INPUT_GAMEPAD_RIGHT_X,INPUT_GAMEPAD_PRESSING_NONE,INPUT_GAMEPAD_SIGN_UNKNOWN},
	{ABS_RY,INPUT_GAMEPAD_RIGHT_Y,INPUT_GAMEPAD_PRESSING_NONE,INPUT_GAMEPAD_SIGN_UNKNOWN},
	{ABS_Z,INPUT_GAMEPAD_L2,INPUT_GAMEPAD_PRESSING_DECREASES,INPUT_GAMEPAD_SIGN_UNKNOWN},
	{ABS_RZ,INPUT_GAMEPAD_R2,INPUT_GAMEPAD_PRESSING_DECREASES,INPUT_GAMEPAD_SIGN_UNKNOWN},
};
static const input_gamepad_layout mcu_layout={
	.protocol="uart-gamepad-mcu/1",.axis_count=ARRAY_SIZE(mcu_layout_axes),.axes=mcu_layout_axes,
};


/*
 * Powers the MCU off for a client whose close or sleep failed. It is made at
 * probe, before anything can fail, and once handed on it outlives the device:
 * the client stays held, and its controller cannot be removed while the
 * client exists, so both stay valid until the last step puts the client.
 */
struct mcu_poweroff{
	struct serdev_device*serdev;
	struct serdev_controller*ctrl;
	device*host;
	of_node power;
	delayed_work work;
	unsigned retry_ms;
	bool closed,asleep;
	/* The client is put: what is left is to wake the gamepads that deferred on it. */
	bool released;
	unsigned rescans;
};

static void mcu_gamepad_report(void*ctx,const uint8_t data[MCU_REPORT_USED]);
static void mcu_gamepad_answer(void*ctx);
static void mcu_gamepad_configured(void*ctx);
static const mcu_proto_ops mcu_ops={
	.answer=mcu_gamepad_answer,.configured=mcu_gamepad_configured,.report=mcu_gamepad_report,
};

/* Every key released, every axis at its fixed neutral value, then a sync. It cannot fail (rx_lock). */
static void mcu_gamepad_quiesce_locked(mcu_gamepad*pad){
	if(!pad->input_registered)return;
	for(unsigned i=0;i<ARRAY_SIZE(mcu_buttons);i++)input_report_key(&pad->input,mcu_buttons[i],false);
	input_report_abs(&pad->input,ABS_X,MCU_STICK_NEUTRAL);
	input_report_abs(&pad->input,ABS_Y,MCU_STICK_NEUTRAL);
	input_report_abs(&pad->input,ABS_RX,MCU_STICK_NEUTRAL);
	input_report_abs(&pad->input,ABS_RY,MCU_STICK_NEUTRAL);
	input_report_abs(&pad->input,ABS_Z,MCU_TRIGGER_NEUTRAL);
	input_report_abs(&pad->input,ABS_RZ,MCU_TRIGGER_NEUTRAL);
	input_sync(&pad->input);
}

/*
 * Quiet: nothing is reported, parsed or answered from here on, and the pad
 * is quiesced in the same step, so no report can follow the quiesce.
 */
static void mcu_gamepad_go_quiet(mcu_gamepad*pad){
	mutex_lock_uninterruptible(&pad->rx_lock);
	pad->quiet=true;
	mcu_gamepad_quiesce_locked(pad);
	pad->configured=false;
	mutex_unlock(&pad->rx_lock);
}

void mcu_gamepad_quiesce(mcu_gamepad*pad){
	mutex_lock_uninterruptible(&pad->rx_lock);
	mcu_gamepad_quiesce_locked(pad);
	mutex_unlock(&pad->rx_lock);
}

/* The protocol's callbacks run in mcu_gamepad_receive(), under rx_lock, in process context. */
static void mcu_gamepad_report(void*ctx,const uint8_t data[MCU_REPORT_USED]){
	mcu_gamepad*pad=ctx;
	mcu_report report;
	if(!pad->input_registered)return;
	mcu_report_decode(data,&report);
	for(unsigned bit=0;bit<16;bit++)
		input_report_key(&pad->input,mcu_buttons[bit],!!(report.buttons&(0x8000U>>bit)));
	for(unsigned axis=0;axis<6;axis++)input_report_abs(&pad->input,mcu_axes[axis],report.adc[axis]);
	input_sync(&pad->input);
	pad->reports++;
}

/*
 * Hellos are answered from one work item: a write may block. Quiet stops
 * any answer that has not started; one already past its check may still be
 * written, which reports nothing.
 */
static void mcu_gamepad_answer(void*ctx){
	mcu_gamepad*pad=ctx;
	pad->hellos++;
	complete_all(&pad->hello);
	(void)schedule_work(&pad->answer_work);
}

static void mcu_gamepad_configured(void*ctx){(void)ctx;}

static void mcu_gamepad_answer_work(work_struct*work){
	mcu_gamepad*pad=container_of(work,mcu_gamepad,answer_work);
	uint8_t frame[MCU_REPORT_CONFIG_FRAME];
	mutex_lock_uninterruptible(&pad->rx_lock);
	bool quiet=pad->quiet;
	size_t length=quiet?0:mcu_build_report_config(&pad->proto,frame);
	mutex_unlock(&pad->rx_lock);
	if(quiet)return;
	ssize_t written=serdev_device_write(pad->serdev,frame,length,MCU_WRITE_TIMEOUT_MS);
	if(written!=(ssize_t)length)dev_warn(pad->dev,"report configuration not written: %zd",written);
}

/* 100 ms without a valid frame while configured: quiesce, and the MCU is unconfigured. */
static void mcu_gamepad_silence_work(work_struct*work){
	delayed_work*delayed=container_of(work,delayed_work,work);
	mcu_gamepad*pad=container_of(delayed,mcu_gamepad,silence);
	mutex_lock_uninterruptible(&pad->rx_lock);
	if(pad->configured&&!pad->quiet){
		mcu_gamepad_quiesce_locked(pad);
		pad->configured=false;
		pad->proto.configured=false;
		pad->silences++;
	}
	mutex_unlock(&pad->rx_lock);
}

/*
 * The controller calls this in process context (serdev core holds its
 * receive mutex). rx_lock is a mutex: nothing here runs with interrupts off,
 * and nothing that holds rx_lock waits for this path.
 */
static size_t mcu_gamepad_receive(struct serdev_device*serdev,const uint8_t*data,size_t count){
	mcu_gamepad*pad=serdev_device_get_drvdata(serdev);
	uint64_t now=timer_read_milliseconds();
	mutex_lock_uninterruptible(&pad->rx_lock);
	if(pad->quiet){
		mutex_unlock(&pad->rx_lock);
		return count;
	}
	uint64_t before=pad->reports;
	unsigned bad=mcu_proto_feed(&pad->proto,data,count,now,&mcu_ops,pad);
	/* A hello after configuration unconfigures, answered or rate-limited alike. */
	pad->configured=pad->proto.configured;
	uint64_t total=pad->proto.parser.bad;
	if(pad->reports!=before&&pad->configured)(void)mod_delayed_work(system_wq,&pad->silence,MCU_SILENCE_MS);
	mutex_unlock(&pad->rx_lock);
	/* Bad frames are logged at most once per 1024: the first, then each 1024th. */
	if(bad&&(total==bad||(total-bad)/1024U!=total/1024U))
		dev_warn(pad->dev,"%llu bad frames dropped",(unsigned long long)total);
	return count;
}

static const struct serdev_device_ops mcu_client_ops={.receive_buf=mcu_gamepad_receive};

#ifdef CONFIG_FULL_SELFTEST
/* Selftest only: bytes as the controller hands them over, past serdev core's own gate. */
size_t mcu_gamepad_test_receive(mcu_gamepad*pad,const uint8_t*data,size_t count){
	return pad->serdev?mcu_gamepad_receive(pad->serdev,data,count):0;
}
#endif

/* The node whose pinctrl powers the MCU: the description's power-node, or a live child's own. */
static int mcu_gamepad_power_node(mcu_gamepad*pad){
	device*dev=pad->dev;
	if(machine_description_is_described(&dev->of)){
		int r=machine_description_ref(&dev->of,"power-node",&pad->power);
		if(r)return r==ENOENT?ENODEV:r;
	}else pad->power=dev->of;
	fdt tree=of_node_get_fdt(&pad->power);
	if(!tree||pad->power.node<0)return ENODEV;
	/* Both states, before anything is touched. */
	if(fdt_stringlist_search(tree,pad->power.node,"pinctrl-names","default")<0||
		fdt_stringlist_search(tree,pad->power.node,"pinctrl-names","sleep")<0)return ENODEV;
	return 0;
}

static int mcu_gamepad_select(mcu_gamepad*pad,device*consumer,const char*state){
	return pinctrl_select_state_from_node(consumer,&pad->power,state);
}

/* Default; any failure, a deferral included, may have applied part of it, so sleep follows. */
static int mcu_gamepad_power_on(mcu_gamepad*pad){
	int r=mcu_gamepad_select(pad,pad->dev,"default");
	if(r)(void)mcu_gamepad_select(pad,pad->dev,"sleep");
	return r;
}

static int mcu_gamepad_register_input(mcu_gamepad*pad){
	input_dev*in=&pad->input;
	int r=0;
	memzero(in,sizeof(*in));
	in->name="MCU gamepad";
	in->phys=pad->dev->id;
	in->dev=pad->dev;
	in->kind=INPUT_DEVICE_GAMEPAD;
	in->id.bustype=BUS_HOST;
	in->gamepad_layout=&mcu_layout;
	for(unsigned i=0;i<ARRAY_SIZE(mcu_buttons)&&!r;i++)r=input_set_capability(in,EV_KEY,mcu_buttons[i]);
	for(unsigned i=0;i<ARRAY_SIZE(mcu_axes)&&!r;i++){
		bool trigger=mcu_axes[i]==ABS_Z||mcu_axes[i]==ABS_RZ;
		r=input_set_abs_params(in,mcu_axes[i],0,MCU_ADC_MAX,8,trigger?0:64,0);
	}
	if(!r)r=input_register_device(in);
	if(!r)pad->input_registered=true;
	return r;
}

/* Opens the client and configures the UART, then waits for the hello (probe steps 4 and 5). */
static int mcu_gamepad_start(mcu_gamepad*pad){
	int r;
	completion_reinit(&pad->hello);
	mutex_lock_uninterruptible(&pad->rx_lock);
	pad->quiet=false;
	mutex_unlock(&pad->rx_lock);
	if((r=serdev_device_open(pad->serdev)))return r;
	pad->opened=true;
	if(!serdev_device_set_baudrate(pad->serdev,pad->baud))return errno?:EIO;
	r=serdev_device_set_flow_control(pad->serdev,false);
	if(r&&r!=ENOTSUP)return r;
	if(wait_for_completion_timeout(&pad->hello,MCU_HELLO_WAIT_MS)){
		dev_warn(pad->dev,"no hello from the MCU within %u ms",MCU_HELLO_WAIT_MS);
		return ETIMEDOUT;
	}
	return 0;
}

static const driver mcu_gamepad_driver;

/* Power-offs that finished: a probe that met a held client retries when this moved meanwhile. */
static uint64_t mcu_poweroffs_done;

#define MCU_RESCAN_MS 20U
#define MCU_RESCANS 250U

/*
 * Wakes the gamepads under the UART that deferred on the held client. One
 * still probing may defer only after a pass: while any is, it looks again,
 * every 20 ms for at most 5 s.
 */
static bool mcu_poweroff_rescan(mcu_poweroff*off){
	size_t probing=0;
	(void)device_probe_deferred_children(off->host,&mcu_gamepad_driver,&probing);
	if(!probing||off->rescans++>=MCU_RESCANS)return false;
	(void)schedule_delayed_work(&off->work,MCU_RESCAN_MS);
	return true;
}

#ifdef CONFIG_FULL_SELFTEST
static bool test_fail_alloc,test_wait_poweroff,test_wait_after_check;
void mcu_gamepad_test_fail_alloc(bool fail){__atomic_store_n(&test_fail_alloc,fail,__ATOMIC_RELEASE);}
void mcu_gamepad_test_wait_poweroff(bool wait){__atomic_store_n(&test_wait_poweroff,wait,__ATOMIC_RELEASE);}
void mcu_gamepad_test_wait_after_check(bool wait){__atomic_store_n(&test_wait_after_check,wait,__ATOMIC_RELEASE);}
#endif

static void mcu_poweroff_work(work_struct*work){
	delayed_work*delayed=container_of(work,delayed_work,work);
	mcu_poweroff*off=container_of(delayed,mcu_poweroff,work);
	int r=0;
	if(off->released){
		if(!mcu_poweroff_rescan(off))free(off);
		return;
	}
	/*
	 * The client is held, so it stays the controller's until this puts it.
	 * Should anything have released it anyway, it is not touched again.
	 */
	if(__atomic_load_n(&off->ctrl->serdev,__ATOMIC_ACQUIRE)!=off->serdev){
		log_error("the held gamepad client was released by someone else; its power-off stops");
		free(off);
		return;
	}
	/* Each step not yet done, in order: close (with the drain), then sleep; the put once both succeeded. */
	if(!off->closed){
		(void)serdev_device_wait_until_sent(off->serdev,MCU_DRAIN_MS);
		if(!(r=serdev_device_close(off->serdev)))off->closed=true;
	}
	if(!r&&!off->asleep){
		if(!(r=pinctrl_select_state_from_node(&off->serdev->dev,&off->power,"sleep")))off->asleep=true;
	}
	if(!r&&!(r=serdev_device_put(off->serdev))){
		off->released=true;
		off->serdev=NULL;
		__atomic_add_fetch(&mcu_poweroffs_done,1,__ATOMIC_ACQ_REL);
		/* A gamepad that deferred while its UART was held probes again now, and nothing else. */
		if(!mcu_poweroff_rescan(off))free(off);
		return;
	}
	log_warn("powering the gamepad MCU off: %s; retrying in %u ms",strerror(r),off->retry_ms);
	(void)schedule_delayed_work(&off->work,off->retry_ms);
	off->retry_ms=MIN(off->retry_ms*2U,MCU_POWEROFF_MAX_MS);
}

/*
 * Remove, and every failure path after probe step 3, in this order: quiet
 * and quiesce, close, cancel the work item and the timer, unregister the
 * input device, sleep, put. A failing close or sleep hands the client to
 * the power-off made at probe, which retries with backoff and owns it.
 */
static void mcu_gamepad_stop(mcu_gamepad*pad){
	int closed=0,slept;
	mcu_gamepad_go_quiet(pad);
	if(pad->opened&&!(closed=serdev_device_close(pad->serdev)))pad->opened=false;
	(void)cancel_work_sync(&pad->answer_work);
	(void)cancel_delayed_work_sync(&pad->silence);
	if(pad->input_registered){
		(void)input_unregister_device(&pad->input);
		pad->input_registered=false;
	}
	slept=mcu_gamepad_select(pad,pad->dev,"sleep");
	if(pad->serdev&&!closed&&!slept&&!serdev_device_put(pad->serdev))pad->serdev=NULL;
	if(!pad->serdev){
		free(pad->off);
		pad->off=NULL;
		return;
	}
	/* Until sleep applies the UART stays held, so no tty can appear while the MCU may have power. */
	mcu_poweroff*off=pad->off;
	pad->off=NULL;
	*off=(mcu_poweroff){.serdev=pad->serdev,.ctrl=pad->serdev->ctrl,.host=pad->dev->parent,.power=pad->power,
		.retry_ms=MCU_POWEROFF_FIRST_MS,.closed=!closed&&!pad->opened,.asleep=!slept};
	INIT_DELAYED_WORK(&off->work,mcu_poweroff_work);
	serdev_device_hold(pad->serdev);
	(void)schedule_delayed_work(&off->work,MCU_POWEROFF_FIRST_MS);
	dev_warn(pad->dev,"MCU power-off left to a retry: close %s, sleep %s",
		closed?strerror(closed):"done",slept?strerror(slept):"done");
	pad->serdev=NULL;
}

/* Every probe attempt starts from a fully reset state, so a retry behaves like a first probe. */
static void mcu_gamepad_reset(mcu_gamepad*pad,device*dev){
	memzero(pad,sizeof(*pad));
	pad->dev=dev;
	mutex_init(&pad->rx_lock,"mcu-gamepad-rx");
	mcu_proto_reset(&pad->proto);
	completion_init(&pad->hello,"mcu-gamepad-hello");
	INIT_WORK(&pad->answer_work,mcu_gamepad_answer_work);
	INIT_DELAYED_WORK(&pad->silence,mcu_gamepad_silence_work);
}

static int mcu_gamepad_probe_once(device*dev,bool*retry){
	mcu_gamepad*pad=dev->data;
	uint32_t baud=MCU_DEFAULT_BAUD;
	int r;
	*retry=false;
	mcu_gamepad_reset(pad,dev);
	/* Step 1: the power node with both states, or the probe fails before anything is touched. */
	if((r=mcu_gamepad_power_node(pad))){
		dev_err(dev,"no power node with default and sleep states: %s",strerror(r));
		return r;
	}
	/* The power-off is made now, so a failure later never leaves a client without an owner. */
	bool fail=false;
#ifdef CONFIG_FULL_SELFTEST
	fail=__atomic_load_n(&test_fail_alloc,__ATOMIC_ACQUIRE);
#endif
	if(fail||!(pad->off=zalloc(sizeof(*pad->off))))return ENOMEM;
	(void)of_read_u32(&dev->of,"max-speed",&baud);
	pad->baud=baud;
	/* Step 2: default; a partial default is put back to sleep. */
	if((r=mcu_gamepad_power_on(pad))){
		free(pad->off);
		pad->off=NULL;
		return r;
	}
	/* Step 3: the input device. */
	if((r=mcu_gamepad_register_input(pad))){
		mcu_gamepad_stop(pad);
		return r;
	}
	/*
	 * Step 4: the client. No controller yet is a deferral; so is a client
	 * still held, by an earlier power-off, which probes this device again
	 * once it is done.
	 */
	uint64_t seen=__atomic_load_n(&mcu_poweroffs_done,__ATOMIC_ACQUIRE);
	if(!(pad->serdev=serdev_device_get(dev))){
		bool busy=errno==EBUSY;
		r=busy?EPROBE_DEFER:errno?:EPROBE_DEFER;
#ifdef CONFIG_FULL_SELFTEST
		/* Selftest only: hold this probe in the window until a power-off finishes. */
		for(unsigned i=0;busy&&__atomic_load_n(&test_wait_poweroff,__ATOMIC_ACQUIRE)&&i<600U&&
			__atomic_load_n(&mcu_poweroffs_done,__ATOMIC_ACQUIRE)==seen;i++)task_msleep(5);
#endif
		mcu_gamepad_stop(pad);
		/*
		 * A power-off that finished meanwhile already looked for deferred
		 * gamepads, and this one was still probing: it tries again itself.
		 */
		*retry=busy&&__atomic_load_n(&mcu_poweroffs_done,__ATOMIC_ACQUIRE)!=seen;
#ifdef CONFIG_FULL_SELFTEST
		/* Selftest only: the other order, the power-off finishing after this check. */
		for(unsigned i=0;busy&&!*retry&&__atomic_load_n(&test_wait_after_check,__ATOMIC_ACQUIRE)&&i<600U&&
			__atomic_load_n(&mcu_poweroffs_done,__ATOMIC_ACQUIRE)==seen;i++)task_msleep(5);
#endif
		return r;
	}
	serdev_device_set_drvdata(pad->serdev,pad);
	serdev_device_set_client_ops(pad->serdev,&mcu_client_ops);
	/* Step 5: the hello; none fails the probe through the remove path. */
	if((r=mcu_gamepad_start(pad))){
		mcu_gamepad_stop(pad);
		return r;
	}
	dev_info(dev,"MCU gamepad at %u baud",pad->baud);
	return 0;
}

static int mcu_gamepad_probe(device*dev){
	bool retry;
	int r;
	if(!dev->data)return EINVAL;
	for(unsigned attempt=0;;attempt++){
		r=mcu_gamepad_probe_once(dev,&retry);
		if(!retry||attempt>=2)return r;
	}
}

static int mcu_gamepad_remove(device*dev){
	mcu_gamepad*pad=dev->data;
	if(pad)mcu_gamepad_stop(pad);
	return 0;
}

/*
 * AuxOS has no system suspend yet; these are written now and tested. Each
 * either succeeds or leaves the MCU asleep with the UART closed, or with a
 * close still to retry, which the next resume does first.
 */
int mcu_gamepad_suspend(mcu_gamepad*pad){
	int r=0;
	mcu_gamepad_go_quiet(pad);
	(void)cancel_delayed_work_sync(&pad->silence);
	(void)cancel_work_sync(&pad->answer_work);
	/* The UART loses its state when unpowered. */
	if(pad->opened){
		if(!(r=serdev_device_close(pad->serdev)))pad->opened=false;
		else pad->close_pending=true;
	}
	int s=mcu_gamepad_select(pad,pad->dev,"sleep");
	pad->sleep_pending=s!=0;
	mutex_lock_uninterruptible(&pad->rx_lock);
	mcu_proto_reset(&pad->proto);
	mutex_unlock(&pad->rx_lock);
	return r?:s;
}

/* Probe steps 2, 4 and 5: default, reopen and reconfigure the UART, wait for the hello. */
int mcu_gamepad_resume(mcu_gamepad*pad){
	int r;
	if(pad->close_pending){
		if((r=serdev_device_close(pad->serdev))){
			/* Still closing: whatever else happens, the MCU is to be asleep. */
			if(pad->sleep_pending&&!mcu_gamepad_select(pad,pad->dev,"sleep"))pad->sleep_pending=false;
			return r;
		}
		pad->close_pending=false;
		pad->opened=false;
	}
	if((r=mcu_gamepad_power_on(pad)))return r;
	pad->sleep_pending=false;
	if(!(r=mcu_gamepad_start(pad)))return 0;
	/* Undone: quiet, closed, asleep, ready for the next resume. */
	mcu_gamepad_go_quiet(pad);
	(void)cancel_work_sync(&pad->answer_work);
	(void)cancel_delayed_work_sync(&pad->silence);
	if(pad->opened){
		if(!serdev_device_close(pad->serdev))pad->opened=false;
		else pad->close_pending=true;
	}
	pad->sleep_pending=mcu_gamepad_select(pad,pad->dev,"sleep")!=0;
	return r;
}

static const of_match mcu_gamepad_matches[]={
	{.compatible="auxiliaryos,uart-gamepad-mcu"},
	{.compatible=NULL},
};

extern const struct driver_acpi_ops mcu_gamepad_acpi;
static const driver mcu_gamepad_driver={
	.id="mcu-gamepad",.name="UART gamepad microcontroller",.type=DRIVER_GENERIC,
	.data_size=sizeof(mcu_gamepad),.of=(of_match*)mcu_gamepad_matches,
	.probe=mcu_gamepad_probe,.remove=mcu_gamepad_remove,
	.acpi=&mcu_gamepad_acpi,
};

REGISTER_DRIVER(mcu_gamepad_driver);
