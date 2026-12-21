// SPDX-License-Identifier: GPL-2.0
/*
 * senodia st480ms 3-axis magnetometer, polled iio driver
 *
 * no datasheet; worked out on the jelly star (mt6789), where stock reads it
 * from the scp sensor hub over i2c (address 0x0c):
 *   - writing 0x01 to register 0x10 starts one measurement
 *   - eight bytes from register 0x00: a status byte (bit 0 set once the
 *     measurement is in), then x, y and z as signed little-endian 16-bit
 *   - 0.15 ut per count (the scale the stock firmware applies)
 *   - stock writes 0x00 to register 0x31 when it probes the chip
 *
 * the phone's own magnets add a large fixed offset (hard iron), measured by
 * the sensor calibration app and set through in_magn_*_calibbias, which the
 * driver subtracts from the raw values.
 */

#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/iio/iio.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/unaligned.h>

#define ST480_REG_DATA		0x00	/* status, x, y, z, 8 bytes */
#define  ST480_STATUS_READY	BIT(0)
#define ST480_REG_TEMP		0x08	/* changes slowly; meaning unknown, not exported */
#define ST480_REG_SINGLE	0x10
#define  ST480_SINGLE_START	0x01
#define ST480_REG_INIT		0x31

/* 0.15 ut = 0.0015 gauss per count */
#define ST480_SCALE_NANO	1500000

struct st480 {
	struct i2c_client *client;
	struct mutex lock;
	struct iio_mount_matrix orientation;
	int bias[3];	/* hard-iron offsets, raw counts */
};

static int st480_measure(struct st480 *st, s16 out[3])
{
	u8 buf[8];
	int ret, i, k;

	ret = i2c_smbus_write_byte_data(st->client, ST480_REG_SINGLE,
					ST480_SINGLE_START);
	if (ret)
		return ret;

	/* a measurement takes a few ms; poll the status byte */
	for (i = 0; i < 20; i++) {
		usleep_range(2000, 3000);
		ret = i2c_smbus_read_i2c_block_data(st->client, ST480_REG_DATA,
						    sizeof(buf), buf);
		if (ret < 0)
			return ret;
		if (ret != sizeof(buf))
			return -EIO;
		if (buf[0] & ST480_STATUS_READY) {
			for (k = 0; k < 3; k++)
				out[k] = (s16)get_unaligned_le16(&buf[1 + 2 * k]);
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int st480_read_raw(struct iio_dev *indio_dev,
			  struct iio_chan_spec const *chan,
			  int *val, int *val2, long mask)
{
	struct st480 *st = iio_priv(indio_dev);
	s16 data[3];
	int ret;

	switch (mask) {
	case IIO_CHAN_INFO_RAW:
		mutex_lock(&st->lock);
		ret = st480_measure(st, data);
		mutex_unlock(&st->lock);
		if (ret)
			return ret;
		*val = data[chan->address] - st->bias[chan->address];
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_CALIBBIAS:
		*val = st->bias[chan->address];
		return IIO_VAL_INT;
	case IIO_CHAN_INFO_SCALE:
		*val = 0;
		*val2 = ST480_SCALE_NANO;
		return IIO_VAL_INT_PLUS_NANO;
	default:
		return -EINVAL;
	}
}

static int st480_write_raw(struct iio_dev *indio_dev,
			   struct iio_chan_spec const *chan,
			   int val, int val2, long mask)
{
	struct st480 *st = iio_priv(indio_dev);

	if (mask != IIO_CHAN_INFO_CALIBBIAS || val2 ||
	    val < -32768 || val > 32767)
		return -EINVAL;
	mutex_lock(&st->lock);
	st->bias[chan->address] = val;
	mutex_unlock(&st->lock);
	return 0;
}

static const struct iio_mount_matrix *
st480_get_mount_matrix(const struct iio_dev *indio_dev,
		       const struct iio_chan_spec *chan)
{
	struct st480 *st = iio_priv(indio_dev);

	return &st->orientation;
}

static const struct iio_chan_spec_ext_info st480_ext_info[] = {
	IIO_MOUNT_MATRIX(IIO_SHARED_BY_DIR, st480_get_mount_matrix),
	{ }
};

#define ST480_CHAN(_axis, _idx) {					\
	.type = IIO_MAGN,						\
	.modified = 1,							\
	.channel2 = IIO_MOD_##_axis,					\
	.address = _idx,						\
	.info_mask_separate = BIT(IIO_CHAN_INFO_RAW) |			\
			      BIT(IIO_CHAN_INFO_CALIBBIAS),		\
	.info_mask_shared_by_type = BIT(IIO_CHAN_INFO_SCALE),		\
	.ext_info = st480_ext_info,					\
}

static const struct iio_chan_spec st480_channels[] = {
	ST480_CHAN(X, 0),
	ST480_CHAN(Y, 1),
	ST480_CHAN(Z, 2),
};

static const struct iio_info st480_info = {
	.read_raw = st480_read_raw,
	.write_raw = st480_write_raw,
};

static int st480_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct iio_dev *indio_dev;
	struct st480 *st;
	s16 data[3];
	int ret;

	indio_dev = devm_iio_device_alloc(dev, sizeof(*st));
	if (!indio_dev)
		return -ENOMEM;
	st = iio_priv(indio_dev);
	st->client = client;
	mutex_init(&st->lock);

	ret = iio_read_mount_matrix(dev, &st->orientation);
	if (ret)
		return ret;

	ret = i2c_smbus_write_byte_data(client, ST480_REG_INIT, 0x00);
	if (ret)
		return dev_err_probe(dev, ret, "no answer at 0x%02x\n", client->addr);

	/* one measurement to check the chip really answers like an st480ms */
	ret = st480_measure(st, data);
	if (ret)
		return dev_err_probe(dev, ret, "first measurement failed\n");

	indio_dev->name = "st480ms";
	indio_dev->info = &st480_info;
	indio_dev->channels = st480_channels;
	indio_dev->num_channels = ARRAY_SIZE(st480_channels);
	indio_dev->modes = INDIO_DIRECT_MODE;

	return devm_iio_device_register(dev, indio_dev);
}

static const struct of_device_id st480_of_match[] = {
	{ .compatible = "senodia,st480ms" },
	{ }
};
MODULE_DEVICE_TABLE(of, st480_of_match);

static const struct i2c_device_id st480_id[] = {
	{ "st480ms" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, st480_id);

static struct i2c_driver st480_driver = {
	.driver = {
		.name = "st480ms",
		.of_match_table = st480_of_match,
	},
	.probe = st480_probe,
	.id_table = st480_id,
};
module_i2c_driver(st480_driver);

MODULE_DESCRIPTION("Senodia ST480MS magnetometer");
MODULE_LICENSE("GPL");
