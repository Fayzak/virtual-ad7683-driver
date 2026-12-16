#include <linux/err.h>
#include <linux/module.h>
#include <linux/slab.h>

#include "spi.h"

#define AD7683_SAMPLE_BYTES 2U

static struct ad7683_controller controller;
static struct spi_device *ad7683_device;
static struct ad7683_protocol protocol;

static bool force_queue;
module_param(force_queue, bool, 0444);
MODULE_PARM_DESC(force_queue, "Route synchronous SPI messages through the core queue");

static int ad7683_spi_transfer_one(struct spi_controller *ctlr,
				   struct spi_device *spi,
				   struct spi_transfer *tfr)
{
	u8 *rx = tfr->rx_buf;
	u16 sample;

	if (tfr->tx_buf || !rx || tfr->len != AD7683_SAMPLE_BYTES)
		return -EINVAL;

	sample = controller.next_sample;
	rx[0] = sample >> 8;
	rx[1] = sample & 0xff;
	controller.next_sample = (u16)(sample + 1);

	return 0;
}

static int ad7683_spi_controller_init(void)
{
	struct spi_controller *ctlr;
	struct device *parent;
	int ret;

	parent = root_device_register("ad7683_spi_controller");
	if (IS_ERR(parent))
		return PTR_ERR(parent);

	ctlr = spi_alloc_host(parent, 0);
	if (!ctlr) {
		ret = -ENOMEM;
		goto err_parent;
	}

	ctlr->bus_num = -1;
	ctlr->mode_bits = SPI_MODE_0;
	ctlr->num_chipselect = 1;
	ctlr->bits_per_word_mask = SPI_BPW_MASK(8);
	ctlr->max_speed_hz = 1000000;
	ctlr->transfer_one = ad7683_spi_transfer_one;
	ctlr->must_async = force_queue;
	controller.next_sample = 0;

	ret = spi_register_controller(ctlr);
	if (ret)
		goto err_ctlr;

	controller.ctlr = ctlr;
	controller.parent = parent;
	return 0;

err_ctlr:
	spi_controller_put(ctlr);
err_parent:
	root_device_unregister(parent);
	return ret;
}

static void ad7683_spi_controller_exit(void)
{
	spi_unregister_controller(controller.ctlr);
	root_device_unregister(controller.parent);
	controller.ctlr = NULL;
	controller.parent = NULL;
}

/*
 * Стенд передаёт 16 полезных битов в двух байтах. Для всех 24 тактов
 * с рисунка 2 даташита понадобились бы три байта при 8-битных словах.
 */
int ad7683_read_sample(u16 *sample)
{
	u8 *bytes = protocol.rx_buf;
	struct spi_transfer trf = {
		.rx_buf = bytes,
		.len = AD7683_SAMPLE_BYTES,
	};
	struct spi_message msg;
	int ret;

	if (!ad7683_device)
		return -ENODEV;

	spi_message_init(&msg);
	spi_message_add_tail(&trf, &msg);

	ret = spi_sync(ad7683_device, &msg);
	if (ret)
		return ret;
	if (msg.actual_length != trf.len)
		return -EIO;

	*sample = ((u16)bytes[0] << 8) | bytes[1];
	return 0;
}

static int ad7683_probe(struct spi_device *spi)
{
	if (spi->controller != controller.ctlr)
		return -ENODEV;

	return 0;
}

static void ad7683_remove(struct spi_device *spi)
{
}

static const struct spi_device_id ad7683_id[] = {
	{ "ad7683", 0 },
	{ }
};

static struct spi_driver ad7683_driver = {
	.driver = {
		.name = "ad7683",
		.probe_type = PROBE_FORCE_SYNCHRONOUS,
		.suppress_bind_attrs = true,
	},
	.probe		= ad7683_probe,
	.remove		= ad7683_remove,
	.id_table	= ad7683_id,
};

int ad7683_spi_start(void)
{
	struct spi_board_info info = {
		.modalias = "ad7683",
		.chip_select = 0,
		.mode = SPI_MODE_0,
		.max_speed_hz = 1000000,
	};
	struct spi_device *spi;
	struct device *dev;
	bool bound;
	int ret;

	if (ad7683_device)
		return -EBUSY;

	protocol.rx_buf = kmalloc(AD7683_SAMPLE_BYTES, GFP_KERNEL);
	if (!protocol.rx_buf)
		return -ENOMEM;

	ret = ad7683_spi_controller_init();
	if (ret < 0) {
		pr_err("ad7683_spi: controller init error: %d\n", ret);
		goto err_buffer;
	}

	ret = spi_register_driver(&ad7683_driver);
	if (ret) {
		pr_err("ad7683_spi: driver init error: %d\n", ret);
		goto err_controller;
	}

	spi = spi_new_device(controller.ctlr, &info);
	if (!spi) {
		pr_err("ad7683_spi: could not create SPI device\n");
		ret = -ENODEV;
		goto err_driver;
	}

	dev = &spi->dev;
	device_lock(dev);
	bound = dev->driver == &ad7683_driver.driver && device_is_bound(dev);
	device_unlock(dev);
	if (!bound) {
		dev_err(dev, "ad7683_spi: SPI protocol driver did not bind\n");
		ret = -ENODEV;
		goto err_device;
	}

	ad7683_device = spi;
	return 0;

err_device:
	spi_unregister_device(spi);
err_driver:
	spi_unregister_driver(&ad7683_driver);
err_controller:
	ad7683_spi_controller_exit();
err_buffer:
	kfree(protocol.rx_buf);
	protocol.rx_buf = NULL;
	return ret;
}

void ad7683_spi_stop(void)
{
	struct spi_device *spi = ad7683_device;

	if (!spi)
		return;

	ad7683_device = NULL;
	spi_unregister_device(spi);
	spi_unregister_driver(&ad7683_driver);
	ad7683_spi_controller_exit();
	kfree(protocol.rx_buf);
	protocol.rx_buf = NULL;
}
