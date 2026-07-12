#include <kernel/module.h>
#include <sys/unistd.h>
#include <errno.h>
#include <kernel/lib/fdt_api.h>
#include <kernel/ld.h>
#include <stdio.h>
#include <nuttx/fs/fs.h>
#include <linux/slab.h>

#include "adc_15xx_reg_struct.h"

struct adc_priv_1512
{
	struct device *dev;
	void __iomem *base;
};

static int queryadc_open(struct file *filep){
	return 0;
}

static int queryadc_close(struct file *filep){
	return 0;
}

static uint8_t sar_dout = 0;
static ssize_t queryadc_read(struct file *filep, char *buffer, size_t buflen)
{
	struct inode *inode = filep->f_inode;
	struct adc_priv_1512 *priv = inode->i_private;
	saradc_1512_reg_t *reg = (saradc_1512_reg_t *)priv->base;
	int spin;

	/*
	 * LOCAL CHANGE (not upstream): drive the conversion handshake by
	 * hand so each read returns a FRESH sample.
	 *
	 * The SAR completes one conversion, sets sar_int_st, and then waits
	 * for that status to be acknowledged before starting the next one.
	 * The KEY_ADC driver's ISR does exactly that -- it writes
	 * sar_int_st=1 at the end of every interrupt (hc_15xx_key_adc.c
	 * hc_1512_saradc_interrupt). In poll mode the interrupt is disabled,
	 * so nothing ever acks it: the converter did a single conversion at
	 * probe and halted, freezing sar_dout at the power-on resting code
	 * (observed on SF2000: a constant 193/196 that never moved for any
	 * input). So per read: ack the status to release the next
	 * conversion, wait (bounded) for it to complete, then latch sar_dout.
	 */
	reg->sar_ctrl_reg0.sar_int_st = 0x01;	/* ack -> start next conversion */
	for (spin = 0; spin < 100000; spin++) {
		if (reg->sar_ctrl_reg0.sar_int_st)
			break;			/* conversion complete */
	}

	sar_dout = reg->sar_ctrl_reg0.sar_dout;

	*buffer = sar_dout;

	return buflen;
}

static const struct file_operations query_fops = {
	.open  = queryadc_open, /* open */
	.close = queryadc_close, /* close */
	.read  = queryadc_read, /* read */
};

static int hc_1512_adc_reg_init(struct adc_priv_1512 *priv)
{
	saradc_1512_reg_t *reg = (saradc_1512_reg_t *)priv->base;

	/*
	 * LOCAL CHANGE (not upstream): configure the SAR for FREE-RUNNING
	 * conversion so on-demand reads of sar_dout see LIVE values.
	 *
	 * The stock POLL init (repeat_num=0x01) latched a single conversion
	 * at probe time, so sar_dout stayed frozen at the power-on resting
	 * value regardless of input -- observed on the SF2000 as a constant
	 * sar_dout=193 that never moved for buttons, stick, or the volume
	 * wheel. The KEY_ADC driver (hc_15xx_key_adc.c hc_1512_saradc_init)
	 * reads the SAME default channel and DOES see the button ladder,
	 * because it runs the SAR continuously (repeat_num=0x07, sar_en
	 * held on) and samples on each conversion. This mirrors that proven
	 * init, minus the interrupt path: we poll, so leave sar_int_en off
	 * and keep sar_en on rather than gating it behind an input-device
	 * open() callback.
	 */
	reg->sar_ctrl_reg3.val = 0x00;
	reg->sar_ctrl_reg3.sar_clk_sel = 0x01;

	reg->sar_ctrl_reg2.default_value = 0x00;
	reg->sar_ctrl_reg2.debounce_value = 0x00;

	reg->sar_ctrl_reg1.repeat_num = 0x03;
	reg->sar_ctrl_reg1.clk_div_num = 0x0f;
	reg->sar_ctrl_reg1.sar_en = 0x01;

	usleep(20000);

	reg->sar_ctrl_reg0.sar_int_en = 0x00;   /* poll, no interrupt */
	reg->sar_ctrl_reg2.debounce_value = 0x05;
	reg->sar_ctrl_reg1.repeat_num = 0x07;   /* free-running conversions */
	reg->sar_ctrl_reg1.clk_div_num = 0xff;
	reg->sar_ctrl_reg1.sar_en = 0x01;       /* keep the SAR converting */

	return 0;
}

static int hc_1512_queryadc_probe(char *node)
{
	int np;
	int ret = -EINVAL;
	const char * path;
	struct adc_priv_1512 *priv;

	np = fdt_get_node_offset_by_path(node);
	if (np < 0) {
		printf("no found %s", node);
		return -ENOENT;
	}

	priv = kzalloc(sizeof(struct adc_priv_1512), GFP_KERNEL);
	if (!priv) {
		return -ENOMEM;
	}

	priv->base= (void *)&ADCCTRL;

	if (fdt_get_property_string_index(np, "devpath", 0, &path)) {
		return -ENOENT;
	}

	ret = hc_1512_adc_reg_init(priv);
	if (ret < 0) {
		goto err;
	}

	register_driver(path, &query_fops, 0666, priv);

	return 0;

err:
	kfree(priv);

	return ret;
}

static int hc_1512_queryadc_init(void)
{
    int ret = 0;

    hc_1512_queryadc_probe("/hcrtos/queryadc0");

    return ret;
}

module_driver(saradc, hc_1512_queryadc_init, NULL, 0)
