// SPDX-License-Identifier: GPL-2.0
//
// Mediatek ALSA SoC AFE driver for MT6735 (DL1 playback path).

#include <linux/clk.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/regmap.h>

#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <sound/soc.h>

#include "mt6735-reg.h"
#include "../common/mtk-afe-fe-dai.h"
#include "../common/mtk-afe-platform-driver.h"
#include "../common/mtk-base-afe.h"

enum mt6735_afe_clk {
	MT6735_CLK_AUDIO_SEL,
	MT6735_CLK_AUDINTBUS_SEL,
	MT6735_CLK_INFRA_AUDIO,
	MT6735_CLK_NUM,
};

static const char * const mt6735_afe_clk_names[MT6735_CLK_NUM] = {
	"audio_sel", "aud_intbus_sel", "infra_audio",
};

struct mt6735_afe_priv {
	struct clk **clks;
};

static unsigned int mt6735_general_rate_transform(struct device *dev,
						   unsigned int rate)
{
	switch (rate) {
	case 8000:
		return MT6735_AFE_RATE_8K;
	case 11025:
		return MT6735_AFE_RATE_11K;
	case 12000:
		return MT6735_AFE_RATE_12K;
	case 16000:
		return MT6735_AFE_RATE_16K;
	case 22050:
		return MT6735_AFE_RATE_22K;
	case 24000:
		return MT6735_AFE_RATE_24K;
	case 32000:
		return MT6735_AFE_RATE_32K;
	case 44100:
		return MT6735_AFE_RATE_44K;
	case 48000:
		return MT6735_AFE_RATE_48K;
	default:
		dev_warn(dev, "unsupported rate %u, using 48000 Hz\n", rate);
		return MT6735_AFE_RATE_48K;
	}
}

/* Downlink SRC / PMIC new-interface rate index (differs from AFE_DAC_CON1). */
static unsigned int mt6735_src_rate_transform(struct device *dev,
					      unsigned int rate)
{
	switch (rate) {
	case 8000:
		return MT6735_SRC_RATE_8K;
	case 11025:
		return MT6735_SRC_RATE_11K;
	case 12000:
		return MT6735_SRC_RATE_12K;
	case 16000:
		return MT6735_SRC_RATE_16K;
	case 22050:
		return MT6735_SRC_RATE_22K;
	case 24000:
		return MT6735_SRC_RATE_24K;
	case 32000:
		return MT6735_SRC_RATE_32K;
	case 44100:
		return MT6735_SRC_RATE_44K;
	case 48000:
		return MT6735_SRC_RATE_48K;
	default:
		dev_warn(dev, "unsupported rate %u, using 48000 Hz\n", rate);
		return MT6735_SRC_RATE_48K;
	}
}

static struct device *mt6735_afe_dev(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_component *component =
		snd_soc_rtdcom_lookup(rtd, AFE_PCM_NAME);

	return component ? component->dev : NULL;
}

static int mt6735_afe_enable_clock(struct mtk_base_afe *afe)
{
	struct mt6735_afe_priv *priv = afe->platform_priv;
	int i, ret;

	for (i = 0; i < MT6735_CLK_NUM; i++) {
		ret = clk_prepare_enable(priv->clks[i]);
		if (ret) {
			while (--i >= 0)
				clk_disable_unprepare(priv->clks[i]);
			return ret;
		}
	}

	return 0;
}

static void mt6735_afe_disable_clock(struct mtk_base_afe *afe)
{
	struct mt6735_afe_priv *priv = afe->platform_priv;
	int i;

	for (i = MT6735_CLK_NUM - 1; i >= 0; i--)
		clk_disable_unprepare(priv->clks[i]);
}

static const struct snd_pcm_hardware mt6735_afe_hardware = {
	.info = SNDRV_PCM_INFO_MMAP |
		SNDRV_PCM_INFO_INTERLEAVED |
		SNDRV_PCM_INFO_MMAP_VALID,
	.formats = SNDRV_PCM_FMTBIT_S16_LE,
	.period_bytes_min = 256,
	.period_bytes_max = 8 * 1024,
	.periods_min = 2,
	.periods_max = 8,
	.buffer_bytes_max = 32 * 1024,
	.fifo_size = 0,
};

