// SPDX-License-Identifier: GPL-2.0
//
// MT6328 PMIC audio codec driver for MT6735.
//
// The MT6328 PMIC contains the audio codec. This driver implements the
// playback paths that are wired up on this board: headphone and earpiece.
// The speaker path is not wired up in mainline yet.
//
// Register sequences are taken from the downstream MediaTek vendor driver
// (mt_soc_codec_63xx.c: Audio_Amp_Change / Voice_Amp_Change / TurnOnDacPower).

#include <linux/bits.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/regulator/consumer.h>
#include <linux/delay.h>

#include <sound/pcm.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <linux/mfd/mt6328/registers.h>

/* PMIC digital audio front-end registers (not in the mainline MT6328 header). */
#define PMIC_AFE_UL_DL_CON0		0x2000
#define PMIC_AFE_DL_SRC2_CON0_H		0x2002
#define PMIC_AFE_DL_SRC2_CON0_L		0x2004
#define PMIC_AFE_DL_SDM_CON1		0x2008
#define PMIC_AFE_TOP_CON0		0x2012
#define PMIC_AFE_AUDIO_TOP_CON0		0x2014
#define PMIC_AFUNC_AUD_CON0		0x201c
#define PMIC_AFUNC_AUD_CON2		0x2020
#define PMIC_AFE_PMIC_NEWIF_CFG0	0x2038

/* Field masks named in downstream upmu_hw.h. */
#define MT6328_AUDDEC_ANA_CON6_ADC_MASK		0xfeeb
#define MT6328_AUDDEC_ANA_CON7_NVREG_MASK	BIT(15)
#define MT6328_AUDDEC_ANA_CON8_AUDGLB_MASK	BIT(1)
#define MT6328_TOP_CKPDN_AUDIO_MASK		0x7000
#define MT6328_TOP_CLKSQ_ENABLE			BIT(0)

/* Register states from the downstream amp sequences. */
#define MT6328_ZCD_CON0_AUD_ZCD_OFF		0x0000
#define MT6328_ZCD_CON0_IVBUF_ZCD_OFF		0x0400
#define MT6328_ZCD_CON2_HP_VOL_MIN		0x0f9f
#define MT6328_ZCD_CON2_HP_VOL_1DB		0x0489
#define MT6328_ZCD_CON3_VOICE_VOL_MIN		0x001f
#define MT6328_ZCD_CON3_VOICE_VOL_MUTE		0x0000
#define MT6328_ZCD_CON4_IVBUF_GAIN_0DB		0x0705
#define MT6328_ZCD_CON4_IVBUF_GAIN_MIN		0x0707

#define MT6328_AUDDEC_CON0_HP_IDLE		0xe080
#define MT6328_AUDDEC_CON0_VOICE_DRV_ON		0xe090
#define MT6328_AUDDEC_CON0_DAC_ON		0xe09f
#define MT6328_AUDDEC_CON0_DAC_TO_HP		0xf49f
#define MT6328_AUDDEC_CON0_HP_DRV_ON		0xf4ff
#define MT6328_AUDDEC_CON0_HP_OFF		0xf46f
#define MT6328_AUDDEC_CON0_HP_DISABLED		0xf40f
#define MT6328_AUDDEC_CON0_EP_MUX_DAC		0xe089
#define MT6328_AUDDEC_CON0_EP_VOICE_DRV_ON	0xe109
#define MT6328_AUDDEC_CON0_EP_DRV_ON		0xe119

#define MT6328_AUDDEC_CON1_HP_BIAS_OFF		0x0480
#define MT6328_AUDDEC_CON1_HP_BIAS_ON		0x1480
#define MT6328_AUDDEC_CON1_HP_PRECHARGE_ON	0x14a0
#define MT6328_AUDDEC_CON1_EP_BIAS		0x1000

#define MT6328_AUDDEC_CON4_HP_DRV_BIAS_ON	0x0700
#define MT6328_AUDDEC_CON4_HP_DRV_BIAS_OFF	0x0300
#define MT6328_AUDDEC_CON4_EP_DRV_BIAS_ON	0x0400
#define MT6328_AUDDEC_CON5_BIAS_OPT		0x5490

