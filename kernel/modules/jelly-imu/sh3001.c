// SPDX-License-Identifier: GPL-2.0
/*
 * senodia sh3001 accelerometer and gyroscope, spi, polled.
 *
 * register map and set-up order follow sunfounder's gpl-2.0 pidog library
 * (pidog/sh3001.py). on the unihertz jelly star the chip sits on spi2.
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/iio/iio.h>
#include <linux/iio/sysfs.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/property.h>
#include <linux/spi/spi.h>
#include <linux/unaligned.h>

#define SH3001_ACC_XL		0x00	/* acc x,y,z then gyro x,y,z, le16 each */
#define SH3001_GYRO_XL		0x06
#define SH3001_TEMP_L		0x0c
#define SH3001_CHIP_ID		0x0f
#define  SH3001_CHIP_ID_VAL	0x61
#define SH3001_TEMP_CONF0	0x20
#define SH3001_ACC_CONF0	0x22
#define SH3001_ACC_CONF1	0x23	/* odr */
#define SH3001_ACC_CONF2	0x25	/* range */
#define SH3001_ACC_CONF3	0x26	/* low pass */
#define SH3001_GYRO_CONF0	0x28
#define SH3001_GYRO_CONF1	0x29	/* odr */
#define SH3001_GYRO_CONF2	0x2b	/* low pass */
/*
 * the gyro ranges (0x8f, 0x9f, 0xaf) sit in spi page 2, behind 0x7f; they
 * reset to +-2000 dps, which is what this driver reports, so they are left.
 */

#define SH3001_ODR_125HZ	0x03
#define SH3001_ACC_RANGE_2G	0x05	/* each step down doubles the range */

#define SH3001_READ		BIT(7)

struct sh3001 {
	struct spi_device *spi;
	struct mutex lock;
	struct iio_mount_matrix orientation;
	/*
	 * per-axis accel zero offsets in raw counts, set from user space
	 * (in_accel_*_calibbias): this chip's are large (0.8 g seen on x) and
	 * stock keeps them in its own calibration data, not on the chip.
	 */
	int accel_bias[3];
	u8 buf[16] __aligned(IIO_DMA_MINALIGN);
};

static int sh3001_read(struct sh3001 *st, u8 reg, u8 *val, int len)
{
	u8 cmd = reg | SH3001_READ;

	return spi_write_then_read(st->spi, &cmd, 1, val, len);
}

static int sh3001_write(struct sh3001 *st, u8 reg, u8 val)
{
	u8 b[2] = { reg & ~SH3001_READ, val };

	return spi_write(st->spi, b, 2);
}

static int sh3001_update(struct sh3001 *st, u8 reg, u8 mask, u8 val)
{
	u8 v;
	int ret = sh3001_read(st, reg, &v, 1);

	if (ret)
		return ret;
	return sh3001_write(st, reg, (v & ~mask) | val);
}

static const struct iio_mount_matrix *
sh3001_get_mount_matrix(const struct iio_dev *indio_dev,
			const struct iio_chan_spec *chan)
{
	struct sh3001 *st = iio_priv(indio_dev);

	return &st->orientation;
}

static const struct iio_chan_spec_ext_info sh3001_ext_info[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_TYPE, sh3001_get_mount_matrix),
	{ }
};

#define SH3001_CHAN(_type, _axis, _addr, _sep) {			\
	.type = _type,							\
	.modified = 1,							\
	.channel2 = IIO_MOD_##_axis,					\
	.address = _addr,						\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) | (_sep),		\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE) |		\
				    BIT(IIO_CHAN_INFO_SAMP_FREQ),	\
	.ext_info = sh3001_ext_info,					\
}

static const struct iio_chan_spec sh3001_channels[] = {
	SH3001_CHAN(IIO_ACCEL, X, SH3001_ACC_XL, BIT(IIO_CHAN_INFO_CALIBBIAS)),
	SH3001_CHAN(IIO_ACCEL, Y, SH3001_ACC_XL + 2, BIT(IIO_CHAN_INFO_CALIBBIAS)),
	SH3001_CHAN(IIO_ACCEL, Z, SH3001_ACC_XL + 4, BIT(IIO_CHAN_INFO_CALIBBIAS)),
	SH3001_CHAN(IIO_ANGL_VEL, X, SH3001_GYRO_XL, 0),
	SH3001_CHAN(IIO_ANGL_VEL, Y, SH3001_GYRO_XL + 2, 0),
	SH3001_CHAN(IIO_ANGL_VEL, Z, SH3001_GYRO_XL + 4, 0),
};