static int mt6735_memif_fs(struct snd_pcm_substream *substream,
			   unsigned int rate)
{
	return mt6735_general_rate_transform(mt6735_afe_dev(substream), rate);
}

static int mt6735_irq_fs(struct snd_pcm_substream *substream,
			 unsigned int rate)
{
	return mt6735_general_rate_transform(mt6735_afe_dev(substream), rate);
}

static const struct mtk_base_memif_data memif_data[] = {
	[0] = {
		.name = "DL1",
		.id = 0,
		.reg_ofs_base = AFE_DL1_BASE,
		.reg_ofs_cur = AFE_DL1_CUR,
		.reg_ofs_end = AFE_DL1_END,
		.fs_reg = AFE_DAC_CON1,
		.fs_shift = DL1_MODE_SFT,
		.fs_maskbit = DL1_MODE_MASK,
		.mono_reg = AFE_DAC_CON1,
		.mono_shift = DL1_MONO_SFT,
		.enable_reg = AFE_DAC_CON0,
		.enable_shift = DL1_ON_SFT,
		.hd_reg = AFE_MEMIF_PBUF_SIZE,
		.hd_shift = DL1_PBUF_SFT,
		.hd_align_reg = -1,
		.msb_reg = -1,
		.agent_disable_reg = -1,
		.pbuf_reg = -1,
		.minlen_reg = -1,
	},
};

static const struct mtk_base_irq_data irq_data[] = {
	[0] = {
		.id = 0,
		.irq_cnt_reg = AFE_IRQ_MCU_CNT1,
		.irq_cnt_shift = 0,
		.irq_cnt_maskbit = 0xffffffff,
		.irq_fs_reg = AFE_IRQ_MCU_CON,
		.irq_fs_shift = IRQ1_FS_SFT,
		.irq_fs_maskbit = IRQ1_FS_MASK,
		.irq_en_reg = AFE_IRQ_MCU_CON,
		.irq_en_shift = IRQ1_EN_SFT,
		.irq_clr_reg = AFE_IRQ_MCU_CLR,
		.irq_clr_shift = IRQ1_CLR_SFT,
		.irq_status_shift = IRQ1_CLR_SFT,
	},
};

