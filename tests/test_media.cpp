// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Decoder and player on a generated file: 10 s, 25 fps, a keyframe every
// 100 pictures. Each picture carries its number, each sample its time.

#include "clip-player.hpp"
#include "check.hpp"

#include <chrono>
#include <cmath>
#include <cstring>

using namespace mc;

static const int W = 160, H = 96, FPS = 25, RATE = 48000, SECONDS = 10;

static bool Encode(AVFormatContext *f, AVCodecContext *c, AVStream *st, AVFrame *fr)
{
	if (avcodec_send_frame(c, fr) < 0)
		return false;
	AVPacket *p = av_packet_alloc();
	while (avcodec_receive_packet(c, p) == 0) {
		av_packet_rescale_ts(p, c->time_base, st->time_base);
		p->stream_index = st->index;
		av_interleaved_write_frame(f, p);
	}
	av_packet_free(&p);
	return true;
}

/* inverted: same samples with the opposite sign, to tell two files apart */
static bool MakeFile(const char *path, bool withVideo, int seconds = SECONDS, bool inverted = false)
{
	AVFormatContext *f = nullptr;
	avformat_alloc_output_context2(&f, nullptr, "matroska", path);
	AVCodecContext *v = nullptr, *a = nullptr;
	AVStream *vs = nullptr, *as = nullptr;
	if (withVideo) {
		for (const char *name : {"libx264", "mpeg4", "mpeg2video"}) {
			const AVCodec *c = avcodec_find_encoder_by_name(name);
			if (!c)
				continue;
			v = avcodec_alloc_context3(c);
			v->width = W;
			v->height = H;
			v->pix_fmt = AV_PIX_FMT_YUV420P;
			v->time_base = {1, FPS};
			v->framerate = {FPS, 1};
			v->gop_size = 100;
			v->max_b_frames = 2;
			v->bit_rate = 2000000;
			v->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
			if (avcodec_open2(v, c, nullptr) == 0) {
				printf("video encoder: %s\n", name);
				break;
			}
			avcodec_free_context(&v);
		}
		if (!v)
			return false;
		vs = avformat_new_stream(f, nullptr);
		avcodec_parameters_from_context(vs->codecpar, v);
		vs->time_base = v->time_base;
	}
	const AVCodec *ac = avcodec_find_encoder(AV_CODEC_ID_PCM_S16LE);
	if (!ac)
		return false;
	a = avcodec_alloc_context3(ac);
	a->sample_rate = RATE;
	a->sample_fmt = AV_SAMPLE_FMT_S16;
	a->time_base = {1, RATE};
	av_channel_layout_default(&a->ch_layout, 2);
	if (avcodec_open2(a, ac, nullptr) < 0)
		return false;
	as = avformat_new_stream(f, nullptr);
	avcodec_parameters_from_context(as->codecpar, a);
	as->time_base = a->time_base;
	if (avio_open(&f->pb, path, AVIO_FLAG_WRITE) < 0 || avformat_write_header(f, nullptr) < 0)
		return false;

	for (int n = 0; n < FPS * seconds; n++) {
		if (v) {
			AVFrame *fr = av_frame_alloc();
			fr->format = AV_PIX_FMT_YUV420P;
			fr->width = W;
			fr->height = H;
			av_frame_get_buffer(fr, 0);
			for (int y = 0; y < H; y++)
				for (int x = 0; x < W; x++)
					fr->data[0][y * fr->linesize[0] + x] =
						(uint8_t)(30 + 12 * (x < W / 2 ? n / 16 : n % 16));
			memset(fr->data[1], 128, fr->linesize[1] * H / 2);
			memset(fr->data[2], 128, fr->linesize[2] * H / 2);
			fr->pts = n;
			Encode(f, v, vs, fr);
			av_frame_free(&fr);
		}
		AVFrame *fr = av_frame_alloc();
		fr->format = AV_SAMPLE_FMT_S16;
		fr->nb_samples = RATE / FPS;
		fr->sample_rate = RATE;
		av_channel_layout_default(&fr->ch_layout, 2);
		av_frame_get_buffer(fr, 0);
		for (int i = 0; i < fr->nb_samples; i++) {
			const int64_t k = (int64_t)n * fr->nb_samples + i;
			const int16_t val = (int16_t)(1000 + k * 30000 / (RATE * SECONDS));
			((int16_t *)fr->data[0])[i * 2] = ((int16_t *)fr->data[0])[i * 2 + 1] = inverted ? -val : val;
		}
		fr->pts = (int64_t)n * fr->nb_samples;
		Encode(f, a, as, fr);
		av_frame_free(&fr);
	}
	if (v)
		Encode(f, v, vs, nullptr);
	Encode(f, a, as, nullptr);
	av_write_trailer(f);
	avio_closep(&f->pb);
	avcodec_free_context(&v);
	avcodec_free_context(&a);
	avformat_free_context(f);
	return true;
}

