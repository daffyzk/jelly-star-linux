// SPDX-License-Identifier: GPL-2.0
/*
 * Unihertz Jelly Star audio: module glue around the Zinwa Q25 MT6789 AFE and
 * MT6358/MT6366 ACCDET code (q25-linux, GPL-2.0), plus a minimal driver for
 * the FourSemi FS1603 speaker amp (i2c6@0x34, fed over I2S3).
 *
 * The FS1603 sequences below were worked out from the stock snd-soc-fsm.ko
 * (FourSemi fsm v3.1.2): fs1603_i2c_reset, fs1603_reg_init,
 * fs1603_config_i2s, fs1603_config_pll and the generic fsm_stub_start_up,
 * fsm_stub_set_mute and fsm_stub_shut_down. Registers are 16 bit, big endian.
 * After the init, the register tables of the stock preset file
 * fs16xx_mono.fsm (vendor firmware, not shipped here: copy it from the
 * phone's own vendor partition to /lib/firmware) must be applied, or the
 * output stage never starts (ANASTAT stays 0x0003, silence). Its DSP
 * coefficient section is not loaded yet.
 */

#include <linux/delay.h>
#include <linux/firmware.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/unaligned.h>

int q25_register_audio_card(void);
void q25_unregister_audio_card(void);
int q25_mt6358_accdet_register(void);
void q25_mt6358_accdet_unregister(void);
int jelly_spk_amp_on(unsigned int rate);
void jelly_spk_amp_off(void);
int oca72xxx_set_profile(int dev_index, char *profile);
int oca72xxx_add_codec_controls(void *codec);

#define FS_I2C_BUS	6
#define FS_I2C_ADDR	0x34

#define FS_STATUS	0x00
#define FS_DEVID	0x03
#define FS_I2SCTRL	0x04
#define FS_AUDIOCTRL	0x06	/* volume in the high byte, 0xff = 0 dB */
#define FS_SYSCTRL	0x09	/* bit 0 power down, bit 1 i2c reset, bit 3 amp enable */
#define FS_ACCKEY	0x0b
#define FS_CHIPINI	0x90

#define FS_SYSCTRL_PWDN	BIT(0)
#define FS_SYSCTRL_I2CR	BIT(1)
#define FS_SYSCTRL_AMPE	BIT(3)
#define FS_ACCKEY_ON	0xca91

static unsigned int amp_volume = 0xe0;
module_param(amp_volume, uint, 0644);
MODULE_PARM_DESC(amp_volume, "FS1603 volume, high byte of reg 0x06 (0xff = 0 dB, ~0.375 dB steps)");

static struct i2c_client *fs_client;
static DEFINE_MUTEX(fs_lock);
static bool fs_ready;

static int fs_write(u8 reg, u16 val)
{
	int ret = i2c_smbus_write_word_swapped(fs_client, reg, val);

	if (ret)
		dev_err(&fs_client->dev, "write 0x%02x = 0x%04x failed: %d\n", reg, val, ret);
	return ret;
}

static int fs_read(u8 reg, u16 *val)
{
	int ret = i2c_smbus_read_word_swapped(fs_client, reg);

	if (ret < 0)
		return ret;
	*val = ret;
	return 0;
}

static int fs_update(u8 reg, u16 mask, u16 bits)
{
	u16 val;
	int ret = fs_read(reg, &val);

	if (ret)
		return ret;
	return fs_write(reg, (val & ~mask) | bits);
}

/* fs1603_i2c_reset: i2c reset, power down, wait for CHIPINI to read 3 */
static int fs1603_reset(void)
{
	u16 val = 0;
	int i;

	for (i = 0; i < 20; i++) {
		fs_write(FS_SYSCTRL, FS_SYSCTRL_I2CR);
		usleep_range(15000, 16000);
		fs_write(FS_SYSCTRL, FS_SYSCTRL_PWDN);
		if (!fs_read(FS_CHIPINI, &val) && (val == 0x0003 || val == 0x0300))
			return 0;
	}
	dev_err(&fs_client->dev, "reset: CHIPINI stuck at 0x%04x\n", val);
	return -ETIMEDOUT;
}

/* fs1603_reg_init, the plain fs1603 path (devid 0x05xx, not 0x05b1) */
static int fs1603_reg_init(void)
{
	int ret = fs1603_reset();

	ret |= fs_write(0xc4, 0x000a);
	usleep_range(5000, 5100);
	ret |= fs_write(FS_AUDIOCTRL, 0x0000);
	ret |= fs_write(FS_ACCKEY, FS_ACCKEY_ON);
	ret |= fs_write(0xc0, 0x29c0);
	ret |= fs_write(0xc4, 0x000f);
	ret |= fs_write(0xae, 0x0210);
	ret |= fs_write(0xb9, 0xffff);
	ret |= fs_write(FS_SYSCTRL, 0x0009);
	ret |= fs_write(0xcd, 0x2004);
	ret |= fs_write(0xa1, 0x1c92);
	ret |= fs_write(FS_ACCKEY, 0x0000);
	return ret ? -EIO : 0;
}

