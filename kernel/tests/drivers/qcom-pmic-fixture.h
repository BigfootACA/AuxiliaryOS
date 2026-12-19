/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_PMIC_FIXTURE_H
#define KERNEL_TESTS_DRIVERS_QCOM_PMIC_FIXTURE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/irq.h>
#include<kernel/core/driver.h>
#include<kernel/soc/spmi.h>

#define QCOM_PMIC_FIXTURE_SIDS  SPMI_MAX_SLAVE_ID
#define QCOM_PMIC_FIXTURE_EVENTS 256
#define QCOM_PMIC_FIXTURE_FAULTS 8

typedef enum qcom_pmic_fixture_event_type{
	QCOM_PMIC_FIXTURE_READ,
	QCOM_PMIC_FIXTURE_WRITE,
	QCOM_PMIC_FIXTURE_COMMAND,
}qcom_pmic_fixture_event_type;

typedef struct qcom_pmic_fixture_event{
	qcom_pmic_fixture_event_type type;
	uint8_t sid;
	uint8_t opcode;
	uint16_t address;
	size_t length;
}qcom_pmic_fixture_event;

typedef struct qcom_pmic_fixture_fault{
	bool used;
	bool any_sid;
	bool any_address;
	uint8_t sid;
	uint16_t address;
	int read_error;
	int write_error;
	int command_error;
}qcom_pmic_fixture_fault;

typedef struct qcom_pmic_fixture_chunk{
	uint8_t sid;
	uint16_t page;
	uint8_t data[16];
}qcom_pmic_fixture_chunk;

typedef struct qcom_pmic_fixture{
	fdt tree;
	device dev;
	spmi_controller controller;
	qcom_pmic_fixture_chunk*chunks;
	size_t chunk_count;
	size_t chunk_capacity;
	qcom_pmic_fixture_event events[QCOM_PMIC_FIXTURE_EVENTS];
	size_t event_count;
	qcom_pmic_fixture_fault faults[QCOM_PMIC_FIXTURE_FAULTS];
	bool registered;
}qcom_pmic_fixture;

int qcom_pmic_fixture_init(qcom_pmic_fixture*fixture,fdt tree,int node,const char*name);
int qcom_pmic_fixture_register(qcom_pmic_fixture*fixture);
int charger_fixture_pon(bool has_normal);
int qcom_pmic_fixture_unregister(qcom_pmic_fixture*fixture);
void qcom_pmic_fixture_clear_events(qcom_pmic_fixture*fixture);
int qcom_pmic_fixture_set_fault(
	qcom_pmic_fixture*fixture,int sid,int address,int read_error,
	int write_error,int command_error
);
int qcom_pmic_fixture_any_fault(
	qcom_pmic_fixture*fixture,int read_error,int write_error,int command_error
);
int qcom_pmic_fixture_fill(
	qcom_pmic_fixture*fixture,uint8_t sid,uint16_t address,
	const void*buffer,size_t length
);
int qcom_pmic_fixture_read(
	qcom_pmic_fixture*fixture,uint8_t sid,uint16_t address,
	void*buffer,size_t length
);
int qcom_pmic_fixture_bind(
	qcom_pmic_fixture*fixture,spmi_device*spmi,device*dev,
	of_node node,uint8_t sid
);

static inline uint8_t*qcom_pmic_fixture_mmio(size_t size){
	return zalloc(size);
}

static inline bool qcom_pmic_fixture_irq(irq_domain*domain,uint64_t hwirq){
	return irq_dispatch_domain(domain,hwirq,0);
}

#endif
