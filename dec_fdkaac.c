/*
 *			GPAC - Multimedia Framework C SDK
 *
 *  This file is part of GPAC / xHE-AAC (USAC) decoder filter, based on the
 *  Fraunhofer FDK AAC Codec Library (https://github.com/mstorsjo/fdk-aac).
 *
 *  A link in a chain, like libalac: xHE-AAC lives in an MP4/M4A container,
 *  which isobmff already demuxes. When the AudioSpecificConfig announces
 *  object type 42, isobmff emits a GF_CODECID_USAC pid with that config as
 *  decoder config (isoffin_load.c). This filter takes that pid and outputs
 *  raw 16-bit PCM; it never sees the container.
 *
 *  Only USAC is claimed. Plain AAC, HE-AAC and HE-AACv2 stay with libfaad,
 *  which is what GF_CODECID_AAC_MPEG4 already routes to.
 *
 *  Loudness normalisation, MPEG-D DRC and the limiter are switched off: the
 *  output is the coded signal, as ffmpeg's decoder gives it. FDK's own
 *  defaults would normalise to -24 dBFS, and the page has no way to pass a
 *  filter argument (with= only names modules), so a playback-oriented default
 *  could never be turned off.
 */

#include <gpac/filters.h>
#include <gpac/constants.h>
#include <string.h>
#include <stdlib.h>

#include "aacdecoder_lib.h"

/* USAC frames are 768 or 1024 core samples, at most 4096 output samples per
   channel with 4:1 eSBR; 8 channels is the most this filter announces. */
#define FDKAAC_MAX_FRAME 4096
#define FDKAAC_MAX_CH 8

typedef struct
{
	GF_FilterPid *ipid, *opid;
	u32 cfg_crc;

	HANDLE_AACDECODER dec;
	u32 sample_rate, nb_chan;
	/* decoder delay still to drop (CStreamInfo.outputDelay, read on the first
	   decoded frame), and the output position in samples */
	u32 to_skip;
	Bool delay_read;
	/* priming announced by the container (edit list media_time, which
	   isobmff turns into a negative GF_PROP_PID_DELAY), in priming_ts units */
	u64 priming;
	u32 priming_ts;
	u64 out_pos;
	INT_PCM pcm[FDKAAC_MAX_FRAME * FDKAAC_MAX_CH];
} GF_FDKAACDecCtx;

static void fdkaacdec_reset(GF_FDKAACDecCtx *ctx)
{
	if (ctx->dec)
	{
		aacDecoder_Close(ctx->dec);
		ctx->dec = NULL;
	}
}

static void fdkaacdec_set_output(GF_FDKAACDecCtx *ctx)
{
	u64 layout = 0;
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_SAMPLE_RATE, &PROP_UINT(ctx->sample_rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_TIMESCALE, &PROP_UINT(ctx->sample_rate));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_NUM_CHANNELS, &PROP_UINT(ctx->nb_chan));
	if (ctx->nb_chan == 1)
		layout = GF_AUDIO_CH_FRONT_CENTER;
	else if (ctx->nb_chan == 2)
		layout = GF_AUDIO_CH_FRONT_LEFT | GF_AUDIO_CH_FRONT_RIGHT;
	if (layout)
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, &PROP_LONGUINT(layout));
	else
		gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CHANNEL_LAYOUT, NULL);
}

