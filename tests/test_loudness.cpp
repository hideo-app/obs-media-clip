// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "loudness.hpp"
#include "check.hpp"

#include <chrono>
#include <cstdio>

using namespace mc;

static MediaItem Sine(int rate, int channels, double seconds, double amplitude, double hz = 997)
{
	MediaItem m;
	m.sampleRate = rate;
	std::vector<float> v((size_t)(rate * seconds));
	for (size_t i = 0; i < v.size(); i++)
		v[i] = (float)(amplitude * std::sin(2 * 3.14159265358979 * hz * (double)i / rate));
	m.planes.assign(channels, v);
	return m;
}

static double Measure(const MediaItem &first, const MediaItem &second = MediaItem())
{
	LoudnessMeter meter(first.sampleRate, (int)first.planes.size());
	for (const MediaItem *m : {&first, &second})
		for (size_t i = 0; i < m->Samples(); i += 1024)
			meter.Add(*m, i, std::min<size_t>(1024, m->Samples() - i));
	return meter.Lufs();
}

static void TestMeter()
{
	/* BS.1770: a 0 dB sine at 997 Hz in one channel is -3.01 LUFS */
	for (int rate : {44100, 48000, 96000})
		CHECK_NEAR(Measure(Sine(rate, 2, 3, 1.0)), 0.0, 0.05);
	CHECK_NEAR(Measure(Sine(48000, 2, 3, 0.1)), -20.0, 0.05);
	CHECK_NEAR(Measure(Sine(48000, 1, 3, 0.1)), -20.0, 0.05); /* mono: both sides */
	CHECK_NEAR(Measure(Sine(48000, 2, 0.25, 0.1)), -20.0, 0.3); /* short */
	/* silence and much quieter parts do not count */
	CHECK_NEAR(Measure(Sine(48000, 2, 5, 0.1), Sine(48000, 2, 5, 0)), -20.0, 0.2);
	CHECK_NEAR(Measure(Sine(48000, 2, 5, 0.1), Sine(48000, 2, 5, 0.005)), -20.0, 0.2);
	CHECK(Measure(Sine(48000, 2, 2, 0)) == kSilence);
	/* bass counts less, the LFE channel nothing */
	CHECK(Measure(Sine(48000, 2, 3, 0.1, 30)) < -25);
	MediaItem lfe = Sine(48000, 6, 3, 0.1);
	for (int c : {0, 1, 2, 4, 5})
		lfe.planes[c].assign(lfe.planes[c].size(), 0.0f);
	CHECK(Measure(lfe) == kSilence);
}

static void TestVolume()
{
	bool limited;
	CHECK_NEAR(NormalizeVolume(-26, -15, limited), 10, 1e-9);
	CHECK(!limited);
	CHECK_NEAR(NormalizeVolume(-10, 0, limited), -6, 1e-9);
	CHECK(!limited);
	CHECK_NEAR(NormalizeVolume(-26, -5.55, limited), 4.5, 1e-9);
	CHECK(limited);
	CHECK_NEAR(NormalizeVolume(-69, -60, limited), 30, 1e-9);
}

static void Put(FILE *f, uint32_t v, int bytes)
{
	fwrite(&v, 1, bytes, f);
}

/* only the selected part is measured: 3 s at -20 LUFS, 3 s at -6 */
static void TestFile(const char *path)
{
	FILE *f = fopen(path, "wb");
	CHECK(f != nullptr);
	if (!f)
		return;
	const uint32_t bytes = 6 * 48000 * 4;
	fwrite("RIFF", 1, 4, f);
	Put(f, 36 + bytes, 4);
	fwrite("WAVEfmt ", 1, 8, f);
	Put(f, 16, 4);
	Put(f, 1, 2);
	Put(f, 2, 2);
	Put(f, 48000, 4);
	Put(f, 48000 * 4, 4);
	Put(f, 4, 2);
	Put(f, 16, 2);
	fwrite("data", 1, 4, f);
	Put(f, bytes, 4);
	for (double amplitude : {0.1, 0.5}) {
		const MediaItem sine = Sine(48000, 1, 3, amplitude);
		for (float v : sine.planes[0])
			for (int c = 0; c < 2; c++)
				Put(f, (uint32_t)(int32_t)std::lround(v * 32767), 2);
	}
	fclose(f);

	auto read = [path](double start, double end, const char *sound = "", const char *file = nullptr) {
		auto r = std::make_unique<LoudnessReader>(file ? file : path, sound, (int64_t)(start * 1e6),
							  (int64_t)(end * 1e6));
		for (int i = 0; i < 1000 && !r->Done(); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		CHECK(r->Done());
		return r;
	};
	auto r = read(0.5, 3);
	CHECK_NEAR(r->Lufs(), -20, 0.1);
	CHECK_NEAR(r->PeakDb(), -20, 0.05);
	r = read(3, 5.5);
	CHECK_NEAR(r->Lufs(), -6.02, 0.1);
	CHECK_NEAR(r->PeakDb(), -6.02, 0.05);
	CHECK_NEAR(read(0, 6)->Lufs(), -6.02, 0.4); /* the quiet half is gated out */
	CHECK_NEAR(read(0, 3, path, "missing.wav")->Lufs(), -20, 0.1);
	CHECK(read(0, 3, "", "missing.wav")->Lufs() == kSilence);
	CHECK(read(8, 9)->Lufs() == kSilence);
	{
		LoudnessReader stopped(path, "", 0, 6000000); /* closed while it works */
	}
	remove(path);
}

int main(int argc, char **argv)
{
	av_log_set_level(AV_LOG_QUIET);
	if (argc > 1) { /* to compare with other meters: file [start end] */
		LoudnessReader r(argv[1], "", argc > 3 ? (int64_t)(atof(argv[2]) * 1e6) : 0,
				 argc > 3 ? (int64_t)(atof(argv[3]) * 1e6) : INT64_MAX);
		while (!r.Done())
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		printf("%.2f LUFS, peak %.2f dB\n", r.Lufs(), r.PeakDb());
		return 0;
	}
	TestMeter();
	TestVolume();
	TestFile("mc_loudness.wav");
	printf("loudness: %d failures\n", fails);
	return fails;
}