#define MT6328_AUDDEC_CON6_HCLDO_1V5		0x0a41
#define MT6328_AUDDEC_CON6_LCLDO_1V5		0x2ac1
#define MT6328_AUDDEC_CON6_IBIST		0x2ac0
#define MT6328_AUDDEC_CON6_AUD_CLK		0x2ac2
#define MT6328_AUDDEC_CON6_OFF			0x0001

#define MT6328_NCP_DIVCKS_CHG			0x0001
#define MT6328_NCP_CLK_DIV_43			0x002b
#define MT6328_NCP_SOFT_START_DEFAULT		0x0000
#define MT6328_NCP_DISABLE			0x0001
#define MT6328_NCP_ENABLE			0x0000

#define PMIC_AFE_UL_DL_CON0_AFE_ON	BIT(0)
#define PMIC_AFE_DL_SRC2_CON0_L_DL_ON	BIT(0)

struct mt6328_codec_priv {
	struct device *dev;
	struct regmap *regmap;
	struct regulator *vaud28;
	unsigned int rate;
	int output;
	bool dac_on;
};

static unsigned int mt6328_rate_index(struct device *dev, unsigned int rate)
{
	switch (rate) {
	case 8000:
		return 0;
	case 11025:
		return 1;
	case 12000:
		return 2;
	case 16000:
		return 3;
	case 22050:
		return 4;
	case 24000:
		return 5;
	case 32000:
		return 6;
	case 44100:
		return 7;
	case 48000:
		return 8;
	default:
		dev_warn(dev, "unsupported rate %u, using 48000 Hz\n", rate);
		return 8;
	}
}

/* Shared DAC power-up (downstream TurnOnDacPower + NCP + LDO). */
static void mt6328_dac_power_up(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;
	unsigned int idx = mt6328_rate_index(priv->dev, priv->rate);

	regmap_write(map, MT6328_TOP_CLKSQ, MT6328_TOP_CLKSQ_ENABLE);
	regmap_write(map, MT6328_TOP_CLKSQ_SET, MT6328_TOP_CLKSQ_ENABLE);
	regmap_write(map, MT6328_TOP_CKPDN_CON0_CLR,
		     MT6328_TOP_CKPDN_AUDIO_MASK);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON8,
			   MT6328_AUDDEC_ANA_CON8_AUDGLB_MASK, 0);
	udelay(250);

	/* PMIC digital audio front-end. Payloads below are taken verbatim
	 * from downstream TurnOnDacPower(); its field names are undocumented.
	 */
	regmap_write(map, PMIC_AFE_AUDIO_TOP_CON0, 0x003a);
	regmap_write(map, PMIC_AFUNC_AUD_CON2, 0x0006);
	regmap_write(map, PMIC_AFUNC_AUD_CON0, 0xc3a1);
	regmap_write(map, PMIC_AFUNC_AUD_CON2, 0x0003);
	regmap_write(map, PMIC_AFUNC_AUD_CON2, 0x000b);
	regmap_write(map, PMIC_AFE_DL_SDM_CON1, 0x001e);
	regmap_write(map, PMIC_AFE_UL_DL_CON0, PMIC_AFE_UL_DL_CON0_AFE_ON);
	regmap_write(map, PMIC_AFE_PMIC_NEWIF_CFG0, (idx << 12) | 0x330);
	regmap_write(map, PMIC_AFE_DL_SRC2_CON0_H, (idx << 12) | 0x300);
	regmap_write(map, PMIC_AFE_DL_SRC2_CON0_L, PMIC_AFE_DL_SRC2_CON0_L_DL_ON);
	regmap_write(map, PMIC_AFE_TOP_CON0, 0x0000);

	/* Charge pump and audio LDOs. */
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON1, MT6328_NCP_DIVCKS_CHG);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON2, MT6328_NCP_CLK_DIV_43);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON0, MT6328_NCP_DIVCKS_CHG);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON4,
		     MT6328_NCP_SOFT_START_DEFAULT);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON3, MT6328_NCP_ENABLE);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON6,
			   MT6328_AUDDEC_ANA_CON6_ADC_MASK,
			   MT6328_AUDDEC_CON6_HCLDO_1V5);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON6,
			   MT6328_AUDDEC_ANA_CON6_ADC_MASK,
			   MT6328_AUDDEC_CON6_LCLDO_1V5);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON7,
			   MT6328_AUDDEC_ANA_CON7_NVREG_MASK,
			   MT6328_AUDDEC_ANA_CON7_NVREG_MASK);
	regmap_write(map, MT6328_ZCD_CON0, MT6328_ZCD_CON0_AUD_ZCD_OFF);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON6,
			   MT6328_AUDDEC_ANA_CON6_ADC_MASK,
			   MT6328_AUDDEC_CON6_IBIST);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON6,
			   MT6328_AUDDEC_ANA_CON6_ADC_MASK,
			   MT6328_AUDDEC_CON6_AUD_CLK);
}