static int PictureNumber(const AVFrame *f)
{
	auto at = [f](int x) {
		return (int)std::lround((f->data[0][H / 2 * f->linesize[0] + x] - 30) / 12.0);
	};
	return at(W / 4) * 16 + at(W * 3 / 4);
}

static double SampleTime(float v)
{
	return (v * 32768.0 - 1000) * SECONDS / 30000;
}

static void TestDecoder(const char *path)
{
	MediaDecoder d;
	std::string err;
	CHECK(d.Open(path, false, false, err));
	CHECK(d.Info().hasVideo && d.Info().hasAudio);
	CHECK_NEAR(d.Info().durationUs, SECONDS * 1e6, 50000);
	CHECK(d.Info().frameUs == 40000);

	/* far from a keyframe, on one, just before one, backwards, end of file */
	for (double t : {3.96, 4.0, 3.999, 2.5, 2.53, 7.77, 0.0, 0.039, 9.98, 1.2}) {
		CHECK(d.SeekExact((int64_t)std::llround(t * 1e6)));
		MediaItem i;
		bool video = false, audio = false;
		int64_t last = -1;
		int expected = (int)std::floor((t + 0.001) * FPS + 1e-6);
		int pictures = 0;
		for (int n = 0; n < 40 && d.Next(i); n++) {
			CHECK(i.pts >= last);
			last = i.pts;
			if (i.isVideo) {
				if (!video)
					CHECK_NEAR(i.pts, t * 1e6, 1001);
				video = true;
				CHECK_NEAR(PictureNumber(i.frame.get()), expected + pictures, 0);
				pictures++;
			} else if (!audio) {
				audio = true;
				CHECK_NEAR(i.pts, t * 1e6, 50);
				CHECK_NEAR(SampleTime(i.planes[0][0]), t, 0.0008);
			}
		}
		CHECK(video && audio);
	}
	CHECK(!d.Open("does-not-exist.mkv", false, false, err) && !err.empty());
}

struct Recorder {
	std::mutex m;
	struct Pic {
		int n;
		uint64_t ts;
		uint64_t at;
	};
	std::vector<Pic> pics;
	std::vector<float> audio;
	uint64_t audioStart = 0, audioNext = 0;
	uint64_t startedAt = 0, endedAt = 0;
	int64_t maxGapNs = 0, minLeadNs = INT64_MAX;
	int ended = 0, stopped = 0;