/*
 * fs16xx_mono.fsm register tables. A bitfield id is (len - 1) << 12 |
 * pos << 8 | reg. The common block is a u16 count at 0x88, then
 * {u16 bf, u16 val}; the scene block follows it: u16 count, then
 * {u16 scene mask, u16 bf, u16 val}. Scene 0x1 is the stock music scene.
 */
#define FSM_FW_NAME	"fs16xx_mono.fsm"
#define FSM_SCENE_MUSIC	0x0001

static int fs_write_bf(u16 bf, u16 val)
{
	u8 reg = bf & 0xff, pos = (bf >> 8) & 0xf, len = ((bf >> 12) & 0xf) + 1;
	u16 mask;

	if (len == 16)
		return fs_write(reg, val);
	mask = ((1u << len) - 1) << pos;
	return fs_update(reg, mask, (val << pos) & mask);
}

static int fs1603_apply_preset(unsigned int scene)
{
	const struct firmware *fw;
	const u8 *d;
	size_t o, n, i;
	int ret, applied = 0;

	ret = request_firmware(&fw, FSM_FW_NAME, &fs_client->dev);
	if (ret) {
		dev_err(&fs_client->dev, "no %s (%d): the speaker stays silent\n", FSM_FW_NAME, ret);
		return ret;
	}
	d = fw->data;
	ret = -EINVAL;
	if (fw->size < 0x8a)
		goto out;
	n = get_unaligned_le16(d + 0x88);
	o = 0x8a;
	if (o + n * 4 + 2 > fw->size)
		goto out;
	for (i = 0; i < n; i++, o += 4)
		ret = fs_write_bf(get_unaligned_le16(d + o), get_unaligned_le16(d + o + 2));
	n = get_unaligned_le16(d + o);
	o += 2;
	if (o + n * 6 > fw->size)
		goto out;
	for (i = 0; i < n; i++, o += 6) {
		if (!(get_unaligned_le16(d + o) & scene))
			continue;
		ret |= fs_write_bf(get_unaligned_le16(d + o + 2), get_unaligned_le16(d + o + 4));
		applied++;
	}
	dev_info(&fs_client->dev, "%s: common block + %d scene 0x%x writes\n",
		 FSM_FW_NAME, applied, scene);
out:
	if (ret == -EINVAL)
		dev_err(&fs_client->dev, "%s: bad layout\n", FSM_FW_NAME);
	release_firmware(fw);
	return ret ? -EIO : 0;
}

/* fs1603_config_i2s: sample rate code in bits 15:12, bits 2:0 = 3 */
static int fs1603_config_i2s(unsigned int rate)
{
	u16 code;

	switch (rate) {
	case 8000: code = 0x0000; break;
	case 16000: code = 0x3000; break;
	case 32000: code = 0x6000; break;
	case 44100: code = 0x7000; break;
	case 48000: code = 0x8000; break;
	case 88200: code = 0x9000; break;
	case 96000: code = 0xa000; break;
	default: return -EINVAL;
	}
	return fs_update(FS_I2SCTRL, 0xf007, code | 0x3);
}

/* fs1603_config_pll: pll from the bit clock, values from the stock table */
static int fs1603_config_pll(bool on, unsigned int bclk)
{
	static const struct { unsigned int bclk; u16 c1, c2, c3; } tbl[] = {
		{  256000, 0x0260, 0x0540, 0x0001 },
		{  512000, 0x0260, 0x0540, 0x0002 },
		{ 1024000, 0x0260, 0x0540, 0x0004 },
		{ 1411200, 0x0260, 0x0460, 0x0005 },
		{ 1536000, 0x0260, 0x0540, 0x0006 },
		{ 2048000, 0x0260, 0x0540, 0x000c },
		{ 2822400, 0x0260, 0x0460, 0x000a },
		{ 3072000, 0x0260, 0x0540, 0x000c },
	};
	int i, ret;

	ret = fs_write(0xc4, 0x0000);
	usleep_range(1000, 1100);
	if (!on)
		return ret;
	for (i = 0; i < ARRAY_SIZE(tbl); i++)
		if (tbl[i].bclk == bclk)
			break;
	if (i == ARRAY_SIZE(tbl))
		return -EINVAL;
	ret |= fs_write(FS_ACCKEY, FS_ACCKEY_ON);
	ret |= fs_write(0xd0, 0x0100);
	ret |= fs_write(0xc1, tbl[i].c1);
	ret |= fs_write(0xc2, tbl[i].c2);
	ret |= fs_write(0xc3, tbl[i].c3);
	ret |= fs_write(0xc4, 0x000f);
	ret |= fs_write(FS_ACCKEY, 0x0000);
	return ret ? -EIO : 0;
}

