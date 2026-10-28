/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"../qcom-lpass-lpi/qcom-lpass-lpi.h"

int qcom_lpi_fixture(fdt tree,int node,of_match*match){
	lpi_pinctrl*p=zalloc(sizeof(*p));
	device dev={.id="lpi-fixture",.of={.fdt=&tree,.node=node}};
	uint64_t base,size;
	bool same;
	int r=ENOMEM;
	if(!p)return r;
	p->dev=&dev,p->variant=match->data;
	same=!!(p->variant->flags&LPI_FLAG_SLEW_RATE_SAME_REG);
	spinlock_init(&p->lock);
	if((r=of_address_to_resource(&dev.of,0,&base,&size)))goto done;
	if(!size||size>1024*1024){r=ERANGE;goto done;}
	p->size=size;
	if(!(p->base=zalloc(p->size))){r=ENOMEM;goto done;}
	if(same)p->slew_base=p->base,p->slew_size=p->size;
	else{
		if((r=of_address_to_resource(&dev.of,1,&base,&size)))goto done;
		if(!size||size>1024*1024){r=ERANGE;goto done;}
		p->slew_size=size;
		if(!(p->slew_base=zalloc(p->slew_size))){r=ENOMEM;goto done;}
	}
	if((r=lpi_validate(p)))goto done;
	for(unsigned group=0;group<p->variant->num_groups;group++)
		for(unsigned position=0;position<5;position++){
			if(p->variant->groups[group].functions[position]==LPI_MUX__)continue;
			if((r=lpi_set_mux_position(p,group,position)))goto done;
		}
	p->desc=(pinctrl_desc){
		.name=dev.id,.pins=p->variant->pins,
		.npins=p->variant->num_pins,.ops=&lpi_pinctrl_ops,
	};
	if(!(p->pctldev=pinctrl_register(&p->desc,&dev,p))){r=errno?:ENOMEM;goto done;}
	r=lpi_pinctrl_ops.dt_node_apply(p->pctldev,&dev.of);
	if(r==ENOENT)r=0;
	pinctrl_unregister(p->pctldev);
	log_info("LPI external DT: %u pins, %u groups, result %d",p->variant->num_pins,p->variant->num_groups,r);
done:
	if(r)log_error("LPI external DT failed: %d",r);
	if(!same)free(p->slew_base);
	free(p->base);
	free(p);
	return r;
}