/* Shared DAC power-down (downstream TurnOffDacPower). */
static void mt6328_dac_power_down(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;

	regmap_write(map, PMIC_AFE_DL_SRC2_CON0_L, 0x0000);
	regmap_write(map, PMIC_AFE_UL_DL_CON0, 0x0000);
	udelay(250);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON0,
		     MT6328_NCP_SOFT_START_DEFAULT);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON1,
		     MT6328_NCP_SOFT_START_DEFAULT);
	regmap_write(map, MT6328_AUDNCP_CLKDIV_CON3, MT6328_NCP_DISABLE);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON6,
			   MT6328_AUDDEC_ANA_CON6_ADC_MASK,
			   MT6328_AUDDEC_CON6_OFF);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON7,
			   MT6328_AUDDEC_ANA_CON7_NVREG_MASK, 0);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0, 0x0000);
	regmap_write(map, MT6328_AUDDEC_ANA_CON4, 0x0000);
	regmap_update_bits(map, MT6328_AUDDEC_ANA_CON8,
			   MT6328_AUDDEC_ANA_CON8_AUDGLB_MASK,
			   MT6328_AUDDEC_ANA_CON8_AUDGLB_MASK);
	regmap_write(map, MT6328_TOP_CLKSQ, 0x0000);
}

/* Headphone output (downstream Audio_Amp_Change). */
static void mt6328_hp_on(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;

	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_HP_IDLE);
	regmap_write(map, MT6328_AUDDEC_ANA_CON4,
		     MT6328_AUDDEC_CON4_HP_DRV_BIAS_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON5, MT6328_AUDDEC_CON5_BIAS_OPT);
	udelay(50);
	regmap_write(map, MT6328_ZCD_CON2, MT6328_ZCD_CON2_HP_VOL_MIN);
	regmap_write(map, MT6328_ZCD_CON3, MT6328_ZCD_CON3_VOICE_VOL_MIN);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_HP_BIAS_OFF);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_HP_BIAS_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_VOICE_DRV_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_HP_PRECHARGE_ON);
	udelay(50);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0, MT6328_AUDDEC_CON0_DAC_ON);
	regmap_write(map, MT6328_ZCD_CON2, MT6328_ZCD_CON2_HP_VOL_1DB);
	udelay(100);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_DAC_TO_HP);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_HP_DRV_ON);
	udelay(50);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_HP_BIAS_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_HP_BIAS_OFF);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0, MT6328_AUDDEC_CON0_HP_OFF);
	regmap_write(map, MT6328_AUDDEC_ANA_CON4,
		     MT6328_AUDDEC_CON4_HP_DRV_BIAS_OFF);
}

static void mt6328_hp_off(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;

	regmap_write(map, MT6328_ZCD_CON2, MT6328_ZCD_CON2_HP_VOL_MIN);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_HP_DISABLED);
}

