#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/ktime.h>
#include <linux/module.h>
#include <linux/timer.h>

#include "device.h"
#include "spi.h"

static bool use_spi;
module_param(use_spi, bool, 0444);
MODULE_PARM_DESC(use_spi, "Enable the virtual SPI sample source");

static int __init virtual_ad7683_init(void)
{
	int ret;

	if (use_spi) {
		ret = ad7683_spi_start();
		if (ret) {
			pr_err("ad7683: SPI source init error: %d\n", ret);
			return ret;
		}
	}

	ret = ad7683_device_init(use_spi);
	if (ret < 0) {
		pr_err("ad7683: init error: %d\n", ret);
		if (use_spi)
			ad7683_spi_stop();
		return ret;
	}

	pr_info("virtual_ad7683 loaded successfully");
	return 0;
}

static void __exit virtual_ad7683_exit(void)
{
	ad7683_device_exit();
	if (use_spi)
		ad7683_spi_stop();
	pr_info("virtual_ad7683 unloaded\n");
}

module_init(virtual_ad7683_init);
module_exit(virtual_ad7683_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Timofey Zaika");
MODULE_DESCRIPTION(
	"AD7683 virtual ADC symbolic driver for Linux OS with implementation of "
	"per-process data buffering and /proc and /sys interfaces");
MODULE_VERSION("1.0");