int jelly_spk_amp_on(unsigned int rate)
{
	u16 st = 0;
	int ret, i;

	if (!fs_client)
		return -ENODEV;
	mutex_lock(&fs_lock);
	if (!fs_ready) {
		ret = fs1603_reg_init();
		if (!ret)
			ret = fs1603_apply_preset(FSM_SCENE_MUSIC);
		if (ret)
			goto out;
		fs_ready = true;
	}
	/* the afe sends 32-bit stereo slots: bit clock = 64 fs */
	ret = fs1603_config_i2s(rate);
	ret |= fs1603_config_pll(true, rate * 64);
	ret |= fs_update(FS_SYSCTRL, FS_SYSCTRL_PWDN, 0);
	for (i = 0; i < 10; i++) {
		usleep_range(2000, 2100);
		fs_read(FS_STATUS, &st);
	}
	ret |= fs_write(FS_AUDIOCTRL, (amp_volume & 0xff) << 8);
	ret |= fs_update(FS_SYSCTRL, FS_SYSCTRL_AMPE, FS_SYSCTRL_AMPE);
	dev_info(&fs_client->dev, "on: rate %u, status 0x%04x, volume 0x%02x, ret %d\n",
		 rate, st, amp_volume & 0xff, ret);
out:
	mutex_unlock(&fs_lock);
	return ret;
}

void jelly_spk_amp_off(void)
{
	if (!fs_client)
		return;
	mutex_lock(&fs_lock);
	fs_update(FS_SYSCTRL, FS_SYSCTRL_AMPE, 0);	/* mute */
	usleep_range(5000, 5100);
	fs_update(FS_SYSCTRL, FS_SYSCTRL_PWDN, FS_SYSCTRL_PWDN);
	fs1603_config_pll(false, 0);
	mutex_unlock(&fs_lock);
}

/* the q25 afe code calls into its oca72xxx amp driver; no such amp here */
int oca72xxx_set_profile(int dev_index, char *profile)
{
	return 0;
}

int oca72xxx_add_codec_controls(void *codec)
{
	return 0;
}

static int jelly_fs1603_attach(void)
{
	struct i2c_board_info info = { I2C_BOARD_INFO("jelly-fs1603", FS_I2C_ADDR) };
	struct i2c_adapter *adap = i2c_get_adapter(FS_I2C_BUS);
	u16 id = 0;
	int ret;

	if (!adap)
		return -ENODEV;
	fs_client = i2c_new_client_device(adap, &info);
	i2c_put_adapter(adap);
	if (IS_ERR(fs_client)) {
		ret = PTR_ERR(fs_client);
		fs_client = NULL;
		return ret;
	}
	ret = fs_read(FS_DEVID, &id);
	if (ret || (id >> 8) != 0x05) {
		pr_warn("jelly-audio: no fs1603 at %d-%04x (id 0x%04x, %d)\n",
			FS_I2C_BUS, FS_I2C_ADDR, id, ret);
		i2c_unregister_device(fs_client);
		fs_client = NULL;
		return -ENODEV;
	}
	dev_info(&fs_client->dev, "FourSemi FS1603, id 0x%04x\n", id);
	return 0;
}

static int __init jelly_audio_init(void)
{
	int ret;

	/* the speaker is optional: earpiece and headset still work without it */
	ret = jelly_fs1603_attach();
	if (ret)
		pr_warn("jelly-audio: speaker amp unavailable: %d\n", ret);

	/* headset detection is optional: the card works without it */
	ret = q25_mt6358_accdet_register();
	if (ret)
		pr_warn("jelly-audio: accdet driver not registered: %d\n", ret);

	ret = q25_register_audio_card();
	if (ret) {
		q25_mt6358_accdet_unregister();
		if (fs_client)
			i2c_unregister_device(fs_client);
		fs_client = NULL;
		return ret;
	}
	return 0;
}

static void __exit jelly_audio_exit(void)
{
	q25_unregister_audio_card();
	q25_mt6358_accdet_unregister();
	if (fs_client) {
		jelly_spk_amp_off();
		i2c_unregister_device(fs_client);
	}
}

module_init(jelly_audio_init);
module_exit(jelly_audio_exit);

MODULE_DESCRIPTION("Unihertz Jelly Star MT6789 + MT6366 + FS1603 audio");
MODULE_LICENSE("GPL");