/* Earpiece output (downstream Voice_Amp_Change). */
static void mt6328_ep_on(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;

	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_HP_IDLE);
	regmap_write(map, MT6328_AUDDEC_ANA_CON4,
		     MT6328_AUDDEC_CON4_EP_DRV_BIAS_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON5, MT6328_AUDDEC_CON5_BIAS_OPT);
	udelay(50);
	regmap_write(map, MT6328_ZCD_CON3, MT6328_ZCD_CON3_VOICE_VOL_MIN);
	regmap_write(map, MT6328_AUDDEC_ANA_CON1,
		     MT6328_AUDDEC_CON1_EP_BIAS);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_EP_MUX_DAC);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_EP_VOICE_DRV_ON);
	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_EP_DRV_ON);
	udelay(50);
	regmap_write(map, MT6328_ZCD_CON3, MT6328_ZCD_CON3_VOICE_VOL_MUTE);
}

static void mt6328_ep_off(struct mt6328_codec_priv *priv)
{
	struct regmap *map = priv->regmap;

	regmap_write(map, MT6328_AUDDEC_ANA_CON0,
		     MT6328_AUDDEC_CON0_EP_VOICE_DRV_ON);
}

static void mt6328_set_output(struct mt6328_codec_priv *priv)
{
	if (!priv->dac_on)
		return;

	if (priv->output == 0) {
		mt6328_ep_off(priv);
		mt6328_hp_on(priv);
	} else {
		mt6328_hp_off(priv);
		mt6328_ep_on(priv);
	}
}

static int mt6328_dac_event(struct snd_soc_dapm_widget *w,
			    struct snd_kcontrol *k, int event)
{
	struct snd_soc_component *c = snd_soc_dapm_to_component(w->dapm);
	struct mt6328_codec_priv *priv = snd_soc_component_get_drvdata(c);

	if (event & SND_SOC_DAPM_PRE_PMU) {
		int ret = regulator_enable(priv->vaud28);

		if (ret)
			return dev_err_probe(priv->dev, ret,
					     "failed to enable vaud28\n");
		mt6328_dac_power_up(priv);
		priv->dac_on = true;
		mt6328_set_output(priv);
	} else if (event & SND_SOC_DAPM_POST_PMD) {
		priv->dac_on = false;
		mt6328_dac_power_down(priv);
		regulator_disable(priv->vaud28);
	}

	return 0;
}

static const char *const mt6328_output_text[] = {
	"Headphone", "Earpiece",
};

static const struct soc_enum mt6328_output_enum =
	SOC_ENUM_SINGLE(SND_SOC_NOPM, 0, ARRAY_SIZE(mt6328_output_text),
			mt6328_output_text);

static int mt6328_output_get(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component =
		snd_soc_dapm_kcontrol_to_component(kcontrol);
	struct mt6328_codec_priv *priv = snd_soc_component_get_drvdata(component);

	ucontrol->value.enumerated.item[0] = priv->output;

	return 0;
}

static int mt6328_output_put(struct snd_kcontrol *kcontrol,
			     struct snd_ctl_elem_value *ucontrol)
{
	struct snd_soc_component *component =
		snd_soc_dapm_kcontrol_to_component(kcontrol);
	struct mt6328_codec_priv *priv = snd_soc_component_get_drvdata(component);
	int value = ucontrol->value.enumerated.item[0];

	if (value < 0 || value >= ARRAY_SIZE(mt6328_output_text))
		return -EINVAL;

	if (value != priv->output) {
		priv->output = value;
		mt6328_set_output(priv);
	}

	return 0;
}

static const struct snd_kcontrol_new mt6328_output_mux[] = {
	SOC_DAPM_ENUM_EXT("Output", mt6328_output_enum,
			  mt6328_output_get, mt6328_output_put),
};

static const struct snd_soc_dapm_widget mt6328_dapm_widgets[] = {
	SND_SOC_DAPM_DAC_E("DAC", NULL, SND_SOC_NOPM, 0, 0,
			   mt6328_dac_event,
			   SND_SOC_DAPM_PRE_PMU | SND_SOC_DAPM_POST_PMD),
	SND_SOC_DAPM_DEMUX("Output Route", SND_SOC_NOPM, 0, 0,
			   mt6328_output_mux),
	SND_SOC_DAPM_OUTPUT("Headphone"),
	SND_SOC_DAPM_OUTPUT("Earpiece"),
};

