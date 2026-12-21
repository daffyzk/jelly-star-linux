// SPDX-License-Identifier: GPL-2.0
/*
 * jelly star rear flash: ti lm3643 dual led flash driver (i2c6, 0x63), torch mode only.
 * led1 is the cool white led, led2 the warm white one. three led class devices:
 *   white:torch      both leds at the same level (the name omamobile's torch tile looks for)
 *   coolwhite:torch  led1 only
 *   warmwhite:torch  led2 only
 * register map from the ti lm3643 datasheet (snvs1059). torch current per led is
 * 0.977 ma + 2.8 ma * code; capped here at code 0x35 (~149 ma).
 */
#include <linux/i2c.h>
#include <linux/leds.h>
#include <linux/minmax.h>
#include <linux/module.h>
#include <linux/mod_devicetable.h>
#include <linux/mutex.h>

#define REG_ENABLE	0x01
#define REG_TORCH_LED1	0x05	/* bit 7: led2 follows led1 (left clear) */
#define REG_TORCH_LED2	0x06
#define REG_FLAGS1	0x0a
#define REG_FLAGS2	0x0b
#define REG_DEVICE_ID	0x0c

#define ENABLE_BASE	0x80	/* tx pin enable, reset default */
#define ENABLE_LED1	BIT(0)
#define ENABLE_LED2	BIT(1)
#define MODE_TORCH	(2 << 2)

#define TORCH_MAX_CODE	0x35
#define MAX_LEVEL	(TORCH_MAX_CODE + 1)	/* level n -> code n - 1, 0 = off */

struct jelly_flash {
	struct i2c_client *client;
	struct mutex lock;
	u8 level[2];
	struct led_classdev led[3];	/* cool, warm, both */
};

static int jf_apply(struct jelly_flash *jf)
{
	struct i2c_client *c = jf->client;
	u8 en = ENABLE_BASE;
	int i, ret;

	for (i = 0; i < 2; i++) {
		ret = i2c_smbus_write_byte_data(c, REG_TORCH_LED1 + i,
						jf->level[i] ? jf->level[i] - 1 : 0);
		if (ret)
			return ret;
		if (jf->level[i])
			en |= MODE_TORCH | (i ? ENABLE_LED2 : ENABLE_LED1);
	}
	return i2c_smbus_write_byte_data(c, REG_ENABLE, en);
}

static int jf_set(struct led_classdev *cdev, enum led_brightness b)
{
	struct jelly_flash *jf = dev_get_drvdata(cdev->dev->parent);
	int idx = cdev - jf->led;
	int ret;

	mutex_lock(&jf->lock);
	if (idx == 2)
		jf->level[0] = jf->level[1] = b;
	else
		jf->level[idx] = b;
	ret = jf_apply(jf);
	mutex_unlock(&jf->lock);
	return ret;
}

static enum led_brightness jf_get(struct led_classdev *cdev)
{
	struct jelly_flash *jf = dev_get_drvdata(cdev->dev->parent);
	int idx = cdev - jf->led;

	return idx == 2 ? max(jf->level[0], jf->level[1]) : jf->level[idx];
}

static const char * const jf_names[] = { "coolwhite:torch", "warmwhite:torch", "white:torch" };

static int jf_probe(struct i2c_client *client)
{
	struct jelly_flash *jf;
	int i, id, ret;

	id = i2c_smbus_read_byte_data(client, REG_DEVICE_ID);
	if (id < 0)
		return dev_err_probe(&client->dev, id, "no answer\n");
	/* lm3643: device id bits 5:3 = 0, silicon revision in bits 2:0 */
	if (id & 0x38)
		return dev_err_probe(&client->dev, -ENODEV, "unexpected device id 0x%02x\n", id);

	jf = devm_kzalloc(&client->dev, sizeof(*jf), GFP_KERNEL);
	if (!jf)
		return -ENOMEM;
	jf->client = client;
	mutex_init(&jf->lock);
	i2c_set_clientdata(client, jf);

	/* reading the flags clears them */
	i2c_smbus_read_byte_data(client, REG_FLAGS1);
	i2c_smbus_read_byte_data(client, REG_FLAGS2);
	ret = jf_apply(jf);
	if (ret)
		return ret;

	for (i = 0; i < 3; i++) {
		struct led_classdev *l = &jf->led[i];

		l->name = jf_names[i];
		l->max_brightness = MAX_LEVEL;
		l->brightness_set_blocking = jf_set;
		l->brightness_get = jf_get;
		l->flags = LED_CORE_SUSPENDRESUME;
		ret = devm_led_classdev_register(&client->dev, l);
		if (ret)
			return ret;
	}
	dev_info(&client->dev, "lm3643 (id 0x%02x), torch up to %d levels\n", id, MAX_LEVEL);
	return 0;
}

static void jf_off(struct i2c_client *client)
{
	i2c_smbus_write_byte_data(client, REG_ENABLE, ENABLE_BASE);
}

static void jf_remove(struct i2c_client *client)
{
	jf_off(client);
}

static const struct of_device_id jf_of_match[] = {
	{ .compatible = "ti,lm3643" },
	{ }
};
MODULE_DEVICE_TABLE(of, jf_of_match);

static const struct i2c_device_id jf_id[] = {
	{ "lm3643" },
	{ }
};
MODULE_DEVICE_TABLE(i2c, jf_id);

static struct i2c_driver jf_driver = {
	.driver = {
		.name = "jelly-flash",
		.of_match_table = jf_of_match,
	},
	.probe = jf_probe,
	.remove = jf_remove,
	.shutdown = jf_off,
	.id_table = jf_id,
};
module_i2c_driver(jf_driver);

MODULE_DESCRIPTION("Jelly Star rear flash (TI LM3643) torch driver");
MODULE_LICENSE("GPL");