static int sh3001_read_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int *val, int *val2, long mask)
{
	struct sh3001 *st = iio_priv(indio_dev);
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&st->lock);
		ret = sh3001_read(st, chan->address, st->buf, 2);
		if (!ret) {
			*val = (s16)get_unaligned_le16(st->buf);
			if (chan->type == IIO_ACCEL)
				*val -= st->accel_bias[chan->channel2 - IIO_MOD_X];
		}
		mutex_unlock(&st->lock);
		return ret ? ret : IIO_VAL_INT;
	case IIO_CHAN_INFO_CALIBBIAS:
		*val = st->accel_bias[chan->channel2 - IIO_MOD_X];
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		*val = 0;
		if (chan->type == IIO_ACCEL)
			/* +-2 g in 16 bits: 9.80665 / 16384 m/s^2 */
			*val2 = 598550;
		else
			/* +-2000 dps in 16 bits: (2000 / 32768) * pi / 180 rad/s */
			*val2 = 1065264;
		return IIO_VAL_INT_PLUS_NANO;
	case IIO_CHAN_INFO_SAMP_FREQ:
		*val = 125;
		return IIO_VAL_INT;
	default:
		return -EINVAL;
	}
}

static int sh3001_write_raw(struct iio_dev *indio_dev,
			    struct iio_chan_spec const *chan,
			    int val, int val2, long mask)
{
	struct sh3001 *st = iio_priv(indio_dev);

	if (mask != IIO_CHAN_INFO_CALIBBIAS || chan->type != IIO_ACCEL)
		return -EINVAL;
	if (val < -32768 || val > 32767 || val2)
		return -EINVAL;
	mutex_lock(&st->lock);
	st->accel_bias[chan->channel2 - IIO_MOD_X] = val;
	mutex_unlock(&st->lock);
	return 0;
}

static const struct iio_info sh3001_info = {
	.read_raw = sh3001_read_raw,
	.write_raw = sh3001_write_raw,
};

static int sh3001_init(struct sh3001 *st)
{
	int ret;

	/* accel: digital filter on, 125 hz, +-2 g */
	ret = sh3001_update(st, SH3001_ACC_CONF0, BIT(0), BIT(0));
	ret = ret ?: sh3001_write(st, SH3001_ACC_CONF1, SH3001_ODR_125HZ);
	ret = ret ?: sh3001_write(st, SH3001_ACC_CONF2, SH3001_ACC_RANGE_2G);
	/* gyro: digital filter on, 125 hz (range stays at its +-2000 dps reset) */
	ret = ret ?: sh3001_update(st, SH3001_GYRO_CONF0, BIT(0), BIT(0));
	ret = ret ?: sh3001_write(st, SH3001_GYRO_CONF1, SH3001_ODR_125HZ);
	if (ret)
		return ret;
	msleep(20);
	return 0;
}

static int sh3001_probe(struct spi_device *spi)
{
	struct iio_dev *indio_dev;
	struct sh3001 *st;
	u8 id;
	int ret;

	indio_dev = devm_iio_device_alloc(&spi->dev, sizeof(*st));
	if (!indio_dev)
		return -ENOMEM;
	st = iio_priv(indio_dev);
	st->spi = spi;
	mutex_init(&st->lock);

	ret = iio_read_mount_matrix(&spi->dev, &st->orientation);
	if (ret)
		return ret;

	ret = sh3001_read(st, SH3001_CHIP_ID, &id, 1);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "chip id read failed\n");
	if (id != SH3001_CHIP_ID_VAL)
		return dev_err_probe(&spi->dev, -ENODEV,
				     "unexpected chip id 0x%02x\n", id);

	ret = sh3001_init(st);
	if (ret)
		return dev_err_probe(&spi->dev, ret, "set-up failed\n");

	indio_dev->name = "sh3001";
	indio_dev->info = &sh3001_info;
	indio_dev->channels = sh3001_channels;
	indio_dev->num_channels = ARRAY_SIZE(sh3001_channels);
	indio_dev->modes = INDIO_DIRECT_MODE;

	return devm_iio_device_register(&spi->dev, indio_dev);
}

static const struct of_device_id sh3001_of_match[] = {
	{ .compatible = "senodia,sh3001" },
	{ }
};
MODULE_DEVICE_TABLE(of, sh3001_of_match);

static const struct spi_device_id sh3001_id[] = {
	{ "sh3001" },
	{ }
};
MODULE_DEVICE_TABLE(spi, sh3001_id);

static struct spi_driver sh3001_driver = {
	.driver = {
		.name = "sh3001",
		.of_match_table = sh3001_of_match,
	},
	.probe = sh3001_probe,
	.id_table = sh3001_id,
};
module_spi_driver(sh3001_driver);

MODULE_DESCRIPTION("Senodia SH3001 accelerometer and gyroscope (SPI)");
MODULE_LICENSE("GPL");
