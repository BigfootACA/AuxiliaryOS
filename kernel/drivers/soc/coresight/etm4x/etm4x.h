/* SPDX-License-Identifier: GPL-2.0-only */

#ifndef KERNEL_DRIVERS_SOC_CORESIGHT_ETM4X_H
#define KERNEL_DRIVERS_SOC_CORESIGHT_ETM4X_H

#define TAG "coresight-etm4x"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/task/task.h>
#include<kernel/soc/cpu.h>
#include<kernel/time/timer.h>
#include<kernel/bus/amba.h>
#include<kernel/soc/coresight.h>
#include<platform.h>

#define TRCPRGCTLR 0x004U
#define TRCSTATR 0x00cU
#define TRCCONFIGR 0x010U
#define TRCAUXCTLR 0x018U
#define TRCEVENTCTL0R 0x020U
#define TRCEVENTCTL1R 0x024U
#define TRCSTALLCTLR 0x02cU
#define TRCTSCTLR 0x030U
#define TRCSYNCPR 0x034U
#define TRCCCCTLR 0x038U
#define TRCBBCTLR 0x03cU
#define TRCTRACEIDR 0x040U
#define TRCVICTLR 0x080U
#define TRCVIIECTLR 0x084U
#define TRCVISSCTLR 0x088U
#define TRCOSLAR 0x300U
#define TRCPDCR 0x310U
#define TRCIDR3 0x1ecU
#define TRCCLAIMSET 0xfa0U
#define TRCCLAIMCLR 0xfa4U
#define TRCDEVARCH 0xfbcU

#define TRCSTATR_IDLE BIT(0)
#define TRCSTATR_PMSTABLE BIT(1)
#define TRCPDCR_POWERUP BIT(3)
#define TRCVICTLR_ALWAYS_ON 0x1U
#define TRCVICTLR_STARTED BIT(9)
#define ETM4_DEVARCH 0x47704a13U
#define ETE_DEVARCH 0x47705a13U
#define ETM4_DEVARCH_MASK 0xfff0ffffU
#define ETM4_DEVTYPE 0x13U
#define ETM4_WORK_TIMEOUT_MS 1000U
#define ETM4_CPU_COUNT (PAGE_SIZE/sizeof(cpu*))
#define ETM4_ID_COUNT 20U

typedef enum etm4_access_type{
	ETM4_ACCESS_MMIO,
	ETM4_ACCESS_SYSREG,
	ETM4_ACCESS_ETE,
}etm4_access_type;

typedef struct coresight_etm4_match{
	etm4_access_type access;
}coresight_etm4_match;

typedef struct coresight_etm4{
	device*dev;
	amba_device amba;
	coresight_device*csdev;
	cpu*processor;
	spinlock lock;
	unsigned trace_id;
	unsigned enable_refs;
	uint32_t idr3;
	etm4_access_type access;
	bool skip_power_up;
	bool amba_ready;
	bool trace_id_ready;
	bool identified;
	volatile bool faulted;
}coresight_etm4;

typedef struct etm4_work_request{
	coresight_etm4*etm;
	volatile int result;
	volatile bool done;
	bool cancelled;
	bool enable;
	bool pending;
}etm4_work_request;

extern spinlock etm4_work_lock;
extern etm4_work_request etm4_work[ETM4_CPU_COUNT];
extern const amba_id etm4_ids[ETM4_ID_COUNT];
extern uint32_t etm4_read(coresight_etm4*etm,unsigned offset);
extern void etm4_write(coresight_etm4*etm,unsigned offset,uint32_t value);
extern void etm4_unlock(coresight_etm4*etm);
extern void etm4_lock(coresight_etm4*etm);
extern bool etm4_property(device*dev,const char*name);
extern int etm4_run_on_cpu(coresight_etm4*etm,bool enable);
extern int etm4_source_enable(coresight_device*csdev);

#endif