	static uint64_t Now()
	{
		return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(
			       std::chrono::steady_clock::now().time_since_epoch())
			.count();
	}
	void Clear()
	{
		std::lock_guard<std::mutex> l(m);
		pics.clear();
		audio.clear();
		audioStart = audioNext = startedAt = endedAt = 0;
		maxGapNs = 0;
		minLeadNs = INT64_MAX;
		ended = stopped = 0;
	}
	/* length without the silence added after the end */
	size_t Heard() const
	{
		size_t n = audio.size();
		while (n && audio[n - 1] == 0)
			n--;
		return n;
	}
	ClipPlayer::Callbacks Callbacks()
	{
		ClipPlayer::Callbacks c;
		c.now = Now;
		c.video = [this](const MediaItem &i, uint64_t ts, bool) {
			std::lock_guard<std::mutex> l(m);
			pics.push_back({PictureNumber(i.frame.get()), ts, Now()});
		};
		c.audio = [this](const MediaItem &i, uint64_t ts, bool jump, size_t before) {
			std::lock_guard<std::mutex> l(m);
			minLeadNs = std::min(minLeadNs, (int64_t)(ts - Now()));
			if (!audioStart) {
				audioStart = ts;
			} else if (jump) { /* replaces, like libobs */
				if (ts < audioNext) {
					const double back = (double)(audioNext - ts) * i.sampleRate / 1e9;
					audio.resize(audio.size() - std::min(audio.size(), (size_t)std::llround(back)));
				}
			} else {
				maxGapNs = std::max(maxGapNs, (int64_t)std::llabs((int64_t)(ts - audioNext)));
			}
			const auto &p = i.planes[0];
			audioNext = ts + (p.size() - before) * 1000000000ull / i.sampleRate;
			audio.insert(audio.end(), p.begin() + before, p.end());
		};
		c.opened = [](const MediaInfo &) {};
		c.error = [](const std::string &e) { printf("player error: %s\n", e.c_str()); };
		c.started = [this]() { startedAt = Now(); };
		c.stopped = [this]() { stopped++; };
		c.ended = [this]() {
			endedAt = Now();
			ended++;
		};
		return c;
	}
};