static GF_Err fdkaacdec_configure_pid(GF_Filter *filter, GF_FilterPid *pid, Bool is_remove)
{
	const GF_PropertyValue *p;
	GF_FDKAACDecCtx *ctx = gf_filter_get_udta(filter);
	UCHAR *conf[1];
	UINT conf_len[1];
	CStreamInfo *info;
	AAC_DECODER_ERROR err;

	if (is_remove)
	{
		if (ctx->opid)
		{
			gf_filter_pid_remove(ctx->opid);
			ctx->opid = NULL;
		}
		ctx->ipid = NULL;
		return GF_OK;
	}
	if (!gf_filter_pid_check_caps(pid))
		return GF_NOT_SUPPORTED;

	/* The AudioSpecificConfig carries the whole UsacConfig: core coder, eSBR,
	   MPEG Surround and loudness. Nothing can be decoded without it. */
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DECODER_CONFIG);
	if (!p || !p->value.data.ptr || !p->value.data.size)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[FDKAACDec] Missing AudioSpecificConfig\n"));
		return GF_NOT_SUPPORTED;
	}
	{
		u32 ex_crc = gf_crc_32(p->value.data.ptr, p->value.data.size);
		if (ctx->dec && (ctx->cfg_crc == ex_crc))
			return GF_OK;
		ctx->cfg_crc = ex_crc;
	}

	fdkaacdec_reset(ctx);
	ctx->to_skip = 0;
	ctx->delay_read = GF_FALSE;
	ctx->out_pos = 0;
	ctx->dec = aacDecoder_Open(TT_MP4_RAW, 1);
	if (!ctx->dec)
		return GF_OUT_OF_MEM;

	conf[0] = (UCHAR *)p->value.data.ptr;
	conf_len[0] = p->value.data.size;
	err = aacDecoder_ConfigRaw(ctx->dec, conf, conf_len);
	if (err != AAC_DEC_OK)
	{
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[FDKAACDec] AudioSpecificConfig rejected (error 0x%x)\n", err));
		fdkaacdec_reset(ctx);
		return GF_NON_COMPLIANT_BITSTREAM;
	}
	/* -1 switches off loudness normalisation and MPEG-4 DRC; -1 for the
	   MPEG-D DRC effect disables it entirely; 0 disables the limiter. */
	aacDecoder_SetParam(ctx->dec, AAC_DRC_REFERENCE_LEVEL, -1);
	aacDecoder_SetParam(ctx->dec, AAC_UNIDRC_SET_EFFECT, -1);
	aacDecoder_SetParam(ctx->dec, AAC_PCM_LIMITER_ENABLE, 0);
	aacDecoder_SetParam(ctx->dec, AAC_PCM_MAX_OUTPUT_CHANNELS, FDKAAC_MAX_CH);

	/* The graph is resolved from what configure_pid declares, before any
	   data flows. The config gives the output rate and channel count before any
	   frame is decoded; the pid properties are the fallback, and process()
	   corrects them if the first frame disagrees. */
	info = aacDecoder_GetStreamInfo(ctx->dec);
	ctx->sample_rate = (info && info->sampleRate) ? (u32)info->sampleRate : ((info && info->aacSampleRate) ? (u32)info->aacSampleRate : 0);
	ctx->nb_chan = (info && info->numChannels) ? (u32)info->numChannels : ((info && info->channelConfig) ? (u32)info->channelConfig : 0);
	if (!ctx->sample_rate)
	{
		p = gf_filter_pid_get_property(pid, GF_PROP_PID_SAMPLE_RATE);
		ctx->sample_rate = p ? p->value.uint : 48000;
	}
	if (!ctx->nb_chan)
	{
		p = gf_filter_pid_get_property(pid, GF_PROP_PID_NUM_CHANNELS);
		ctx->nb_chan = p ? p->value.uint : 2;
	}
	if (ctx->nb_chan > FDKAAC_MAX_CH)
		ctx->nb_chan = FDKAAC_MAX_CH;

	/* An edit list that starts past media time 0 is the encoder's priming:
	   exhale writes media_time 2048 for eSBR. isobmff passes it on as a
	   negative delay in the media timescale. writegen ignores the property,
	   so the decoder drops those samples itself (as libfaad does) and clears
	   the property on its output so nothing downstream drops them twice.
	   The conversion to output samples waits for the first frame: before it,
	   the config may only give the core rate, half the eSBR output rate. */
	ctx->priming = 0;
	ctx->priming_ts = 0;
	p = gf_filter_pid_get_property(pid, GF_PROP_PID_DELAY);
	if (p && (p->value.longsint < 0))
	{
		const GF_PropertyValue *ts = gf_filter_pid_get_property(pid, GF_PROP_PID_TIMESCALE);
		ctx->priming = (u64)(-p->value.longsint);
		ctx->priming_ts = (ts && ts->value.uint) ? ts->value.uint : 0;
	}

	ctx->ipid = pid;
	gf_filter_pid_set_framing_mode(pid, GF_TRUE);

	if (!ctx->opid)
		ctx->opid = gf_filter_pid_new(filter);

	gf_filter_pid_copy_properties(ctx->opid, pid);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_CODECID, &PROP_UINT(GF_CODECID_RAW));
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DECODER_CONFIG, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_DELAY, NULL);
	gf_filter_pid_set_property(ctx->opid, GF_PROP_PID_AUDIO_FORMAT, &PROP_UINT(GF_AUDIO_FMT_S16));
	fdkaacdec_set_output(ctx);
	return GF_OK;
}

