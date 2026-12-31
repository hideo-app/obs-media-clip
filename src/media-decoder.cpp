// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "media-decoder.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

extern "C" {
#include <libavutil/display.h>
#include <libavutil/hwcontext.h>
#include <libavutil/mastering_display_metadata.h>
#include <libavutil/pixdesc.h>
}

namespace mc {

/* Clip times are stored in milliseconds: a picture that starts within this
 * distance after the target is the one the user picked. */
static constexpr int64_t kPictureToleranceUs = 1000;

static const AVRational kUs = {1, 1000000};

bool IsNativeFormat(AVPixelFormat f)
{
	switch (f) {
	case AV_PIX_FMT_YUV420P:
	case AV_PIX_FMT_YUVJ420P:
	case AV_PIX_FMT_YUV422P:
	case AV_PIX_FMT_YUVJ422P:
	case AV_PIX_FMT_YUV444P:
	case AV_PIX_FMT_YUVJ444P:
	case AV_PIX_FMT_YUV420P10LE:
	case AV_PIX_FMT_YUV422P10LE:
	case AV_PIX_FMT_YUV444P12LE:
	case AV_PIX_FMT_YUVA420P:
	case AV_PIX_FMT_YUVA422P:
	case AV_PIX_FMT_YUVA444P:
	case AV_PIX_FMT_YUVA444P12LE:
	case AV_PIX_FMT_YUYV422:
	case AV_PIX_FMT_UYVY422:
	case AV_PIX_FMT_NV12:
	case AV_PIX_FMT_P010LE:
	case AV_PIX_FMT_BGRA:
	case AV_PIX_FMT_RGBA:
	case AV_PIX_FMT_BGR0:
		return true;
	default:
		return false;
	}
}

/* Closest native format that keeps alpha, bit depth and chroma resolution. */
static AVPixelFormat PickFormat(AVPixelFormat src)
{
	const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(src);
	if (!d)
		return AV_PIX_FMT_BGRA;
	const bool alpha = (d->flags & AV_PIX_FMT_FLAG_ALPHA) != 0;
	const bool yuv = !(d->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) && d->nb_components >= 3;
	if (!yuv)
		return alpha || (d->flags & AV_PIX_FMT_FLAG_PAL) ? AV_PIX_FMT_BGRA : AV_PIX_FMT_BGR0;
	const bool deep = d->comp[0].depth > 8;
	if (alpha)
		return deep ? AV_PIX_FMT_YUVA444P12LE : AV_PIX_FMT_YUVA444P;
	if (d->log2_chroma_w == 0)
		return deep ? AV_PIX_FMT_YUV444P12LE : AV_PIX_FMT_YUV444P;
	if (d->log2_chroma_h == 0)
		return deep ? AV_PIX_FMT_YUV422P10LE : AV_PIX_FMT_YUV422P;
	return deep ? AV_PIX_FMT_YUV420P10LE : AV_PIX_FMT_YUV420P;
}

static std::string AvError(int err)
{
	char buf[AV_ERROR_MAX_STRING_SIZE] = {};
	av_strerror(err, buf, sizeof(buf));
	return buf;
}

static AVPixelFormat GetHwFormat(AVCodecContext *, const AVPixelFormat *list)
{
	for (const AVPixelFormat *p = list; *p != AV_PIX_FMT_NONE; p++)
		if (*p == AV_PIX_FMT_D3D11)
			return *p;
	/* not supported by the GPU: first software format */
	for (const AVPixelFormat *p = list; *p != AV_PIX_FMT_NONE; p++) {
		const AVPixFmtDescriptor *d = av_pix_fmt_desc_get(*p);
		if (d && !(d->flags & AV_PIX_FMT_FLAG_HWACCEL))
			return *p;
	}
	return AV_PIX_FMT_NONE;
}

static const AVPacketSideData *SideData(const AVStream *st, AVPacketSideDataType type)
{
	return av_packet_side_data_get(st->codecpar->coded_side_data, st->codecpar->nb_coded_side_data, type);
}

bool MediaDecoder::Open(const std::string &path, bool hwDecode, bool audioOnly, std::string &error)
{
	Close();
	fmt = avformat_alloc_context();
	fmt->interrupt_callback.opaque = this;
	fmt->interrupt_callback.callback = [](void *p) -> int {
		return static_cast<MediaDecoder *>(p)->abort.load() ? 1 : 0;
	};
	int ret = avformat_open_input(&fmt, path.c_str(), nullptr, nullptr); /* frees fmt on error */
	if (ret < 0) {
		error = AvError(ret);
		return false;
	}
	ret = avformat_find_stream_info(fmt, nullptr);
	if (ret < 0) {
		error = AvError(ret);
		Close();
		return false;
	}

	if (!audioOnly)
		info.hasVideo = OpenStream(video, AVMEDIA_TYPE_VIDEO, hwDecode);
	info.hasAudio = OpenStream(audio, AVMEDIA_TYPE_AUDIO, false);
	if (!info.hasVideo && !info.hasAudio) {
		error = "no playable video or audio stream";
		Close();
		return false;
	}
	for (unsigned i = 0; i < fmt->nb_streams; i++)
		if ((int)i != video.index && (int)i != audio.index)
			fmt->streams[i]->discard = AVDISCARD_ALL;

	if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
		info.durationUs = fmt->duration;
	if (info.hasVideo) {
		info.width = video.ctx->width;
		info.height = video.ctx->height;
		const AVRational fps = av_guess_frame_rate(fmt, video.st, nullptr);
		if (fps.num > 0 && fps.den > 0)
			info.frameUs = std::max<int64_t>(1, av_rescale(1000000, fps.den, fps.num));

		if (const AVPacketSideData *sd = SideData(video.st, AV_PKT_DATA_DISPLAYMATRIX)) {
			const double a = av_display_rotation_get((const int32_t *)sd->data);
			if (!std::isnan(a))
				info.rotation = (((int)std::lround(-a / 90.0) * 90) % 360 + 360) % 360;
		}
		if (const AVPacketSideData *sd = SideData(video.st, AV_PKT_DATA_CONTENT_LIGHT_LEVEL))
			info.maxLuminance = (uint16_t)std::min(65535u, ((const AVContentLightMetadata *)sd->data)->MaxCLL);
		if (const AVPacketSideData *sd = SideData(video.st, AV_PKT_DATA_MASTERING_DISPLAY_METADATA)) {
			const auto *m = (const AVMasteringDisplayMetadata *)sd->data;
			if (m->has_luminance && !info.maxLuminance)
				info.maxLuminance = (uint16_t)std::clamp(av_q2d(m->max_luminance) + 0.5, 0.0, 65535.0);
		}
	}
	return true;
}

bool MediaDecoder::OpenStream(Stream &s, AVMediaType type, bool hw)
{
	const int idx = av_find_best_stream(fmt, type, -1, -1, nullptr, 0);
	if (idx < 0)
		return false;
	AVStream *st = fmt->streams[idx];
	if (st->disposition & AV_DISPOSITION_ATTACHED_PIC)
		return false; /* cover art of an audio file */

	const AVCodecID id = st->codecpar->codec_id;
	const AVCodec *codec = nullptr;
	const AVDictionaryEntry *tag = av_dict_get(st->metadata, "alpha_mode", nullptr, 0);
	const bool vpxAlpha = tag && strcmp(tag->value, "1") == 0 &&
			      (id == AV_CODEC_ID_VP8 || id == AV_CODEC_ID_VP9);
	if (vpxAlpha) /* only libvpx decodes the alpha channel */
		codec = avcodec_find_decoder_by_name(id == AV_CODEC_ID_VP8 ? "libvpx" : "libvpx-vp9");
	if (!codec)
		codec = avcodec_find_decoder(id);
	if (!codec)
		return false;

	AVCodecContext *ctx = avcodec_alloc_context3(codec);
	if (!ctx)
		return false;
	avcodec_parameters_to_context(ctx, st->codecpar);
	ctx->pkt_timebase = st->time_base;
	ctx->thread_count = 0;

	if (hw && !vpxAlpha) {
		bool supported = false;
		for (int i = 0;; i++) {
			const AVCodecHWConfig *c = avcodec_get_hw_config(codec, i);
			if (!c)
				break;
			if ((c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
			    c->device_type == AV_HWDEVICE_TYPE_D3D11VA)
				supported = true;
		}
		if (supported &&
		    av_hwdevice_ctx_create(&hwDevice, AV_HWDEVICE_TYPE_D3D11VA, nullptr, nullptr, 0) >= 0) {
			ctx->hw_device_ctx = av_buffer_ref(hwDevice);
			ctx->get_format = GetHwFormat;
		}
	}

	if (avcodec_open2(ctx, codec, nullptr) < 0) {
		avcodec_free_context(&ctx);
		return false;
	}
	s.index = idx;
	s.st = st;
	s.ctx = ctx;
	return true;
}

void MediaDecoder::FlushStream(Stream &s)
{
	for (AVPacket *p : s.packets)
		av_packet_free(&p);
	s.packets.clear();
	s.ready.clear();
	s.eof = s.flushed = false;
	s.nextPts = 0;
	if (s.ctx)
		avcodec_flush_buffers(s.ctx);
}

void MediaDecoder::CloseStream(Stream &s)
{
	FlushStream(s);
	avcodec_free_context(&s.ctx);
	s = Stream();
}

void MediaDecoder::Close()
{
	candidate.reset();
	seekingVideo = false;
	CloseStream(video);
	CloseStream(audio);
	sws_freeContext(sws);
	sws = nullptr;
	swr_free(&swr);
	swrFormat = -1;
	av_buffer_unref(&hwDevice);
	avformat_close_input(&fmt);
	readEof = false;
	audioOn = true;
	target = 0;
	info = MediaInfo();
}

void MediaDecoder::SetAudioEnabled(bool on)
{
	audioOn = on;
	if (audio.st)
		audio.st->discard = on ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
}

bool MediaDecoder::RawSeek(int64_t us)
{
	const Stream &ref = info.hasVideo ? video : audio;
	const int64_t base = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : 0;
	int ret = av_seek_frame(fmt, ref.index, av_rescale_q(us + base, kUs, ref.st->time_base), AVSEEK_FLAG_BACKWARD);
	if (ret < 0) /* e.g. before the first keyframe of the stream */
		ret = av_seek_frame(fmt, -1, us + base, AVSEEK_FLAG_BACKWARD);
	FlushStream(video);
	FlushStream(audio);
	candidate.reset();
	seekingVideo = info.hasVideo;
	readEof = false;
	return ret >= 0;
}

bool MediaDecoder::SeekExact(int64_t us)
{
	if (!fmt)
		return false;
	target = std::max<int64_t>(0, us);

	/* sound shorter than its video: do not look for it through the whole file */
	if (!info.hasVideo && info.durationUs > 0 && target > info.durationUs + 1000000 &&
	    fmt->duration_estimation_method != AVFMT_DURATION_FROM_BITRATE) {
		FlushStream(audio);
		audio.eof = true;
		return true;
	}

	/* Audio decoders need a few blocks before the target to settle. Some
	 * containers land after the requested time: go further back then. */
	const int64_t back[] = {info.hasVideo ? 0 : 100000, 2000000, 10000000, INT64_MAX};
	for (int64_t b : back) {
		const int64_t from = b >= target ? 0 : target - b;
		const bool ok = RawSeek(from);
		if (!ok && from > 0)
			continue;
		if (from == 0)
			return ok;
		if (info.hasVideo) {
			FillVideo();
			if (video.ready.empty() || video.ready.front().pts <= target)
				return true;
		} else {
			FillAudio();
			if (audio.ready.empty() || audio.ready.front().pts <= target + 1000)
				return true;
		}
	}
	return false;
}

/* Reads one packet into the queue of its stream. */
bool MediaDecoder::ReadPacket()
{
	if (readEof)
		return false;
	AVPacket *pkt = av_packet_alloc();
	const int ret = av_read_frame(fmt, pkt);
	if (ret < 0) {
		av_packet_free(&pkt);
		readEof = true;
		return false;
	}
	if (pkt->stream_index == video.index)
		video.packets.push_back(pkt);
	else if (pkt->stream_index == audio.index && audioOn)
		audio.packets.push_back(pkt);
	else
		av_packet_free(&pkt);
	return true;
}

/* Decodes one frame of a stream; false when it is finished. */
bool MediaDecoder::DecodeFrame(Stream &s, AVFrame *f, int64_t &pts)
{
	while (!s.eof) {
		const int ret = avcodec_receive_frame(s.ctx, f);
		if (ret == 0) {
			const int64_t base = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : 0;
			pts = f->best_effort_timestamp != AV_NOPTS_VALUE
				      ? av_rescale_q(f->best_effort_timestamp, s.st->time_base, kUs) - base
				      : s.nextPts;
			int64_t dur = f->duration > 0 ? av_rescale_q(f->duration, s.st->time_base, kUs) : 0;
			if (s.ctx->codec_type == AVMEDIA_TYPE_AUDIO && f->sample_rate > 0)
				dur = av_rescale(f->nb_samples, 1000000, f->sample_rate);
			s.nextPts = pts + (dur > 0 ? dur : info.frameUs);
			return true;
		}
		if (ret != AVERROR(EAGAIN)) {
			s.eof = true;
			break;
		}
		while (s.packets.empty() && ReadPacket())
			;
		if (!s.packets.empty()) {
			AVPacket *pkt = s.packets.front();
			s.packets.pop_front();
			avcodec_send_packet(s.ctx, pkt); /* damaged packets are skipped */
			av_packet_free(&pkt);
		} else if (!s.flushed) {
			s.flushed = true;
			avcodec_send_packet(s.ctx, nullptr);
		} else {
			s.eof = true;
		}
	}
	return false;
}

FramePtr MediaDecoder::Convert(FramePtr f)
{
	if (f->format == AV_PIX_FMT_D3D11) {
		FramePtr sw(av_frame_alloc());
		if (av_hwframe_transfer_data(sw.get(), f.get(), 0) < 0)
			return nullptr;
		av_frame_copy_props(sw.get(), f.get());
		f = std::move(sw);
	}
	const auto src = (AVPixelFormat)f->format;
	if (IsNativeFormat(src))
		return f;

	const AVPixelFormat dst = PickFormat(src);
	sws = sws_getCachedContext(sws, f->width, f->height, src, f->width, f->height, dst,
				   SWS_BICUBIC | SWS_ACCURATE_RND | SWS_FULL_CHR_H_INT, nullptr, nullptr, nullptr);
	if (!sws)
		return nullptr;
	const AVPixFmtDescriptor *dd = av_pix_fmt_desc_get(dst);
	const bool full = f->color_range == AVCOL_RANGE_JPEG;
	const int *coef = sws_getCoefficients(f->colorspace == AVCOL_SPC_UNSPECIFIED ? SWS_CS_DEFAULT : f->colorspace);
	/* same range on both sides for YUV: OBS applies it on the GPU */
	const int dstFull = (dd->flags & AV_PIX_FMT_FLAG_RGB) ? 1 : full;
	sws_setColorspaceDetails(sws, coef, full, coef, dstFull, 0, 1 << 16, 1 << 16);

	FramePtr out(av_frame_alloc());
	out->format = dst;
	out->width = f->width;
	out->height = f->height;
	if (av_frame_get_buffer(out.get(), 0) < 0)
		return nullptr;
	av_frame_copy_props(out.get(), f.get());
	if (sws_scale(sws, f->data, f->linesize, 0, f->height, out->data, out->linesize) <= 0)
		return nullptr;
	return out;
}

void MediaDecoder::EmitVideo(FramePtr f, int64_t pts)
{
	f = Convert(std::move(f));
	if (!f)
		return;
	MediaItem item;
	item.isVideo = true;
	item.pts = pts;
	item.frame = std::move(f);
	video.ready.push_back(std::move(item));
}

void MediaDecoder::FillVideo()
{
	while (info.hasVideo && video.ready.empty() && !video.eof) {
		FramePtr f(av_frame_alloc());
		int64_t pts = 0;
		if (!DecodeFrame(video, f.get(), pts)) {
			/* target after the last picture: keep showing it */
			if (candidate)
				EmitVideo(std::move(candidate), target);
			candidate.reset();
			return;
		}
		if (!seekingVideo) {
			EmitVideo(std::move(f), pts);
			continue;
		}
		if (pts <= target + kPictureToleranceUs) {
			/* visible at the target only if it lasts long enough */
			if (f->duration > 0 && video.nextPts > target + kPictureToleranceUs) {
				seekingVideo = false;
				candidate.reset();
				EmitVideo(std::move(f), target);
			} else {
				candidate = std::move(f);
			}
			continue;
		}
		seekingVideo = false;
		if (candidate)
			EmitVideo(std::move(candidate), target);
		candidate.reset();
		EmitVideo(std::move(f), pts);
	}
}

void MediaDecoder::FillAudio()
{
	FramePtr f(av_frame_alloc());
	while (info.hasAudio && audioOn && audio.ready.empty() && !audio.eof) {
		int64_t pts = 0;
		if (!DecodeFrame(audio, f.get(), pts))
			return;
		const int ch = f->ch_layout.nb_channels;
		const int rate = f->sample_rate;
		if (ch <= 0 || rate <= 0 || f->nb_samples <= 0 || audio.nextPts <= target) {
			av_frame_unref(f.get());
			continue;
		}

		if (!swr || swrRate != rate || swrFormat != f->format || swrChannels != ch) {
			swr_free(&swr);
			/* layouts known to OBS keep their channels, others become stereo */
			swrOutChannels = (ch <= 6 || ch == 8) ? ch : 2;
			AVChannelLayout in = {}, out = {};
			if (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC)
				av_channel_layout_default(&in, ch);
			else
				av_channel_layout_copy(&in, &f->ch_layout);
			switch (swrOutChannels) {
			case 3: out = AV_CHANNEL_LAYOUT_2POINT1; break;
			case 4: out = AV_CHANNEL_LAYOUT_4POINT0; break;
			case 5: out = AV_CHANNEL_LAYOUT_4POINT1; break;
			case 6: out = AV_CHANNEL_LAYOUT_5POINT1_BACK; break;
			case 8: out = AV_CHANNEL_LAYOUT_7POINT1; break;
			default: av_channel_layout_default(&out, swrOutChannels);
			}
			const int ret = swr_alloc_set_opts2(&swr, &out, AV_SAMPLE_FMT_FLTP, rate, &in,
							    (AVSampleFormat)f->format, rate, 0, nullptr);
			av_channel_layout_uninit(&in);
			if (ret < 0 || swr_init(swr) < 0) {
				swr_free(&swr);
				audio.eof = true;
				return;
			}
			swrRate = rate;
			swrFormat = f->format;
			swrChannels = ch;
		}

		MediaItem item;
		item.pts = pts;
		item.sampleRate = rate;
		item.planes.assign(swrOutChannels, std::vector<float>(f->nb_samples));
		uint8_t *dst[8] = {};
		for (int i = 0; i < swrOutChannels; i++)
			dst[i] = (uint8_t *)item.planes[i].data();
		const int n = swr_convert(swr, dst, f->nb_samples, (const uint8_t **)f->extended_data, f->nb_samples);
		av_frame_unref(f.get());
		if (n <= 0)
			continue;

		/* drop the samples before the target */
		size_t skip = 0;
		if (pts < target) {
			skip = std::min<size_t>(n, (size_t)av_rescale(target - pts, rate, 1000000));
			item.pts = pts + (int64_t)skip * 1000000 / rate;
		}
		for (auto &p : item.planes) {
			p.resize(n);
			p.erase(p.begin(), p.begin() + skip);
		}
		if (item.Samples())
			audio.ready.push_back(std::move(item));
	}
}

bool MediaDecoder::Next(MediaItem &out)
{
	if (!fmt)
		return false;
	FillVideo();
	FillAudio();
	const bool v = !video.ready.empty(), a = !audio.ready.empty();
	if (!v && !a)
		return false;
	Stream &s = v && (!a || video.ready.front().pts <= audio.ready.front().pts) ? video : audio;
	out = std::move(s.ready.front());
	s.ready.pop_front();
	return true;
}

} // namespace mc