static void Sleep(int ms)
{
	std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

static void TestPlayer(const char *path)
{
	Recorder rec;
	ClipPlayer pl(rec.Callbacks());
	ClipParams p;
	p.path = path;
	p.startUs = 2500000;
	p.endUs = 3500000;
	p.fadeInUs = 300000;
	p.fadeOutUs = 200000;
	pl.SetParams(p);
	Sleep(400);
	CHECK(pl.GetStatus().state == PlayState::Stopped);
	CHECK(rec.pics.empty());

	/* whole clip */
	const uint64_t t0 = Recorder::Now();
	pl.Restart();
	Sleep(1300);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 1);
		CHECK_NEAR((rec.startedAt - t0) / 1e6, 0, 30); /* ready in advance */
		CHECK_NEAR((rec.endedAt - rec.startedAt) / 1e6, 1070, 30);
		CHECK(rec.pics.size() == 26); /* 62 (half shown) ... 87 */
		for (size_t i = 0; i < rec.pics.size(); i++) {
			CHECK(rec.pics[i].n == 62 + (int)i);
			CHECK((int64_t)(rec.pics[i].at - rec.pics[i].ts) < 25000000);
		}
		CHECK(rec.Heard() == RATE);
		CHECK_NEAR((double)rec.audioStart - (double)rec.pics[0].ts, 0, 1e5);
		auto expect = [](double t) { return (float)((1000 + t * 3000) / 32768); };
		CHECK_NEAR(rec.audio[0], 0, 1e-6);
		CHECK_NEAR(rec.audio[RATE * 15 / 100], expect(2.65) * 0.5, 2e-4);
		CHECK_NEAR(rec.audio[RATE / 2], expect(3.0), 2e-4);
		CHECK_NEAR(rec.audio[RATE * 9 / 10], expect(3.4) * 0.5, 2e-4);
		CHECK_NEAR(rec.audio[RATE - 1], 0, 1e-4);
	}
	CHECK(pl.GetStatus().state == PlayState::Ended);
	CHECK_NEAR(pl.GetStatus().gain, 0, 0);

	/* sound with its own fades: 0.6 s in, none out; the picture keeps its own */
	rec.Clear();
	p.audioFades = true;
	p.audioInUs = 600000;
	pl.SetParams(p);
	pl.Restart();
	Sleep(220); /* 70 ms lead + 150 ms */
	{
		const ClipPlayer::Status st = pl.GetStatus();
		CHECK_NEAR(st.gain, (st.positionUs - 2500000) / 300000.0, 0.01);
	}
	Sleep(1100);
	{
		std::lock_guard<std::mutex> l(rec.m);
		auto expect = [](double t) { return (float)((1000 + t * 3000) / 32768); };
		CHECK(rec.Heard() == RATE);
		CHECK_NEAR(rec.audio[RATE * 3 / 10], expect(2.8) * 0.5, 2e-4);
		CHECK_NEAR(rec.audio[RATE * 95 / 100], expect(3.45), 2e-4);
	}
	CHECK_NEAR(pl.GetStatus().gain, 0, 0);
	p.audioFades = false;

	/* loop: no holes in the sound */
	rec.Clear();
	p.loop = true;
	p.endUs = 2900000;
	pl.SetParams(p);
	pl.Restart();
	Sleep(1500);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 0);
		CHECK_NEAR(rec.audio.size() / (double)RATE, 1.51, 0.06);
		CHECK(rec.minLeadNs > 60000000);
		CHECK_NEAR(rec.maxGapNs / 1e6, 0, 0.1);
	}

	/* fade out and stop also ends a loop */
	pl.FadeOutAndStop(200000);
	Sleep(100);
	CHECK(pl.GetStatus().gain < 0.7);
	Sleep(250);
	CHECK(rec.ended == 1);
	CHECK(pl.GetStatus().state == PlayState::Ended);
	CHECK_NEAR(pl.GetStatus().gain, 0, 1e-9);

	/* also if the loop goes back in the meantime: the level never steps */
	p.fadeInUs = p.fadeOutUs = 0;
	p.startUs = 2000000;
	p.endUs = 3000000;
	pl.SetParams(p);
	rec.Clear();
	pl.Restart();
	Sleep(70 + 900);
	pl.FadeOutAndStop(600000);
	Sleep(300);
	CHECK(pl.GetStatus().state == PlayState::Playing);
	CHECK_NEAR(pl.GetStatus().gain, 0.5, 0.05);
	Sleep(450);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 1);
		CHECK_NEAR(rec.Heard() / (double)RATE, 1.5, 0.03);
		const size_t f = rec.Heard() - RATE * 6 / 10;
		for (size_t i = 1; i < rec.Heard(); i++) {
			if (i % RATE == 0)
				continue; /* back to the start */
			if (std::fabs(rec.audio[i] - rec.audio[i - 1]) > 1e-3) {
				printf("step at %zu (fade from %zu): %f %f\n", i, f, rec.audio[i - 1], rec.audio[i]);
				CHECK(!"step");
				break;
			}
		}
	}
	p.startUs = 2500000;

	/* seek while idle shows the picture, resume goes on from there */
	rec.Clear();
	p.loop = false;
	p.endUs = 8000000;
	pl.SetParams(p);
	pl.SetPaused(true);
	pl.Seek(5000000);
	Sleep(200);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.pics.size() == 1 && rec.pics[0].n == 125);
		CHECK(rec.audio.empty());
	}
	CHECK(pl.GetStatus().state == PlayState::Paused);
	pl.SetPaused(false);
	Sleep(300);
	pl.SetPaused(true);
	Sleep(50);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.pics.size() >= 6 && rec.pics[1].n == 126);
		CHECK_NEAR(SampleTime(rec.audio[RATE / 100]) - 0.01, 5.0, 0.001);
	}
	const size_t n = rec.pics.size();
	Sleep(150);
	CHECK(rec.pics.size() == n);

	/* stop */
	rec.Clear();
	pl.SetPaused(false);
	Sleep(100);
	pl.Stop();
	Sleep(100);
	CHECK(rec.stopped == 1 && rec.ended == 0);
	CHECK(pl.GetStatus().state == PlayState::Stopped);

	/* missing file */
	p.path = "does-not-exist.mkv";
	pl.SetParams(p);
	pl.Restart();
	Sleep(100);
	CHECK(pl.GetStatus().state == PlayState::Error);
}

static void TestAudioOnly(const char *path)
{
	MediaDecoder d;
	std::string err;
	CHECK(d.Open(path, false, false, err));
	CHECK(!d.Info().hasVideo && d.Info().hasAudio);
	CHECK(d.SeekExact(6123000));
	MediaItem i;
	CHECK(d.Next(i) && !i.isVideo);
	CHECK_NEAR(i.pts, 6123000, 50);
	CHECK_NEAR(SampleTime(i.planes[0][0]), 6.123, 0.0008);
}