static const struct snd_soc_dapm_route mt6328_dapm_routes[] = {
	{ "Output Route", NULL, "DAC" },
	{ "Headphone", "Headphone", "Output Route" },
	{ "Earpiece", "Earpiece", "Output Route" },
	{ "DAC", NULL, "Playback" },
};

static int mt6328_component_probe(struct snd_soc_component *component)
{
	struct mt6328_codec_priv *priv = snd_soc_component_get_drvdata(component);

	priv->rate = 48000;

	return 0;
}

static const struct snd_soc_component_driver mt6328_component = {
	.name = "mt6328-codec",
	.probe = mt6328_component_probe,
	.dapm_widgets = mt6328_dapm_widgets,
	.num_dapm_widgets = ARRAY_SIZE(mt6328_dapm_widgets),
	.dapm_routes = mt6328_dapm_routes,
	.num_dapm_routes = ARRAY_SIZE(mt6328_dapm_routes),
};

static int mt6328_codec_hw_params(struct snd_pcm_substream *substream,
				  struct snd_pcm_hw_params *params,
				  struct snd_soc_dai *dai)
{
	struct snd_soc_component *component = dai->component;
	struct mt6328_codec_priv *priv = snd_soc_component_get_drvdata(component);

	priv->rate = params_rate(params);
	(void)substream;

	return 0;
}

static const struct snd_soc_dai_ops mt6328_dai_ops = {
	.hw_params = mt6328_codec_hw_params,
};

static struct snd_soc_dai_driver mt6328_dai = {
	.name = "mt6328-hifi",
	.playback = {
		.stream_name = "Playback",
		.channels_min = 1,
		.channels_max = 2,
		.rates = SNDRV_PCM_RATE_8000_48000,
		.formats = SNDRV_PCM_FMTBIT_S16_LE,
	},
	.ops = &mt6328_dai_ops,
};

static int mt6328_codec_parse_dt(struct mt6328_codec_priv *priv,
				 struct platform_device *pdev)
{
	priv->vaud28 = devm_regulator_get(&pdev->dev, "vaud28");
	if (IS_ERR(priv->vaud28))
		return PTR_ERR(priv->vaud28);

	return 0;
}

static int mt6328_codec_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *np;
	struct platform_device *pwrap;
	struct mt6328_codec_priv *priv;
	int ret;

	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!priv)
		return -ENOMEM;

	priv->dev = dev;
	platform_set_drvdata(pdev, priv);

	ret = mt6328_codec_parse_dt(priv, pdev);
	if (ret)
		return ret;

	np = of_parse_phandle(dev->of_node, "mediatek,pwrap-regmap", 0);
	if (!np)
		return dev_err_probe(dev, -EINVAL,
				     "mediatek,pwrap-regmap is missing\n");

	pwrap = of_find_device_by_node(np);
	of_node_put(np);
	if (!pwrap)
		return dev_err_probe(dev, -EPROBE_DEFER,
				     "pwrap device not available\n");

	priv->regmap = dev_get_regmap(&pwrap->dev, NULL);
	put_device(&pwrap->dev);
	if (!priv->regmap)
		return dev_err_probe(dev, -EPROBE_DEFER,
				     "pwrap regmap not available\n");

	return devm_snd_soc_register_component(dev, &mt6328_component,
					     &mt6328_dai, 1);
}

static const struct of_device_id mt6328_codec_of_match[] = {
	{ .compatible = "mediatek,mt6328-audio-codec" },
	{ }
};
MODULE_DEVICE_TABLE(of, mt6328_codec_of_match);

static struct platform_driver mt6328_codec_driver = {
	.probe = mt6328_codec_probe,
	.driver = {
		.name = "mt6328-codec",
		.of_match_table = mt6328_codec_of_match,
	},
};
module_platform_driver(mt6328_codec_driver);

MODULE_DESCRIPTION("MT6328 PMIC audio codec driver (MT6735)");
MODULE_LICENSE("GPL");
