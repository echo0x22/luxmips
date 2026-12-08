/* SPDX-License-Identifier: GPL-2.0-only */
/* libavformat handles RTSP/RTP and HTTP media containers. lxrx owns the decoder and plane. */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <libavformat/avformat.h>
#include <libavcodec/bsf.h>
#include "lxrx.h"
#include "lxmedia.h"

struct input {
	int (*stop)(void *);
	void *arg;
	int64_t deadline;
};

static int interrupted(void *arg)
{
	struct input *in = arg;
	return in->stop(in->arg) || lxrx_now_us() >= in->deadline;
}

static int h264_filter(AVBSFContext **bsf, const AVStream *stream)
{
	int ret = av_bsf_alloc(av_bsf_get_by_name("h264_mp4toannexb"), bsf);
	if (ret < 0)
		return ret;
	(*bsf)->time_base_in = stream->time_base;
	ret = avcodec_parameters_copy((*bsf)->par_in, stream->codecpar);
	return ret < 0 ? ret : av_bsf_init(*bsf);
}

static void input_options(AVDictionary **opts, int rtsp, int with_audio)
{
	av_dict_set(opts, "protocol_whitelist", rtsp ? "tcp,rtp,udp" : "http,tcp", 0);
	av_dict_set(opts, "format_whitelist", rtsp ? "rtsp" : "mov,mpegts,hls,mpjpeg", 0);
	av_dict_set(opts, "rw_timeout", "5000000", 0);
	if (rtsp) {
		av_dict_set(opts, "rtsp_flags", "prefer_tcp", 0);
		av_dict_set(opts, "rtsp_transport", "tcp+udp", 0);
		av_dict_set(opts, "allowed_media_types", with_audio ? "video+audio" : "video", 0);
		av_dict_set(opts, "timeout", "5000000", 0);
	}
}

/* The first H.264 or MJPEG stream, and the first AAC or Opus stream lxrx can play (1-2 channels,
 * 8-96 kHz); every other stream is discarded. */
static void pick_streams(AVFormatContext *fmt, int with_audio, int *stream, int *audio)
{
	for (unsigned i = 0; i < fmt->nb_streams; i++) {
		enum AVCodecID id = fmt->streams[i]->codecpar->codec_id;
		if (*stream < 0 && (id == AV_CODEC_ID_H264 || id == AV_CODEC_ID_MJPEG))
			*stream = (int)i;
		else if (with_audio && *audio < 0 && (id == AV_CODEC_ID_AAC || id == AV_CODEC_ID_OPUS)) {
			AVCodecParameters *ap = fmt->streams[i]->codecpar;
			if (ap->ch_layout.nb_channels >= 1 && ap->ch_layout.nb_channels <= 2 &&
			    ap->sample_rate >= 8000 && ap->sample_rate <= 96000)
				*audio = (int)i;
			else
				fmt->streams[i]->discard = AVDISCARD_ALL;
		} else
			fmt->streams[i]->discard = AVDISCARD_ALL;
	}
}

/* Microseconds, or 0 for live or unknown media. A bitrate estimate is not trusted. */
static int64_t media_duration(AVFormatContext *fmt, int rtsp, int64_t playlist_duration)
{
	int64_t us = 0;
	if (fmt->iformat == av_find_input_format("hls"))
		us = playlist_duration;
	else if (!rtsp && fmt->duration > 0 &&
	         fmt->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE &&
	         avio_size(fmt->pb) > 0)
		us = fmt->duration;	/* finite HTTP object with container/PTS timing */
	return us > 0 ? us : 0;
}

/* SDP and MPEG-TS can supply Annex-B parameter sets outside the IDR: put them in front of each
 * key frame. Returns 0 or a negative AVERROR. */
static int prepend_parameter_sets(AVPacket *pkt, const AVCodecParameters *par)
{
	if ((pkt->flags & AV_PKT_FLAG_KEY) && par->extradata_size > 0 &&
	    par->extradata_size <= 65536 && par->extradata[0] == 0) {
		int old = pkt->size, extra = par->extradata_size;
		int ret = av_grow_packet(pkt, extra);
		if (ret < 0)
			return ret;
		memmove(pkt->data + extra, pkt->data, old);
		memcpy(pkt->data, par->extradata, extra);
	}
	return 0;
}

/* After the last packet: drain the decoder (file clock only) and let the queued samples play out.
 * Returns 0, or AVERROR(EIO) when the decoder did not drain. */
static int finish_at_eof(struct lxrx *rx, int file_clock, int (*stop)(void *), void (*report)(void *), void *arg)
{
	/* Reordered pictures can still be waiting in the H.264 decoded picture buffer. */
	if (file_clock) {
		int drained = 0;
		int64_t deadline = lxrx_now_us() + 3000000;
		while (!stop(arg) && lxrx_now_us() < deadline && (drained = lxrx_video_drain(rx)) == 0)
			usleep(5000);
		if (drained <= 0 && !stop(arg))
			return AVERROR(EIO);
	}
	/* Let the last queued samples reach output before releasing the session. */
	struct lxrx_stats st;
	lxrx_stats(rx, &st);
	int64_t until = lxrx_now_us() + (st.latency_ms + 60) * 1000LL;
	while (!stop(arg) && lxrx_now_us() < until)
		usleep(10000);
	report(arg);
	return 0;
}

