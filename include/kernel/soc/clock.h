#ifndef _KERNEL_DRIVER_CLOCK_H
#define _KERNEL_DRIVER_CLOCK_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct clock_driver clock_driver;
typedef struct clk clk;
typedef struct clk_hw clk_hw;
typedef struct clk_ops clk_ops;
typedef struct clk_provider clk_provider;
typedef struct clk_fixed_rate clk_fixed_rate;
typedef struct clk_fixed_factor clk_fixed_factor;
typedef struct clk_gate clk_gate;
typedef struct clk_divider clk_divider;
typedef struct clk_mux clk_mux;

#define CLK_SET_RATE_PARENT BIT(0)
#define CLK_DIVIDER_ONE_BASED BIT(1)
#define CLK_DIVIDER_POWER_OF_TWO BIT(2)
#define CLK_GATE_SET_TO_DISABLE BIT(3)
#define CLK_IS_CRITICAL BIT(12)

#if defined(HAVE_bool)&&defined(HAVE_device)&&defined(HAVE_uint64_t)
typedef int(*clock_enable)(device*dev,uint64_t id);
typedef int(*clock_disable)(device*dev,uint64_t id);
typedef int(*clock_get_rate)(device*dev,uint64_t id,uint64_t*out);
typedef int(*clock_set_rate)(device*dev,uint64_t id,uint64_t in);
typedef const char*(*clock_get_name)(device*dev,uint64_t id);
typedef int(*clock_lookup)(device*dev,const char*name,uint64_t*id);

#if defined(HAVE_driver)
struct clock_driver{
	driver driver;
	clock_enable enable;
	clock_disable disable;
	clock_get_rate get_rate;
	clock_set_rate set_rate;
	clock_get_name get_name;
	clock_lookup lookup;
};
#define HAVE_clock_driver
#endif

struct clk_ops{
	int(*prepare)(clk_hw*hw);
	void(*unprepare)(clk_hw*hw);
	int(*enable)(clk_hw*hw);
	void(*disable)(clk_hw*hw);
	int(*is_enabled)(clk_hw*hw);
	int (*is_quiesced)(clk_hw *hw, bool *quiesced);
	uint64_t(*recalc_rate)(clk_hw*hw,uint64_t parent_rate);
	int64_t(*round_rate)(clk_hw*hw,uint64_t rate,uint64_t*parent_rate);
	int(*set_rate)(clk_hw*hw,uint64_t rate,uint64_t parent_rate);
	int(*get_phase)(clk_hw*hw);
	int(*set_phase)(clk_hw*hw,int degrees);
	unsigned(*get_parent)(clk_hw*hw);
	int(*set_parent)(clk_hw*hw,unsigned index);
	int (*resolve_parent)(clk_hw *hw, unsigned int index, clk_hw **parent);
	int(*disable_checked)(clk_hw*hw);
};

struct clk_hw{
	const char*name;
	const clk_ops*ops;
	clk_hw**parents;
	unsigned num_parents;
	unsigned flags;
	unsigned int prepare_count;
	unsigned int enable_count;
	unsigned int boot_handoff_count;
	uint64_t state_generation;
	bool transition_pending;
	bool transition_enable;
	bool transition_disable_pending;
	bool transition_unprepare_pending;
	bool transition_disable_warned;
	bool transition_unprepare_warned;
	void*transition_owner; /* task that owns the transition */
	clk_provider*provider;
	/* Published ipcbus object, owned by the common clock core. */
	void*ipcbus;
	clk_hw*next;
	clk_hw*parent_storage;
	void*private;
};

struct clk{
	clk_hw*hw;
	device*consumer;
	clk*next;
	unsigned int prepare_count;
	unsigned int enable_count;
	bool enable_failed;
};

typedef clk_hw*(*clk_provider_xlate)(clk_provider*provider,const uint32_t*args,unsigned count);
struct clk_provider{
	device*dev;
	void*of_fdt;
	int of_node;
	clk_hw**clocks;
	unsigned num_clocks;
	unsigned clock_cells;
	clk_provider_xlate xlate;
	clk_provider*next;
	bool registered;
	bool configuring;
	bool of_node_valid;
};

/* Static adapters are used only when "clocks" is absent; count returns -ENOENT for unrelated nodes. */
struct clk_firmware_binding{
	int(*count)(of_node*node);
	int(*resolve)(of_node*node,const char*name,unsigned index,of_phandle_args*args);
	struct clk_firmware_binding*next;
};

extern int clk_firmware_binding_register(struct clk_firmware_binding*binding);

