#include <linux/err.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/slab.h>

#include "spi.h"

static struct ad7683_controller controller;
static struct spi_device *ad7683_device;
static struct ad7683_protocol protocol = {
	.probe_result = -EINPROGRESS,
};

static bool force_queue;
module_param(force_queue, bool, 0444);
MODULE_PARM_DESC(force_queue, "Route synchronous SPI messages through the core queue");

static int ad7683_spi_transfer_one(struct spi_controller *ctlr,
				   struct spi_device *spi,
				   struct spi_transfer *tfr)
{
	u8 *rx = tfr->rx_buf;

	if (tfr->tx_buf || !rx || tfr->len != 2)
		return -EINVAL;

	rx[0] = 0x12;
	rx[1] = 0x34;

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
}

static int ad7683_probe(struct spi_device *spi)
{
	struct spi_message msg, short_msg;
	/*
	Результат занимает 16 бит, а полный обмен на рисунке занимает 24 такта. 
	Если контроллер сохраняет по одному биту за такт, для записи всех 24 позиций нужны 3 байта.
	*/
	struct spi_transfer trf = { .len = 2 };
	struct spi_transfer short_trf = { .len = 1 };
	u8 *bytes;
	u16 value;
	int ret;

	if (spi->controller != controller.ctlr)
		return -ENODEV;

	bytes = kmalloc(trf.len, GFP_KERNEL);
	if (!bytes) {
		ret = -ENOMEM;
		goto out_free;
	}

	trf.rx_buf = bytes;
	spi_message_init(&msg);
	spi_message_add_tail(&trf, &msg);

	ret = spi_sync(spi, &msg);
	if (ret || msg.actual_length != trf.len) {
		dev_err(&spi->dev, "2-byte RX test: ret=%d, actual_length=%u\n",
			ret, msg.actual_length);
		if (!ret)
			ret = -EIO;
		goto out_free;
	}

	value = ((u16)bytes[0] << 8) | bytes[1];
	if (value != 0x1234) {
		dev_err(&spi->dev,
			"2-byte RX test: expected 0x1234, got 0x%04x\n", value);
		ret = -EIO;
		goto out_free;
	}
	dev_info(
		&spi->dev,
		"2-byte RX test passed: ret=%d, actual_length=%u, value=0x%04x\n",
		ret, msg.actual_length, value);

	short_trf.rx_buf = bytes;
	spi_message_init(&short_msg);
	spi_message_add_tail(&short_trf, &short_msg);

	ret = spi_sync(spi, &short_msg);
	if (ret != -EINVAL || short_msg.actual_length != 0) {
		dev_err(&spi->dev,
			"1-byte RX test: expected -EINVAL and 0 bytes, got ret=%d, actual_length=%u\n",
			ret, short_msg.actual_length);
		ret = -EIO;
		goto out_free;
	}
	dev_info(&spi->dev, "1-byte RX test passed: ret=%d, actual_length=%u\n",
		 ret, short_msg.actual_length);
	ret = 0;

out_free:
	kfree(bytes);
	protocol.probe_result = ret;
	return ret;
}

static void ad7683_remove(struct spi_device *spi)
{
}

static const struct spi_device_id ad7683_id[] = {
	{ "ad7683", 0 },
	{ }
};
MODULE_DEVICE_TABLE(spi, ad7683_id);

static struct spi_driver ad7683_driver = {
	.driver = {
		.name = "ad7683",
		.probe_type = PROBE_FORCE_SYNCHRONOUS,
	},
	.probe		= ad7683_probe,
	.remove		= ad7683_remove,
	.id_table	= ad7683_id,
};

static int __init ad7683_spi_init(void)
{
	struct spi_board_info info = {
		.modalias = "ad7683",
		.chip_select = 0,
		.mode = SPI_MODE_0,
		.max_speed_hz = 1000000,
	};
	struct device *dev;
	int ret;

	ret = ad7683_spi_controller_init();
	if (ret < 0) {
		pr_err("ad7683_spi: controller init error: %d\n", ret);
		return ret;
	}

	ret = spi_register_driver(&ad7683_driver);
	if (ret) {
		pr_err("ad7683_spi: driver init error: %d\n", ret);
		goto err_controller;
	}

	ad7683_device = spi_new_device(controller.ctlr, &info);
	if (!ad7683_device) {
		pr_err("ad7683_spi: could not create SPI device\n");
		ret = -ENODEV;
		goto err_driver;
	}

	dev = &ad7683_device->dev;
	device_lock(dev);
	ret = protocol.probe_result;
	if (ret == -EINPROGRESS ||
	    (!ret && (dev->driver != &ad7683_driver.driver ||
		      !device_is_bound(dev))))
		ret = -ENODEV;
	device_unlock(dev);
	if (ret) {
		dev_err(dev, "ad7683_spi: probe or binding failed: %d\n", ret);
		goto err_device;
	}

	pr_info("ad7683_spi loaded successfully\n");
	return 0;

err_device:
	spi_unregister_device(ad7683_device);
err_driver:
	spi_unregister_driver(&ad7683_driver);
err_controller:
	ad7683_spi_controller_exit();
	return ret;
}

static void __exit ad7683_spi_exit(void)
{
	spi_unregister_device(ad7683_device);
	spi_unregister_driver(&ad7683_driver);
	ad7683_spi_controller_exit();
	pr_info("ad7683_spi unloaded\n");
}

module_init(ad7683_spi_init);
module_exit(ad7683_spi_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Timofey Zaika");
MODULE_DESCRIPTION("Virtual AD7683 SPI controller stand");
MODULE_VERSION("1.0");