/* sound from another file: 5 s, opposite sign */
static void TestSoundFile(const char *path, const char *sound, const char *audioOnly)
{
	ClipReader r;
	std::string err;
	CHECK(r.Open(path, false, sound, err));
	CHECK(r.Info().hasVideo && r.Info().hasAudio && r.Info().soundError.empty());
	CHECK_NEAR(r.Info().durationUs, SECONDS * 1e6, 50000);
	for (double t : {3.96, 0.0, 2.53, 4.9, 7.77, 5.5, 1.2}) {
		CHECK(r.SeekExact((int64_t)std::llround(t * 1e6)));
		MediaItem i;
		int pictures = 0, blocks = 0;
		int64_t last = -1;
		const int expected = (int)std::floor((t + 0.001) * FPS + 1e-6);
		for (int n = 0; n < 40 && r.Next(i); n++) {
			CHECK(i.pts >= last);
			last = i.pts;
			if (i.isVideo) {
				CHECK_NEAR(PictureNumber(i.frame.get()), expected + pictures, 0);
				pictures++;
			} else {
				if (!blocks)
					CHECK_NEAR(i.pts, t * 1e6, 50);
				CHECK_NEAR(SampleTime(-i.planes[0][0]), i.pts / 1e6, 0.0008);
				blocks++;
			}
		}
		CHECK(pictures > 5);
		CHECK((blocks > 0) == (t < 5));
	}

	/* back to the original, and a file that is not there */
	for (const char *none : {"", "does-not-exist.wav"}) {
		r.SetSound(none);
		CHECK(r.Info().soundError.empty() == (*none == 0));
		CHECK(r.SeekExact(2000000));
		MediaItem i;
		while (r.Next(i) && i.isVideo)
			;
		CHECK(!i.isVideo);
		CHECK_NEAR(SampleTime(i.planes[0][0]), 2.0, 0.0008);
	}

	/* no video: only the sound file counts */
	CHECK(r.Open(audioOnly, false, sound, err));
	CHECK_NEAR(r.Info().durationUs, 5e6, 50000);
	CHECK(r.SeekExact(3000000));
	MediaItem i;
	CHECK(r.Next(i) && !i.isVideo);
	CHECK_NEAR(SampleTime(-i.planes[0][0]), 3.0, 0.0008);

	/* player: the sound file ends before the clip */
	Recorder rec;
	ClipPlayer pl(rec.Callbacks());
	ClipParams p;
	p.path = path;
	p.soundPath = sound;
	p.startUs = 4500000;
	p.endUs = 5500000;
	pl.SetParams(p);
	Sleep(400);
	pl.Restart();
	Sleep(1200);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 1 && rec.Heard() == RATE / 2);
		CHECK_NEAR(SampleTime(-rec.audio[0]), 4.5, 0.001);
		CHECK_NEAR((rec.endedAt - rec.startedAt) / 1e6, 1070, 30);
	}

	/* changed while playing: goes on from there, with a sound in step */
	p.startUs = 1000000;
	p.endUs = 2500000;
	p.soundPath.clear();
	pl.SetParams(p);
	Sleep(200);
	rec.Clear();
	pl.Restart();
	Sleep(700);
	p.soundPath = sound;
	pl.SetParams(p);
	Sleep(300);
	CHECK(pl.GetStatus().state == PlayState::Playing);
	CHECK_NEAR(pl.GetStatus().positionUs / 1e6, 1.95, 0.1);
	Sleep(900);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 1 && rec.stopped == 0);
		size_t k = 0;
		while (k < rec.audio.size() && rec.audio[k] > 0)
			k++;
		CHECK_NEAR(k / (double)RATE, 0.7, 0.06);
		CHECK(k < rec.audio.size());
		if (k < rec.audio.size()) {
			while (k < rec.audio.size() && rec.audio[k] >= 0)
				k++; /* silence in between */
			const double from = SampleTime(-rec.audio[k + RATE / 100]) - 0.01;
			CHECK_NEAR(from, 1.63, 0.06); /* 70 ms to start */
			CHECK_NEAR((rec.Heard() - k) / (double)RATE, 2.5 - from, 0.002);
		}
	}

	/* changed while paused: stays there */
	pl.SetPaused(true);
	pl.Seek(2000000);
	Sleep(150);
	p.soundPath.clear();
	pl.SetParams(p);
	Sleep(200);
	CHECK(pl.GetStatus().state == PlayState::Paused && pl.GetStatus().positionUs == 2000000);
	rec.Clear();
	pl.SetPaused(false);
	Sleep(200);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(!rec.audio.empty() && !rec.pics.empty());
		if (!rec.audio.empty())
			CHECK_NEAR(SampleTime(rec.audio[RATE / 100]) - 0.01, 2.0, 0.001);
	}
}