static void mt6735_afe_set_dac_path(struct mtk_base_afe *afe,
				    unsigned int rate)
{
	struct regmap *map = afe->regmap;
	unsigned int general = mt6735_general_rate_transform(afe->dev, rate);
	unsigned int src = mt6735_src_rate_transform(afe->dev, rate);
	unsigned int val;

	/* 16-bit samples on the O03/O04 DAC outputs. */
	regmap_update_bits(map, AFE_CONN_24BIT,
			   AFE_CONN_24BIT_O03 | AFE_CONN_24BIT_O04, 0);
	/* I05 -> O03 (left), I06 -> O04 (right): DL1 to I2S/DAC. */
	regmap_update_bits(map, AFE_CONN1,
			   AFE_CONN1_DL1L_TO_DACL, AFE_CONN1_DL1L_TO_DACL);
	regmap_update_bits(map, AFE_CONN2,
			   AFE_CONN2_DL1R_TO_DACR, AFE_CONN2_DL1R_TO_DACR);

	/* DAC-side sample rate, independent of the DL1 memory interface. */
	regmap_update_bits(map, AFE_DAC_CON1,
			   I2S_MODE_MASK << I2S_MODE_SFT,
			   general << I2S_MODE_SFT);

	regmap_write(map, AFE_ADDA_PREDIS_CON0, 0);
	regmap_write(map, AFE_ADDA_PREDIS_CON1, 0);

	/* Downlink SRC2: 16-bit, I2S format, no LR swap/inversion. */
	val = FIELD_PREP(AFE_ADDA_DL_SRC2_CON0_RATE_MASK, src) |
	      FIELD_PREP(AFE_ADDA_DL_SRC2_CON0_SDM_MASK, 0x3) |
	      FIELD_PREP(AFE_ADDA_DL_SRC2_CON0_GAIN_MASK, 0x3) |
	      AFE_ADDA_DL_SRC2_CON0_ATTEN;
	regmap_write(map, AFE_ADDA_DL_SRC2_CON0, val);
	/* Filter coefficient from downstream SetDLSrc2(); no field names. */
	regmap_write(map, AFE_ADDA_DL_SRC2_CON1, 0xf74f0000);
	regmap_write(map, AFE_I2S_CON1,
		     FIELD_PREP(AFE_I2S_CON1_RATE_MASK, general) |
		     AFE_I2S_CON1_I2S_FMT);

	/* Enable the DAC and the audio/speech gain path. */
	regmap_update_bits(map, AFE_ADDA_DL_SRC2_CON0,
			   AFE_ADDA_DL_SRC2_CON0_ENABLE,
			   AFE_ADDA_DL_SRC2_CON0_ENABLE);
	regmap_update_bits(map, AFE_I2S_CON1,
			   AFE_I2S_CON1_ENABLE, AFE_I2S_CON1_ENABLE);
	regmap_update_bits(map, AFE_ADDA_UL_DL_CON0, BIT(0), BIT(0));
	regmap_update_bits(map, AFE_DAC_CON0, BIT(I2S_DAC_ON_SFT),
			   BIT(I2S_DAC_ON_SFT));
	/* Global AFE run bit; downstream's EnableAfe(true). */
	regmap_update_bits(map, AFE_DAC_CON0, BIT(AFE_ON_SFT),
			   BIT(AFE_ON_SFT));
}

static int mt6735_afe_prepare(struct snd_pcm_substream *substream,
			      struct snd_soc_dai *dai)
{
	struct mtk_base_afe *afe = snd_soc_dai_get_drvdata(dai);
	int ret;

	ret = mtk_afe_fe_prepare(substream, dai);
	if (ret)
		return ret;

	mt6735_afe_set_dac_path(afe, substream->runtime->rate);
	return 0;
}

static const struct snd_soc_dai_ops mt6735_afe_dai_ops = {
	.startup = mtk_afe_fe_startup,
	.shutdown = mtk_afe_fe_shutdown,
	.hw_params = mtk_afe_fe_hw_params,
	.hw_free = mtk_afe_fe_hw_free,
	.prepare = mt6735_afe_prepare,
	.trigger = mtk_afe_fe_trigger,
};

static struct snd_soc_dai_driver mt6735_afe_dais[] = {
	{
		.name = "DL1",
		.id = 0,
		.playback = {
			.stream_name = "DL1",
			.channels_min = 1,
			.channels_max = 2,
			.rates = SNDRV_PCM_RATE_8000_48000,
			.formats = SNDRV_PCM_FMTBIT_S16_LE,
		},
		.ops = &mt6735_afe_dai_ops,
	},
};

static const struct snd_soc_component_driver mt6735_afe_dai_component = {
	.name = "mt6735-afe-dai",
	.suspend = mtk_afe_suspend,
	.resume = mtk_afe_resume,
};

static irqreturn_t mt6735_afe_irq_handler(int irq, void *arg)
{
	struct mtk_base_afe *afe = arg;
	unsigned int status;

	regmap_read(afe->regmap, AFE_IRQ_MCU_STATUS, &status);
	if (!(status & BIT(IRQ1_CLR_SFT)))
		return IRQ_NONE;

	if (afe->memif[0].substream)
		snd_pcm_period_elapsed(afe->memif[0].substream);

	regmap_write(afe->regmap, AFE_IRQ_MCU_CLR, BIT(IRQ1_CLR_SFT));
	return IRQ_HANDLED;
}

