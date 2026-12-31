// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// FFmpeg file reader with exact seeking: after SeekExact(t) the first picture
// is the one visible at t and the first audio sample is the one at t.

#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace mc {

struct FrameDeleter {
	void operator()(AVFrame *f) const { av_frame_free(&f); }
};
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;

struct MediaItem {
	bool isVideo = false;
	int64_t pts = 0; /* us from the start of the file */
	/* video: a pixel format accepted by IsNativeFormat() */
	FramePtr frame;
	/* audio: planar float */
	std::vector<std::vector<float>> planes;
	int sampleRate = 0;
	size_t Samples() const { return planes.empty() ? 0 : planes[0].size(); }
	int64_t EndUs() const { return isVideo || !sampleRate ? pts : pts + (int64_t)Samples() * 1000000 / sampleRate; }
};

struct MediaInfo {
	bool hasVideo = false;
	bool hasAudio = false;
	int64_t durationUs = 0; /* 0 = unknown */
	int width = 0;
	int height = 0;
	int rotation = 0; /* clockwise degrees: 0, 90, 180, 270 */
	int64_t frameUs = 40000;
	uint16_t maxLuminance = 0;
	std::string soundError; /* ClipReader: why the sound file is not used */
};

/* Pixel formats that OBS can show without a conversion on the CPU. */
bool IsNativeFormat(AVPixelFormat f);

class MediaDecoder {
public:
	MediaDecoder() = default;
	~MediaDecoder() { Close(); }
	MediaDecoder(const MediaDecoder &) = delete;
	MediaDecoder &operator=(const MediaDecoder &) = delete;

	bool Open(const std::string &path, bool hwDecode, bool audioOnly, std::string &error);
	void Close();
	bool IsOpen() const { return fmt != nullptr; }
	const MediaInfo &Info() const { return info; }
	/* Without audio only the pictures are read. A seek must follow. */
	void SetAudioEnabled(bool on);

	bool SeekExact(int64_t us);
	/* Next picture or audio block in presentation order; false at the end. */
	bool Next(MediaItem &out);

	/* Can be set from another thread to abort blocking file access. */
	std::atomic<bool> abort{false};

private:
	struct Stream {
		int index = -1;
		AVStream *st = nullptr;
		AVCodecContext *ctx = nullptr;
		std::deque<AVPacket *> packets;
		bool eof = false;     /* decoder drained */
		bool flushed = false; /* end of stream sent */
		int64_t nextPts = 0;
		std::deque<MediaItem> ready;
	};

	bool OpenStream(Stream &s, AVMediaType type, bool hw);
	void CloseStream(Stream &s);
	void FlushStream(Stream &s);
	bool RawSeek(int64_t us);
	bool ReadPacket();
	bool DecodeFrame(Stream &s, AVFrame *f, int64_t &pts);
	void FillVideo();
	void FillAudio();
	void EmitVideo(FramePtr f, int64_t pts);
	FramePtr Convert(FramePtr f);

	AVFormatContext *fmt = nullptr;
	AVBufferRef *hwDevice = nullptr;
	SwsContext *sws = nullptr;
	SwrContext *swr = nullptr;
	int swrRate = 0, swrFormat = -1, swrChannels = 0, swrOutChannels = 0;
	bool readEof = false;
	bool audioOn = true;
	Stream video, audio;
	MediaInfo info;
	int64_t target = 0;
	bool seekingVideo = false;
	FramePtr candidate; /* last picture before the target */
};

} // namespace mc
