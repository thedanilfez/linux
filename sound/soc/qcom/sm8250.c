// SPDX-License-Identifier: GPL-2.0
// Copyright (c) 2020, Linaro Limited

#include <dt-bindings/sound/qcom,q6afe.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <sound/soc.h>
#include <sound/soc-dapm.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>
#include <linux/soundwire/sdw.h>
#include <sound/jack.h>
#include <linux/input-event-codes.h>
#include "qdsp6/q6afe.h"
#include "common.h"
#include "usb_offload_utils.h"
#include "sdw.h"

#define MI2S_BCLK_RATE		1536000

struct sm8250_snd_data {
	bool stream_prepared[AFE_PORT_MAX];
	struct snd_soc_card *card;
	struct snd_soc_jack jack;
	struct snd_soc_jack usb_offload_jack;
	bool usb_offload_jack_setup;
	struct snd_soc_jack dp_jack;
	bool jack_setup;
};

static int sm8250_snd_init(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	switch (cpu_dai->id) {
	case DISPLAY_PORT_RX:
		return qcom_snd_dp_jack_setup(rtd, &data->dp_jack, 0);
	case USB_RX:
		return qcom_snd_usb_offload_jack_setup(rtd, &data->usb_offload_jack,
						       &data->usb_offload_jack_setup);
	case RX_CODEC_DMA_RX_0:
		/*
		 * The RX macro digital gain goes up to +40 dB. Userspace that
		 * maps full volume to the top of the range (PipeWire, PulseAudio)
		 * would clip there, so stop the interpolator gains at 0 dB.
		 */
		snd_soc_limit_volume(rtd->card, "RX_RX0 Digital Volume", 84);
		snd_soc_limit_volume(rtd->card, "RX_RX1 Digital Volume", 84);
		snd_soc_limit_volume(rtd->card, "RX_RX2 Digital Volume", 84);
		fallthrough;
	default:
		return qcom_snd_wcd_jack_setup(rtd, &data->jack, &data->jack_setup);
	}
}

static void sm8250_snd_exit(struct snd_soc_pcm_runtime *rtd)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	switch (cpu_dai->id) {
	case USB_RX:
		qcom_snd_usb_offload_jack_remove(rtd,
						 &data->usb_offload_jack_setup);
		break;
	case LPI_MI2S_RX_0:
	case TX_CODEC_DMA_TX_0:
	case TX_CODEC_DMA_TX_1:
	case TX_CODEC_DMA_TX_2:
	case TX_CODEC_DMA_TX_3:
		qcom_snd_headset_jack_cleanup(rtd);
		break;
	default:
		break;
	}
}

static int sm8250_be_hw_params_fixup(struct snd_soc_pcm_runtime *rtd,
				     struct snd_pcm_hw_params *params)
{
	struct snd_interval *rate = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_RATE);
	struct snd_interval *channels = hw_param_interval(params,
					SNDRV_PCM_HW_PARAM_CHANNELS);
	struct snd_mask *fmt = hw_param_mask(params, SNDRV_PCM_HW_PARAM_FORMAT);

	rate->min = rate->max = 48000;
	channels->min = channels->max = 2;
	/* WCD9375 sends the enabled decimators, not an unconditional stereo pair. */
	if (of_machine_is_compatible("xiaomi,sweet") &&
	    snd_soc_rtd_to_cpu(rtd, 0)->id == TX_CODEC_DMA_TX_3) {
		struct snd_soc_dai *codec_dai;
		unsigned int tx_num = 0, rx_num = 0;
		unsigned int tx_slot[32] = {}, rx_slot[32] = {};
		int i, ret;

		for_each_rtd_codec_dais(rtd, i, codec_dai) {
			/* Query TX-MACRO only; SoundWire codecs return port bitmaps. */
			if (strcmp(codec_dai->component->name, "TX-MACRO"))
				continue;
			ret = snd_soc_dai_get_channel_map(codec_dai, &tx_num, tx_slot,
							 &rx_num, rx_slot);
			if (ret && ret != -ENOTSUPP)
				return ret;
		}
		if (tx_num) {
			channels->min = channels->max = tx_num;
			ret = snd_soc_dai_set_channel_map(snd_soc_rtd_to_cpu(rtd, 0),
							tx_num, tx_slot, 0, NULL);
			if (ret)
				return ret;
		}
	}
	snd_mask_none(fmt);
	snd_mask_set_format(fmt, SNDRV_PCM_FORMAT_S16_LE);

	return 0;
}

static int sm8250_mi2s_clock(unsigned int id)
{
	switch (id) {
	case PRIMARY_MI2S_RX:
		return Q6AFE_LPASS_CLK_ID_PRI_MI2S_IBIT;
	case SECONDARY_MI2S_RX:
		return Q6AFE_LPASS_CLK_ID_SEC_MI2S_IBIT;
	case TERTIARY_MI2S_RX:
		return Q6AFE_LPASS_CLK_ID_TER_MI2S_IBIT;
	case QUINARY_MI2S_RX:
		return Q6AFE_LPASS_CLK_ID_QUI_MI2S_IBIT;
	case SENARY_MI2S_RX:
		return Q6AFE_LPASS_CLK_ID_SEN_MI2S_IBIT;
	case LPI_MI2S_RX_0:
		return Q6AFE_LPASS_CLK_ID_INT0_MI2S_IBIT;
	case LPI_MI2S_TX_3:
		return Q6AFE_LPASS_CLK_ID_INT3_MI2S_IBIT;
	default:
		return -1;
	}
}