static void mt6735_afe_hw_init(struct mtk_base_afe *afe)
{
	/* Clock/power gating: bit14 enables the AFE, bit6 must be clear for
	 * the I2S/DAC clock to run (same mask as downstream AudDrv_Clk_On).
	 */
	regmap_update_bits(afe->regmap, AUDIO_TOP_CON0,
			   AUDIO_TOP_CON0_AUDIO_MASK,
			   AUDIO_TOP_CON0_AFE_EN);

	/* Route IRQ1 to the MCU and clear stale status. */
	regmap_write(afe->regmap, AFE_IRQ_MCU_CLR, AFE_IRQ_MCU_CLR_ALL);
	regmap_update_bits(afe->regmap, AFE_IRQ_MCU_EN,
			   BIT(IRQ1_EN_SFT), BIT(IRQ1_EN_SFT));

	/* Start with AFE disabled; the DAC path is configured in prepare()
	 * and the memory interface/global bits are set on trigger.
	 */
	regmap_update_bits(afe->regmap, AFE_DAC_CON0, BIT(AFE_ON_SFT), 0);
}

static int mt6735_afe_runtime_suspend(struct device *dev)
{
	struct mtk_base_afe *afe = dev_get_drvdata(dev);

	regmap_update_bits(afe->regmap, AFE_DAC_CON0, BIT(AFE_ON_SFT), 0);
	mt6735_afe_disable_clock(afe);
	return 0;
}

static int mt6735_afe_runtime_resume(struct device *dev)
{
	struct mtk_base_afe *afe = dev_get_drvdata(dev);
	int ret;

	ret = mt6735_afe_enable_clock(afe);
	if (ret)
		return ret;

	mt6735_afe_hw_init(afe);
	return 0;
}

static const struct regmap_config mt6735_afe_regmap_config = {
	.name = "mt6735-afe",
	.reg_bits = 32,
	.reg_stride = 4,
	.val_bits = 32,
	.max_register = AFE_MAX_REGISTER,
};