/* clip not kept ready: the file is closed while idle (Windows can rename it
 * only then), and everything else works the same */
static void TestRelease(const char *path)
{
	const char *moved = "mc_rel_moved.mkv";
	auto closed = [&]() { return rename(path, moved) == 0 && rename(moved, path) == 0; };
	Recorder rec;
	ClipPlayer pl(rec.Callbacks());
	pl.SetReady(false);
	ClipParams p;
	p.path = path;
	p.startUs = 2500000;
	p.endUs = 3500000;
	pl.SetParams(p);
	Sleep(300);
	CHECK(closed());
	CHECK(pl.GetStatus().state == PlayState::Stopped);
	CHECK(pl.GetStatus().info.width == W && pl.GetStatus().endUs == 3500000);

	auto whole = [&]() {
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(rec.ended == 1 && rec.pics.size() == 26 && rec.Heard() == RATE);
		CHECK(!rec.pics.empty() && rec.pics[0].n == 62);
		CHECK_NEAR((rec.endedAt - rec.startedAt) / 1e6, 1070, 30);
	};
	const uint64_t t0 = Recorder::Now();
	pl.Restart();
	Sleep(500);
	CHECK(!closed());
	Sleep(900);
	whole();
	printf("start of a released clip: %.0f ms\n", (rec.startedAt - t0) / 1e6);
	CHECK(closed());

	/* ready again before the start, as in the studio mode preview */
	rec.Clear();
	pl.SetReady(true);
	Sleep(250);
	CHECK(!closed());
	const uint64_t t1 = Recorder::Now();
	pl.Restart();
	Sleep(1300);
	whole();
	CHECK_NEAR((rec.startedAt - t1) / 1e6, 0, 30);

	/* released while playing: goes on to the end */
	rec.Clear();
	pl.Restart();
	Sleep(300);
	pl.SetReady(false);
	Sleep(1000);
	whole();
	CHECK(closed());

	/* paused: same place after a while */
	rec.Clear();
	pl.SetReady(true);
	pl.Restart();
	Sleep(500);
	pl.SetPaused(true);
	Sleep(50);
	const int64_t at = pl.GetStatus().positionUs;
	pl.SetReady(false);
	Sleep(150);
	CHECK(closed());
	CHECK(pl.GetStatus().state == PlayState::Paused && pl.GetStatus().positionUs == at);
	pl.SetReady(true);
	Sleep(200);
	rec.Clear();
	pl.SetPaused(false);
	Sleep(200);
	{
		std::lock_guard<std::mutex> l(rec.m);
		CHECK(!rec.audio.empty() && !rec.pics.empty());
		if (!rec.audio.empty())
			CHECK_NEAR((SampleTime(rec.audio[RATE / 100]) - 0.01) * 1e6, at, 1000);
	}
	pl.SetReady(false);
	pl.Stop();
	Sleep(150);
	CHECK(closed() && pl.GetStatus().state == PlayState::Stopped);

	/* file gone for a while */
	CHECK(rename(path, moved) == 0);
	pl.Restart();
	Sleep(150);
	CHECK(pl.GetStatus().state == PlayState::Error);
	CHECK(rename(moved, path) == 0);
	rec.Clear();
	pl.Restart();
	Sleep(1400);
	whole();
}

