ccflags-y := -I$(src)/inc

ifeq ($(SPI_STAND),1)
obj-m := spi.o
spi-y := src/spi.o
ccflags-y += -DAD7683_SPI_STAND
else
obj-m := virtual-ad7683.o
virtual-ad7683-objs := src/main.o src/params.o src/device.o src/client.o src/spi.o
endif