static int sm8250_snd_startup(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct snd_soc_dai *codec_dai;
	unsigned int codec_fmt = SND_SOC_DAIFMT_BC_FC |
		SND_SOC_DAIFMT_NB_NF | SND_SOC_DAIFMT_I2S;
	int clk = sm8250_mi2s_clock(cpu_dai->id);
	int i, ret;

	if (clk < 0)
		return qcom_snd_sdw_startup(substream);

	ret = snd_soc_dai_set_sysclk(cpu_dai, clk, MI2S_BCLK_RATE,
				     substream->stream);
	if (ret)
		return ret;
	ret = snd_soc_dai_set_fmt(cpu_dai, SND_SOC_DAIFMT_BP_FP);
	if (ret)
		goto disable_clock;
	for_each_rtd_codec_dais(rtd, i, codec_dai) {
		ret = snd_soc_dai_set_fmt(codec_dai, codec_fmt);
		if (ret && ret != -ENOTSUPP)
			goto disable_clock;
	}
	return 0;

disable_clock:
	snd_soc_dai_set_sysclk(cpu_dai, clk, 0, substream->stream);
	return ret;
}

static void sm8250_snd_shutdown(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	int clk = sm8250_mi2s_clock(cpu_dai->id);

	if (clk >= 0)
		snd_soc_dai_set_sysclk(cpu_dai, clk, 0, substream->stream);
	qcom_snd_sdw_shutdown(substream);
}

static int sm8250_snd_prepare(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);

	return qcom_snd_sdw_prepare(substream, &data->stream_prepared[cpu_dai->id]);
}

static int sm8250_snd_hw_free(struct snd_pcm_substream *substream)
{
	struct snd_soc_pcm_runtime *rtd = snd_soc_substream_to_rtd(substream);
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(rtd->card);
	struct snd_soc_dai *cpu_dai = snd_soc_rtd_to_cpu(rtd, 0);

	return qcom_snd_sdw_hw_free(substream, &data->stream_prepared[cpu_dai->id]);
}

static const struct snd_soc_ops sm8250_be_ops = {
	.startup = sm8250_snd_startup,
	.shutdown = sm8250_snd_shutdown,
	.hw_free = sm8250_snd_hw_free,
	.prepare = sm8250_snd_prepare,
};

static void sm8250_add_be_ops(struct snd_soc_card *card)
{
	struct snd_soc_dai_link *link;
	int i;

	for_each_card_prelinks(card, i, link) {
		if (link->no_pcm == 1) {
			link->init = sm8250_snd_init;
			link->exit = sm8250_snd_exit;
			link->be_hw_params_fixup = sm8250_be_hw_params_fixup;
			link->ops = &sm8250_be_ops;
		}
	}
}

static int sm8250_snd_remove(struct snd_soc_card *card)
{
	struct sm8250_snd_data *data = snd_soc_card_get_drvdata(card);

	memset(data->stream_prepared, 0, sizeof(data->stream_prepared));
	data->jack_setup = false;

	return 0;
}

static int sm8250_platform_probe(struct platform_device *pdev)
{
	struct snd_soc_card *card;
	struct sm8250_snd_data *data;
	struct device *dev = &pdev->dev;
	int ret;

	card = devm_kzalloc_obj(dev, *card);
	if (!card)
		return -ENOMEM;

	card->owner = THIS_MODULE;
	/* Allocate the private data */
	data = devm_kzalloc_obj(dev, *data);
	if (!data)
		return -ENOMEM;

	card->dev = dev;
	card->remove = sm8250_snd_remove;
	dev_set_drvdata(dev, card);
	snd_soc_card_set_drvdata(card, data);
	ret = qcom_snd_parse_of(card);
	if (ret)
		return ret;

	card->driver_name = of_device_get_match_data(dev);
	sm8250_add_be_ops(card);
	return devm_snd_soc_register_card(dev, card);
}

static const struct of_device_id snd_sm8250_dt_match[] = {
	{ .compatible = "fairphone,fp4-sndcard", .data = "sm7225" },
	{ .compatible = "fairphone,fp5-sndcard", .data = "qcm6490" },
	{ .compatible = "motorola,dubai-sndcard", .data = "sm7325" },
	{ .compatible = "qcom,qrb2210-sndcard", .data = "qcm2290" },
	{ .compatible = "qcom,qrb4210-rb2-sndcard", .data = "sm4250" },
	{ .compatible = "qcom,qrb5165-rb5-sndcard", .data = "sm8250" },
	{ .compatible = "qcom,sdm660-sndcard", .data = "sdm660" },
	{ .compatible = "qcom,sm8250-sndcard", .data = "sm8250" },
	{}
};

MODULE_DEVICE_TABLE(of, snd_sm8250_dt_match);

static struct platform_driver snd_sm8250_driver = {
	.probe  = sm8250_platform_probe,
	.driver = {
		.name = "snd-sm8250",
		.of_match_table = snd_sm8250_dt_match,
	},
};
module_platform_driver(snd_sm8250_driver);
MODULE_AUTHOR("Srinivas Kandagatla <srinivas.kandagatla@linaro.org");
MODULE_DESCRIPTION("SM8250 ASoC Machine Driver");
MODULE_LICENSE("GPL");