static int mt6735_afe_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct mtk_base_afe *afe;
	struct mt6735_afe_priv *priv;
	struct mtk_base_afe_dai *dai;
	int i, irq, ret;

	afe = devm_kzalloc(dev, sizeof(*afe), GFP_KERNEL);
	priv = devm_kzalloc(dev, sizeof(*priv), GFP_KERNEL);
	if (!afe || !priv)
		return -ENOMEM;

	afe->dev = dev;
	afe->platform_priv = priv;
	platform_set_drvdata(pdev, afe);

	priv->clks = devm_kcalloc(dev, MT6735_CLK_NUM,
				  sizeof(*priv->clks), GFP_KERNEL);
	if (!priv->clks)
		return -ENOMEM;

	for (i = 0; i < MT6735_CLK_NUM; i++) {
		priv->clks[i] = devm_clk_get(dev, mt6735_afe_clk_names[i]);
		if (IS_ERR(priv->clks[i]))
			return dev_err_probe(dev, PTR_ERR(priv->clks[i]),
					     "failed to get %s clock\n",
					     mt6735_afe_clk_names[i]);
	}

	afe->base_addr = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(afe->base_addr)) {
		ret = PTR_ERR(afe->base_addr);
		goto err_clk;
	}

	afe->regmap = devm_regmap_init_mmio(dev, afe->base_addr,
					    &mt6735_afe_regmap_config);
	if (IS_ERR(afe->regmap)) {
		ret = PTR_ERR(afe->regmap);
		goto err_clk;
	}

	afe->memif_size = ARRAY_SIZE(memif_data);
	afe->memif = devm_kcalloc(dev, afe->memif_size, sizeof(*afe->memif),
				  GFP_KERNEL);
	if (!afe->memif) {
		ret = -ENOMEM;
		goto err_clk;
	}
	for (i = 0; i < afe->memif_size; i++) {
		afe->memif[i].data = &memif_data[i];
		afe->memif[i].irq_usage = -1;
	}

	afe->irqs_size = ARRAY_SIZE(irq_data);
	afe->irqs = devm_kcalloc(dev, afe->irqs_size, sizeof(*afe->irqs),
				 GFP_KERNEL);
	if (!afe->irqs) {
		ret = -ENOMEM;
		goto err_clk;
	}
	for (i = 0; i < afe->irqs_size; i++)
		afe->irqs[i].irq_data = &irq_data[i];

	mutex_init(&afe->irq_alloc_lock);

	irq = platform_get_irq(pdev, 0);
	if (irq < 0) {
		ret = irq;
		goto err_clk;
	}
	ret = devm_request_irq(dev, irq, mt6735_afe_irq_handler,
			       IRQF_TRIGGER_NONE, "mt6735-afe", afe);
	if (ret) {
		dev_err(dev, "failed to request AFE IRQ\n");
		goto err_clk;
	}

	INIT_LIST_HEAD(&afe->sub_dais);

	dai = devm_kzalloc(dev, sizeof(*dai), GFP_KERNEL);
	if (!dai) {
		ret = -ENOMEM;
		goto err_clk;
	}
	dai->dai_drivers = mt6735_afe_dais;
	dai->num_dai_drivers = ARRAY_SIZE(mt6735_afe_dais);
	INIT_LIST_HEAD(&dai->list);
	list_add(&dai->list, &afe->sub_dais);

	ret = mtk_afe_combine_sub_dai(afe);
	if (ret)
		goto err_clk;

	afe->mtk_afe_hardware = &mt6735_afe_hardware;
	afe->memif_fs = mt6735_memif_fs;
	afe->irq_fs = mt6735_irq_fs;
	afe->preallocate_buffers = true;
	afe->runtime_suspend = mt6735_afe_runtime_suspend;
	afe->runtime_resume = mt6735_afe_runtime_resume;

	pm_runtime_enable(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);

	ret = pm_runtime_get_sync(dev);
	if (ret < 0)
		goto err_pm;

	ret = devm_snd_soc_register_component(dev, &mtk_afe_pcm_platform,
					      NULL, 0);
	if (ret) {
		dev_err(dev, "failed to register AFE platform component\n");
		goto err_pm;
	}

	ret = devm_snd_soc_register_component(dev,
					     &mt6735_afe_dai_component,
					     afe->dai_drivers,
					     afe->num_dai_drivers);
	if (ret) {
		dev_err(dev, "failed to register AFE DAI component\n");
		goto err_pm;
	}

	pm_runtime_put_autosuspend(dev);

	dev_info(dev, "MT6735 AFE initialised (DL1 playback)\n");
	return 0;

err_pm:
	pm_runtime_put_sync(dev);
	pm_runtime_disable(dev);
	return ret;

err_clk:
	return ret;
}

static void mt6735_afe_remove(struct platform_device *pdev)
{
	pm_runtime_disable(&pdev->dev);
	if (!pm_runtime_status_suspended(&pdev->dev))
		mt6735_afe_runtime_suspend(&pdev->dev);
}

static const struct of_device_id mt6735_afe_of_match[] = {
	{ .compatible = "mediatek,mt6735-afe", },
	{},
};
MODULE_DEVICE_TABLE(of, mt6735_afe_of_match);

static const struct dev_pm_ops mt6735_afe_pm_ops = {
	RUNTIME_PM_OPS(mt6735_afe_runtime_suspend,
		       mt6735_afe_runtime_resume, NULL)
};

static struct platform_driver mt6735_afe_driver = {
	.driver = {
		.name = "mt6735-afe",
		.of_match_table = mt6735_afe_of_match,
		.pm = pm_ptr(&mt6735_afe_pm_ops),
	},
	.probe = mt6735_afe_probe,
	.remove = mt6735_afe_remove,
};

module_platform_driver(mt6735_afe_driver);

MODULE_DESCRIPTION("Mediatek MT6735 AFE ALSA SoC driver");
MODULE_LICENSE("GPL");
