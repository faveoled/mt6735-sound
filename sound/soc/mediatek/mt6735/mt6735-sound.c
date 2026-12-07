// SPDX-License-Identifier: GPL-2.0
//
// MT6735 sound card: AFE DL1 -> MT6328 DAC -> speaker.

#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>

#include <sound/soc.h>

SND_SOC_DAILINK_DEFS(multimedia1,
	DAILINK_COMP_ARRAY(COMP_CPU("DL1")),
	DAILINK_COMP_ARRAY(COMP_CODEC(NULL, "mt6328-hifi")),
	DAILINK_COMP_ARRAY(COMP_EMPTY()));

static struct snd_soc_dai_link mt6735_dai_links[] = {
	{
		.name = "MultiMedia1",
		.stream_name = "MultiMedia1",
		.playback_only = 1,
		SND_SOC_DAILINK_REG(multimedia1),
	},
};

static struct snd_soc_card mt6735_card = {
	.name = "mt6735-mt6328",
	.owner = THIS_MODULE,
	.dai_link = mt6735_dai_links,
	.num_links = ARRAY_SIZE(mt6735_dai_links),
};

static int mt6735_sound_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card = &mt6735_card;
	struct device_node *platform_node, *codec_node;
	int ret;

	card->dev = &pdev->dev;

	platform_node = of_parse_phandle(pdev->dev.of_node,
					 "mediatek,platform", 0);
	if (!platform_node)
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "mediatek,platform is missing\n");

	codec_node = of_parse_phandle(pdev->dev.of_node,
				      "mediatek,audio-codec", 0);
	if (!codec_node) {
		of_node_put(platform_node);
		return dev_err_probe(&pdev->dev, -EINVAL,
				     "mediatek,audio-codec is missing\n");
	}

	mt6735_dai_links[0].platforms->of_node = platform_node;
	mt6735_dai_links[0].codecs->of_node = codec_node;

	ret = devm_snd_soc_register_card(&pdev->dev, card);

	of_node_put(codec_node);
	of_node_put(platform_node);

	if (ret)
		dev_err(&pdev->dev, "failed to register sound card (%d)\n", ret);
	return ret;
}

static const struct of_device_id mt6735_sound_of_match[] = {
	{ .compatible = "mediatek,mt6735-mt6328-sound", },
	{},
};
MODULE_DEVICE_TABLE(of, mt6735_sound_of_match);

static struct platform_driver mt6735_sound_driver = {
	.driver = {
		.name = "mt6735-mt6328-sound",
		.of_match_table = mt6735_sound_of_match,
	},
	.probe = mt6735_sound_probe,
};

module_platform_driver(mt6735_sound_driver);

MODULE_DESCRIPTION("MT6735 MT6328 ALSA SoC machine driver");
MODULE_LICENSE("GPL");