struct clk_fixed_rate{
	clk_hw hw;
	uint64_t rate;
};
struct clk_fixed_factor{
	clk_hw hw;
	uint32_t mult;
	uint32_t div;
};
struct clk_gate{
	clk_hw hw;
	volatile uint32_t*reg;
	uint8_t bit;
};
struct clk_divider{
	clk_hw hw;
	volatile uint32_t*reg;
	uint8_t shift;
	uint8_t width;
};
struct clk_mux{
	clk_hw hw;
	volatile uint32_t*reg;
	uint8_t shift;
	uint8_t width;
};

extern int clk_hw_register(clk_hw*hw);
extern uint64_t clk_hw_get_rate(clk_hw*hw);
extern int clk_boot_handoff_register(device *consumer);
extern int clk_boot_handoff_complete(device *consumer);
extern void clk_boot_handoff_cancel(device *consumer);
/* Release boot clock protection held by an earlier driver class. */
extern void clk_boot_handoff_cancel_type(driver_type type);
extern int clk_provider_boot_handoff(clk_provider *provider);
extern void clk_provider_boot_handoff_abort(clk_provider *provider);
extern bool clk_hw_boot_protected(const clk_hw *hw);
extern int clk_hw_unregister(clk_hw*hw);
extern int clk_hw_bulk_unregister(clk_hw*const*hws,size_t count);
extern clk_hw*clk_hw_get_by_name(const char*name);
extern int clk_provider_register(clk_provider*provider);
// counts providers that finished registering, for a lookup that failed to know when retrying can help
extern unsigned clk_provider_generation(void);
extern int clk_provider_unregister(clk_provider*provider);
extern clk_hw*clk_provider_simple_xlate(clk_provider*provider,const uint32_t*args,unsigned count);
extern clk*clk_get(device*consumer,const char*id);
extern clk*clk_get_by_name(device*consumer,const char*name);
extern clk*clk_get_index(device*consumer,unsigned index);
extern int clk_get_count(device*consumer);
extern int clk_get_args(of_node*node,const char*name,unsigned index,of_phandle_args*args);
extern clk*clk_get_optional(device*consumer,const char*id);
extern clk*clk_get_from_node(device*consumer,of_node*node,const char*id);
extern clk*clk_get_index_from_node(device*consumer,of_node*node,unsigned index);
extern clk*clk_get_optional_from_node(device*consumer,of_node*node,const char*id);
extern int clk_set_defaults(device*dev,bool clk_supplier);
extern void clk_put(clk*clock);
extern int clk_prepare(clk*clock);
extern void clk_unprepare(clk*clock);
extern int clk_enable(clk*clock);
extern void clk_disable(clk*clock);
extern int clk_prepare_enable(clk*clock);
extern void clk_disable_unprepare(clk*clock);
extern int clk_disable_unprepare_checked(clk*clock);
extern int clk_is_enabled(clk*clock);
/* Zero means a valid result in *quiesced; errors leave it false.
 * The caller serializes clock ownership and rate/gate changes.
 */
extern int clk_is_quiesced(clk *clock, bool *quiesced);
extern uint64_t clk_get_rate(clk*clock);
extern int64_t clk_round_rate(clk*clock,uint64_t rate);
extern int clk_set_rate(clk*clock,uint64_t rate);
extern int clk_get_phase(clk*clock);
extern int clk_set_phase(clk*clock,int degrees);
extern clk_hw*clk_get_parent(clk*clock);
extern int clk_set_parent(clk*clock,clk_hw*parent);
extern void*clk_get_private(clk*clock);
extern clk_hw*clk_fixed_rate_init(clk_fixed_rate*fixed,const char*name,uint64_t rate);
extern clk_hw*clk_fixed_factor_init(clk_fixed_factor*factor,const char*name,clk_hw*parent,uint32_t mult,uint32_t div,unsigned flags);
extern clk_hw*clk_gate_init(clk_gate*gate,const char*name,clk_hw*parent,volatile uint32_t*reg,uint8_t bit,unsigned flags);
extern clk_hw*clk_divider_init(clk_divider*divider,const char*name,clk_hw*parent,volatile uint32_t*reg,uint8_t shift,uint8_t width,unsigned flags);
extern clk_hw*clk_mux_init(clk_mux*mux,const char*name,clk_hw**parents,unsigned num_parents,volatile uint32_t*reg,uint8_t shift,uint8_t width,unsigned flags);

extern int clock_call_enable(device*dev,uint64_t id);
extern int clock_call_enable_locked(device*dev,uint64_t id);
extern int clock_call_disable(device*dev,uint64_t id);
extern int clock_call_disable_locked(device*dev,uint64_t id);
extern int clock_call_get_rate(device*dev,uint64_t id,uint64_t*out);
extern int clock_call_get_rate_locked(device*dev,uint64_t id,uint64_t*out);
extern int clock_call_set_rate(device*dev,uint64_t id,uint64_t in);
extern int clock_call_set_rate_locked(device*dev,uint64_t id,uint64_t in);
#endif
#ifdef __cplusplus
}
#endif
#endif