/* the clip lasts longer than its end, to let the background fade away */
static void TestTail(const char *path)
{
	Recorder rec;
	ClipPlayer pl(rec.Callbacks());
	ClipParams p;
	p.path = path;
	p.startUs = 2500000;
	p.endUs = 3100000;
	p.fadeOutUs = 200000;
	p.tailUs = 500000;
	pl.SetParams(p);
	Sleep(400);
	auto is = [&pl](PlayState s, bool leaving) {
		const ClipPlayer::Status st = pl.GetStatus();
		return st.state == s && st.leaving == leaving;
	};
	pl.Restart();
	{
		const ClipPlayer::Status st = pl.GetStatus(); /* never neither */
		CHECK(st.starting || st.state == PlayState::Playing);
	}
	Sleep(300);
	CHECK(is(PlayState::Playing, false) && !pl.GetStatus().starting);
	Sleep(550); /* 0.85 */
	CHECK(is(PlayState::Playing, true) && rec.ended == 0);
	CHECK(pl.GetStatus().positionUs == 3100000);
	CHECK_NEAR(pl.GetStatus().gain, 0, 0);
	pl.SetPaused(true); /* nothing left to pause */
	pl.FadeOutAndStop(300000);
	Sleep(50);
	CHECK(is(PlayState::Playing, true));
	Sleep(400);
	CHECK(is(PlayState::Ended, false) && rec.ended == 1);
	CHECK_NEAR((rec.endedAt - rec.startedAt) / 1e6, 1170, 30);
	CHECK(rec.Heard() == RATE * 6 / 10);

	/* restart and stop during the tail */
	pl.Restart();
	Sleep(800);
	CHECK(is(PlayState::Playing, true));
	pl.Restart();
	Sleep(200);
	CHECK(is(PlayState::Playing, false) && pl.GetStatus().positionUs < 2800000);
	Sleep(600);
	CHECK(is(PlayState::Playing, true));
	pl.Stop();
	CHECK(pl.GetStatus().stopping);
	Sleep(50);
	CHECK(is(PlayState::Stopped, false) && !pl.GetStatus().stopping && rec.ended == 1);

	/* a loop has no tail, until it is faded out */
	p.loop = true;
	pl.SetParams(p);
	pl.Restart();
	for (int i = 0; i < 28; i++) {
		Sleep(50);
		CHECK(is(PlayState::Playing, false));
	}
	pl.FadeOutAndStop(100000);
	Sleep(300);
	CHECK(is(PlayState::Playing, true) && pl.GetStatus().gain == 0);
	Sleep(500);
	CHECK(is(PlayState::Ended, false) && rec.ended == 2);

	/* missing file */
	p.path = "missing.mkv";
	pl.SetParams(p);
	pl.Restart();
	Sleep(150);
	CHECK(is(PlayState::Error, false) && !pl.GetStatus().starting);
}

int main(int argc, char **argv)
{
	av_log_set_level(AV_LOG_ERROR);
	if (argc > 1 && strcmp(argv[1], "release") == 0) {
		if (!MakeFile("mc_rel_av.mkv", true)) {
			printf("cannot create the test files\n");
			return 1;
		}
		TestRelease("mc_rel_av.mkv");
		remove("mc_rel_av.mkv");
		printf("release: %d failures\n", fails);
		return fails;
	}
	if (argc > 1 && strcmp(argv[1], "tail") == 0) {
		if (!MakeFile("mc_tail_av.mkv", true)) {
			printf("cannot create the test files\n");
			return 1;
		}
		TestTail("mc_tail_av.mkv");
		remove("mc_tail_av.mkv");
		printf("tail: %d failures\n", fails);
		return fails;
	}
	if (argc > 1 && strcmp(argv[1], "sound") == 0) {
		if (!MakeFile("mc_snd_av.mkv", true) || !MakeFile("mc_snd_a.mka", false) ||
		    !MakeFile("mc_snd_new.mka", false, 5, true)) {
			printf("cannot create the test files\n");
			return 1;
		}
		TestSoundFile("mc_snd_av.mkv", "mc_snd_new.mka", "mc_snd_a.mka");
		remove("mc_snd_av.mkv");
		remove("mc_snd_a.mka");
		remove("mc_snd_new.mka");
		printf("sound: %d failures\n", fails);
		return fails;
	}
	if (!MakeFile("mc_test_av.mkv", true) || !MakeFile("mc_test_a.mka", false)) {
		printf("cannot create the test files\n");
		return 1;
	}
	TestDecoder("mc_test_av.mkv");
	TestAudioOnly("mc_test_a.mka");
	TestPlayer("mc_test_av.mkv");
	remove("mc_test_av.mkv");
	remove("mc_test_a.mka");
	printf("media: %d failures\n", fails);
	return fails;
}
