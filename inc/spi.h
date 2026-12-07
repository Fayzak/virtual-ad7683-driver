#ifndef SPIH
#define SPIH

#include <linux/device.h>
#include <linux/spi/spi.h>

// SPI Protocol reference - ad7476.c
struct ad7683_protocol {
	u8 *rx_buf;
};

// SPI Controller reference - spi-bcm2835.c
struct ad7683_controller {
	struct spi_controller *ctlr;
	struct device *parent;
	u16 next_sample;
};

/*
 * Serialize calls in sleepable context. Stop any sample worker before
 * calling ad7683_spi_stop().
 */
int ad7683_spi_start(void);
int ad7683_read_sample(u16 *sample);
void ad7683_spi_stop(void);

#endif