static GF_Err fdkaacdec_process(GF_Filter *filter)
{
	GF_FilterPacket *pck, *dst_pck;
	u8 *data, *output;
	u32 size, nb_samples;
	UCHAR *buf[1];
	UINT buf_len[1], valid;
	AAC_DECODER_ERROR err;
	CStreamInfo *info;
	GF_FDKAACDecCtx *ctx = gf_filter_get_udta(filter);

	if (!ctx->dec)
		return GF_OK;

	pck = gf_filter_pid_get_packet(ctx->ipid);
	if (!pck)
	{
		if (gf_filter_pid_is_eos(ctx->ipid))
		{
			gf_filter_pid_set_eos(ctx->opid);
			return GF_EOS;
		}
		return GF_OK;
	}
	data = (u8 *)gf_filter_pck_get_data(pck, &size);
	if (!data || !size)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}

	/* TT_MP4_RAW: one access unit per Fill, one frame per DecodeFrame. */
	buf[0] = data;
	buf_len[0] = size;
	valid = size;
	err = aacDecoder_Fill(ctx->dec, buf, buf_len, &valid);
	if (err != AAC_DEC_OK)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		GF_LOG(GF_LOG_ERROR, GF_LOG_CODEC, ("[FDKAACDec] Fill failed (error 0x%x)\n", err));
		return GF_OK;
	}
	err = aacDecoder_DecodeFrame(ctx->dec, ctx->pcm, FDKAAC_MAX_FRAME * FDKAAC_MAX_CH, 0);
	if (err == AAC_DEC_NOT_ENOUGH_BITS)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}
	if (err != AAC_DEC_OK)
	{
		/* A concealed frame is still output by FDK; anything else is dropped
		   and decoding goes on with the next access unit. */
		GF_LOG(GF_LOG_WARNING, GF_LOG_CODEC, ("[FDKAACDec] Frame not decoded (error 0x%x)\n", err));
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}

	info = aacDecoder_GetStreamInfo(ctx->dec);
	if (!info || !info->frameSize || !info->numChannels)
	{
		gf_filter_pid_drop_packet(ctx->ipid);
		return GF_OK;
	}
	if (((u32)info->sampleRate != ctx->sample_rate) || ((u32)info->numChannels != ctx->nb_chan))
	{
		ctx->sample_rate = info->sampleRate;
		ctx->nb_chan = (info->numChannels > FDKAAC_MAX_CH) ? FDKAAC_MAX_CH : info->numChannels;
		fdkaacdec_set_output(ctx);
	}

	/* Samples to drop at the start: the decoder's own delay (outputDelay,
	   0 for the streams tested) plus the container's priming. The end of
	   the edit list is not applied, as neither ffmpeg nor Apple does. */
	if (!ctx->delay_read)
	{
		u64 priming = ctx->priming;
		if (ctx->priming_ts && (ctx->priming_ts != ctx->sample_rate))
			priming = priming * ctx->sample_rate / ctx->priming_ts;
		ctx->to_skip = info->outputDelay + (u32)priming;
		ctx->delay_read = GF_TRUE;
	}
	nb_samples = (u32)info->frameSize;
	{
		u32 skip = (ctx->to_skip < nb_samples) ? ctx->to_skip : nb_samples;
		ctx->to_skip -= skip;
		nb_samples -= skip;
		if (!nb_samples)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OK;
		}
		dst_pck = gf_filter_pck_new_alloc(ctx->opid, nb_samples * ctx->nb_chan * 2, &output);
		if (!dst_pck)
		{
			gf_filter_pid_drop_packet(ctx->ipid);
			return GF_OUT_OF_MEM;
		}
		memcpy(output, ctx->pcm + skip * ctx->nb_chan, nb_samples * ctx->nb_chan * 2);
	}

	gf_filter_pck_merge_properties(pck, dst_pck);
	gf_filter_pck_set_cts(dst_pck, ctx->out_pos);
	gf_filter_pck_set_duration(dst_pck, nb_samples);
	ctx->out_pos += nb_samples;
	gf_filter_pck_set_sap(dst_pck, GF_FILTER_SAP_1);
	gf_filter_pck_send(dst_pck);

	gf_filter_pid_drop_packet(ctx->ipid);
	return GF_OK;
}

static void fdkaacdec_finalize(GF_Filter *filter)
{
	GF_FDKAACDecCtx *ctx = gf_filter_get_udta(filter);
	fdkaacdec_reset(ctx);
}

static const GF_FilterCapability FDKAACDecCaps[] =
	{
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_BOOL(GF_CAPS_INPUT_EXCLUDED, GF_PROP_PID_UNFRAMED, GF_TRUE),
		CAP_UINT(GF_CAPS_INPUT, GF_PROP_PID_CODECID, GF_CODECID_USAC),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_STREAM_TYPE, GF_STREAM_AUDIO),
		CAP_UINT(GF_CAPS_OUTPUT, GF_PROP_PID_CODECID, GF_CODECID_RAW),
};

GF_FilterRegister FDKAACDecoderRegister = {
	.name = "fdkaacdec",
	GF_FS_SET_DESCRIPTION("xHE-AAC (USAC) decoder")
		GF_FS_SET_HELP("This filter decodes xHE-AAC / MPEG-D USAC audio with the Fraunhofer FDK AAC library. It takes the GF_CODECID_USAC pid that isobmff produces from an MP4/M4A file and outputs raw 16-bit PCM. Loudness normalisation and DRC are off: the output is the coded signal.")
			.private_size = sizeof(GF_FDKAACDecCtx),
	SETCAPS(FDKAACDecCaps),
	.configure_pid = fdkaacdec_configure_pid,
	.process = fdkaacdec_process,
	.finalize = fdkaacdec_finalize,
};

const GF_FilterRegister *EMSCRIPTEN_KEEPALIVE fdkaacdec_register(GF_FilterSession *session)
{
	return &FDKAACDecoderRegister;
}

#include "filter_register.h"
__attribute__((constructor))
void register_fdkaacdec(void) {
    gf_filter_auto_register("fdkaacdec", fdkaacdec_register);
}