int lxmedia_pull(struct lxrx *rx, const char *url, int with_audio, int (*stop)(void *),
                 void (*report)(void *), void (*duration)(void *, int64_t), void *arg, char *error, size_t error_size)
{
	AVFormatContext *fmt = avformat_alloc_context();
	AVDictionary *opts = NULL;
	AVPacket *pkt = av_packet_alloc();
	AVBSFContext *bsf = NULL;
	const int rtsp = !strncmp(url, "rtsp://", 7);
	struct input in = { stop, arg, lxrx_now_us() + 10000000 };
	int stream = -1, audio = -1, codec, ret = AVERROR(ENOMEM), sent = 0, file_clock = 0;
	int64_t playlist_duration = 0;
	int64_t clock_base = AV_NOPTS_VALUE, next_report = 0, last_decode_time = AV_NOPTS_VALUE;
	AVCodecParameters *par;
	error[0] = 0;
	if (!fmt || !pkt)
		goto out;
	fmt->interrupt_callback = (AVIOInterruptCB){ interrupted, &in };
	fmt->max_analyze_duration = 500000;
	fmt->probesize = 256 * 1024;
	input_options(&opts, rtsp, with_audio);
	ret = avformat_open_input(&fmt, url, rtsp ? av_find_input_format("rtsp") : NULL, &opts);
	if (ret < 0)
		goto out;
	/* DESCRIBE already identifies the video track. Reading half a second of RTP to
	 * rediscover it would feed the hardware a burst before live presentation starts. */
	if (!rtsp) {
		/* HLS sets this from the segment list only if it saw EXT-X-ENDLIST. */
		if (duration && fmt->iformat == av_find_input_format("hls"))
			playlist_duration = fmt->duration;
		ret = avformat_find_stream_info(fmt, NULL);
		if (ret < 0)
			goto out;
	}
	pick_streams(fmt, with_audio, &stream, &audio);
	if (stream < 0) {
		snprintf(error, error_size, "Select H.264 or MJPEG on the sender.");
		ret = AVERROR_STREAM_NOT_FOUND;
		goto out;
	}
	par = fmt->streams[stream]->codecpar;
	codec = par->codec_id == AV_CODEC_ID_H264 ? LXRX_H264 : LXRX_MJPEG;
	if (codec == LXRX_H264 && (ret = h264_filter(&bsf, fmt->streams[stream])) < 0)
		goto out;
	/* Finite MP4 samples already carry their decode and presentation timeline. */
	file_clock = codec == LXRX_H264 && fmt->iformat == av_find_input_format("mov") && fmt->duration > 0;
	lxrx_file_clock(rx, file_clock);
	if (lxrx_video_start(rx, codec, par->width, par->height)) {
		snprintf(error, error_size, "%.120s", lxrx_error);
		ret = AVERROR(EIO);
		goto out;
	}
	if (duration)
		duration(arg, media_duration(fmt, rtsp, playlist_duration));
	if (audio >= 0) {
		AVCodecParameters *ap = fmt->streams[audio]->codecpar;
		int ac = ap->codec_id == AV_CODEC_ID_AAC ? LXRX_AAC : LXRX_OPUS;
		if (lxrx_audio_start(rx, ac, ap->sample_rate, ap->ch_layout.nb_channels,
				     ap->extradata, ap->extradata_size) < 0) {
			fmt->streams[audio]->discard = AVDISCARD_ALL;
			audio = -1;
		}
	}
	while (!stop(arg)) {
		in.deadline = lxrx_now_us() + 8000000;
		ret = av_read_frame(fmt, pkt);
		if (ret < 0)
			break;
		int is_audio = pkt->stream_index == audio;
		if (!is_audio && pkt->stream_index != stream) {
			av_packet_unref(pkt);
			continue;
		}
		if (!is_audio && bsf) {
			ret = av_bsf_send_packet(bsf, pkt);
			if (ret < 0)
				break;
			ret = av_bsf_receive_packet(bsf, pkt);
			if (ret == AVERROR(EAGAIN))
				continue;
			if (ret < 0)
				break;
			ret = prepend_parameter_sets(pkt, par);
			if (ret < 0)
				break;
		}
		int64_t now = lxrx_now_us(), pts = now;
		if (pkt->pts != AV_NOPTS_VALUE && (is_audio || rtsp || codec != LXRX_MJPEG)) {
			AVRational time_base = fmt->streams[pkt->stream_index]->time_base;
			int64_t presentation = av_rescale_q(pkt->pts, time_base, AV_TIME_BASE_Q);
			int64_t decode = pkt->dts != AV_NOPTS_VALUE
				? av_rescale_q(pkt->dts, time_base, AV_TIME_BASE_Q) : presentation;
			/* Rebase discontinuities (e.g. an HLS playlist switching encoders). */
			if (clock_base == AV_NOPTS_VALUE || decode - last_decode_time > 5000000 || decode - last_decode_time < -1000000)
				clock_base = now - decode;
			last_decode_time = decode;
			pts = clock_base + presentation;
			/* Feed in decode order. A future reference picture precedes its B pictures. */
			while (!rtsp && clock_base + decode - (now = lxrx_now_us()) > (file_clock ? 0 : 30000) && !stop(arg))
				usleep(10000);
		}
		if (stop(arg))
			break;
		if (is_audio) {
			lxrx_audio_frame(rx, pkt->data, pkt->size, pts, file_clock ? pts : 0);
			av_packet_unref(pkt);
			continue;
		}
		ret = lxrx_video_frame(rx, pkt->data, pkt->size, pts, file_clock ? pts : 0);
		av_packet_unref(pkt);
		if (ret < 0)
			break;
		sent++;
		if (now >= next_report) {
			report(arg);
			next_report = now + 500000;
		}
	}
	if (ret == AVERROR_EOF && sent)
		ret = finish_at_eof(rx, file_clock, stop, report, arg);
out:
	if (stop(arg))
		ret = 0;
	if (ret < 0 && !error[0])
		av_strerror(ret, error, error_size);
	av_packet_free(&pkt);
	av_bsf_free(&bsf);
	av_dict_free(&opts);
	avformat_close_input(&fmt);
	return ret;
}
