// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Loads the plugin in libobs, plays clips and checks pixels, sound and media
// controls. The editor is covered by ui_obs.cpp. See CMakeLists.txt for the arguments.

#include <obs.h>
#include <util/platform.h>

#include <QApplication>
#include <QEventLoop>
#include <QTimer>

#include <atomic>
#include <cmath>
#include <cstdio>

#include <windows.h>

#include "check.hpp"

static std::atomic<float> g_peak{0};

static void OnAudio(void *, obs_source_t *, const audio_data *a, bool)
{
	float m = 0;
	for (uint32_t i = 0; i < a->frames; i++)
		m = std::max(m, std::fabs(((const float *)a->data[0])[i]));
	g_peak = m;
}

struct Pixel {
	int r = -1, g = -1, b = -1, a = -1;
};

/* a pixel (default: the centre), drawn on transparent like in an SDR scene (premultiplied) */
static Pixel Grab(obs_source_t *s, int x = -1, int y = -1)
{
	Pixel p;
	obs_enter_graphics();
	const uint32_t cx = obs_source_get_width(s), cy = obs_source_get_height(s);
	if (cx && cy) {
		gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
		gs_stagesurf_t *st = gs_stagesurface_create(cx, cy, GS_RGBA);
		if (gs_texrender_begin_with_color_space(tr, cx, cy, GS_CS_SRGB)) {
			vec4 zero;
			vec4_zero(&zero);
			gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
			gs_ortho(0, (float)cx, 0, (float)cy, -100, 100);
			const bool prev = gs_set_linear_srgb(true);
			gs_blend_state_push();
			gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE,
						   GS_BLEND_INVSRCALPHA);
			obs_source_video_render(s);
			gs_blend_state_pop();
			gs_set_linear_srgb(prev);
			gs_texrender_end(tr);
			gs_stage_texture(st, gs_texrender_get_texture(tr));
			uint8_t *data;
			uint32_t line;
			if (gs_stagesurface_map(st, &data, &line)) {
				const uint8_t *c = data + line * (y < 0 ? cy / 2 : y) + 4 * (x < 0 ? cx / 2 : x);
				p.r = c[0];
				p.g = c[1];
				p.b = c[2];
				p.a = c[3];
				gs_stagesurface_unmap(st);
			}
		}
		gs_stagesurface_destroy(st);
		gs_texrender_destroy(tr);
	}
	obs_leave_graphics();
	return p;
}

static void Wait(int ms)
{
	QEventLoop loop;
	QTimer::singleShot(ms, &loop, &QEventLoop::quit);
	loop.exec();
}

static double Seconds(obs_source_t *s)
{
	return obs_source_media_get_time(s) / 1000.0;
}

/* fade level expected at the media time read around the grab */
static void CheckLevel(obs_source_t *s, const char *what, double got, double full, double fadeIn)
{
	const double level = std::min(1.0, Seconds(s) / fadeIn);
	printf("%s: %.0f at level %.2f\n", what, got, level);
	CHECK_NEAR(got, full * level, 14);
}

static void TestPlayback(const char *white)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", white);
	obs_data_set_double(d, "start", 1.3);
	obs_data_set_double(d, "end", 3.3);
	obs_data_set_double(d, "fade_in", 0.8);
	obs_data_set_double(d, "fade_out", 0.6);
	obs_source_t *s = obs_source_create("media_clip_source", "clip", d, nullptr);
	CHECK(s != nullptr);
	obs_source_add_audio_capture_callback(s, OnAudio, nullptr);
	Wait(400);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_STOPPED);
	CHECK(obs_source_get_width(s) == 640 && obs_source_get_height(s) == 360);
	CHECK(obs_source_media_get_duration(s) == 2000);

	/* on air: starts by itself, fading in */
	obs_set_output_source(0, s);
	Wait(400);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	Pixel p = Grab(s);
	CheckLevel(s, "black", p.r, 255, 0.8);
	CHECK(p.a == 255);
	CHECK_NEAR(g_peak, 0.125 * Seconds(s) / 0.8, 0.02);
	Wait(600);
	p = Grab(s);
	CHECK(p.r >= 253 && p.g >= 253 && p.b >= 253);
	CHECK_NEAR(g_peak, 0.125, 0.01);
	Wait(700); /* fading out */
	p = Grab(s);
	const double left = 2.0 - Seconds(s);
	printf("fade out: %d with %.2f s left\n", p.r, left);
	CHECK_NEAR(p.r, 255 * left / 0.6, 16);
	Wait(600);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_ENDED);
	CHECK(Grab(s).r <= 0);

	/* fade to a colour, changed while idle; then restart from the controls */
	obs_data_set_string(d, "fade_to", "color");
	obs_data_set_int(d, "fade_color", 0xFF0000FF); /* red */
	obs_source_update(s, d);
	obs_source_media_restart(s);
	Wait(400);
	p = Grab(s);
	CHECK(p.r >= 250);
	CheckLevel(s, "red", p.g, 255, 0.8);

	obs_data_set_string(d, "fade_to", "transparent");
	obs_source_update(s, d);
	obs_source_media_restart(s);
	Wait(400);
	p = Grab(s);
	/* premultiplied in linear light */
	CHECK_NEAR(p.r, 255 * (1.055 * std::pow(p.a / 255.0, 1 / 2.4) - 0.055), 4);
	CheckLevel(s, "alpha", p.a, 255, 0.8);

	/* controls */
	obs_source_media_play_pause(s, true);
	Wait(100);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PAUSED);
	obs_source_media_set_time(s, 1000);
	Wait(150);
	CHECK(obs_source_media_get_time(s) == 1000);
	CHECK(Grab(s).a == 255);
	/* arrows of the media bar: start (still paused), then fade out and stop */
	obs_source_media_previous(s);
	Wait(150);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PAUSED && obs_source_media_get_time(s) == 0);
	obs_source_media_play_pause(s, false);
	Wait(900);
	obs_source_media_previous(s);
	Wait(100);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING && Seconds(s) < 0.3);
	Wait(800);
	obs_source_media_next(s);
	Wait(300);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	CHECK_NEAR(Grab(s).a, 128, 25); /* half of the 0.6 s fade out */
	Wait(450);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_ENDED);
	obs_source_media_restart(s);
	Wait(100);
	obs_source_media_stop(s);
	Wait(150);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_STOPPED);
	CHECK(Grab(s).a <= 0);

	/* off air and back: starts again */
	obs_set_output_source(0, nullptr);
	Wait(150);
	obs_set_output_source(0, s);
	Wait(150);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	CHECK(Seconds(s) < 0.3);
	obs_set_output_source(0, nullptr);
	Wait(150);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_STOPPED);

	obs_source_remove_audio_capture_callback(s, OnAudio, nullptr);
	obs_source_release(s);
	obs_data_release(d);
}

/* the sound comes from another, louder file; then the original comes back */
static void TestSound(const char *white, const char *loud)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", white);
	obs_data_set_bool(d, "audio_replace", true);
	obs_data_set_string(d, "audio_file", loud);
	obs_data_set_double(d, "fade_in", 0.8);
	obs_source_t *s = obs_source_create("media_clip_source", "sound", d, nullptr);
	obs_source_add_audio_capture_callback(s, OnAudio, nullptr);
	Wait(300);
	obs_set_output_source(0, s);
	Wait(400);
	CHECK_NEAR(g_peak, 0.5 * Seconds(s) / 0.8, 0.05);
	Wait(600);
	CHECK_NEAR(g_peak, 0.5, 0.03);
	CHECK(Grab(s).r >= 253);
	obs_data_set_bool(d, "audio_replace", false);
	obs_source_update(s, d);
	Wait(400);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	CHECK_NEAR(Seconds(s), 1.35, 0.15);
	CHECK_NEAR(g_peak, 0.125, 0.01);
	obs_set_output_source(0, nullptr);
	obs_source_remove_audio_capture_callback(s, OnAudio, nullptr);
	obs_source_release(s);
	obs_data_release(d);
}

static bool ResetVideo(uint32_t cx, uint32_t cy)
{
	obs_video_info vi = {};
	vi.graphics_module = "libobs-d3d11";
	vi.fps_num = 60;
	vi.fps_den = 1;
	vi.base_width = vi.output_width = cx;
	vi.base_height = vi.output_height = cy;
	vi.output_format = VIDEO_FORMAT_NV12;
	vi.colorspace = VIDEO_CS_709;
	vi.range = VIDEO_RANGE_PARTIAL;
	vi.gpu_conversion = true;
	vi.scale_type = OBS_SCALE_BICUBIC;
	const int r = obs_reset_video(&vi);
	if (r != OBS_VIDEO_SUCCESS)
		printf("obs_reset_video failed: %d\n", r);
	return r == OBS_VIDEO_SUCCESS;
}

/* volume, changed while playing */
static void TestVolume(const char *white)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", white);
	obs_data_set_double(d, "volume", 6.0206);
	obs_source_t *s = obs_source_create("media_clip_source", "volume", d, nullptr);
	obs_source_add_audio_capture_callback(s, OnAudio, nullptr);
	obs_set_output_source(0, s);
	Wait(500);
	CHECK_NEAR(g_peak, 0.25, 0.01);
	obs_data_set_double(d, "volume", -6.0206);
	obs_source_update(s, d);
	Wait(300);
	CHECK_NEAR(g_peak, 0.0625, 0.005);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	obs_set_output_source(0, nullptr);
	obs_source_remove_audio_capture_callback(s, OnAudio, nullptr);
	obs_source_release(s);
	obs_data_release(d);
}

/* a 640x360 video on canvases of other proportions */
static void TestFit(const char *white)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", white);
	obs_source_t *s = obs_source_create("media_clip_source", "fit", d, nullptr);
	auto set = [&](const char *key, const char *value) {
		obs_data_set_string(d, key, value);
		obs_source_update(s, d);
		Wait(80);
	};
	auto is = [s](int x, int y, int level, int alpha) {
		const Pixel p = Grab(s, x, y);
		const bool ok = std::abs(p.r - level) <= 2 && std::abs(p.g - level) <= 2 && std::abs(p.a - alpha) <= 2;
		if (!ok)
			printf("pixel %d,%d: %d %d %d %d\n", x, y, p.r, p.g, p.b, p.a);
		return ok;
	};
	auto size = [s](uint32_t cx, uint32_t cy) {
		return obs_source_get_width(s) == cx && obs_source_get_height(s) == cy;
	};

	CHECK(ResetVideo(1280, 360));
	set("fit", "height");
	Wait(300);
	CHECK(size(1280, 360)); /* also before it plays */
	CHECK(Grab(s).a <= 0);
	obs_set_output_source(0, s);
	Wait(300);
	CHECK(is(320, 0, 255, 255) && is(959, 359, 255, 255));
	CHECK(is(319, 180, 0, 0) && is(960, 180, 0, 0));
	set("background", "black");
	CHECK(is(319, 180, 0, 255) && is(960, 180, 0, 255) && is(640, 180, 255, 255));
	set("fit", "width"); /* cut above and below */
	CHECK(size(1280, 360));
	CHECK(is(0, 0, 255, 255) && is(1279, 359, 255, 255));
	set("fit", "original");
	CHECK(size(640, 360));
	CHECK(is(0, 0, 255, 255) && is(639, 359, 255, 255));

	/* another canvas while in use */
	obs_set_output_source(0, nullptr);
	CHECK(ResetVideo(640, 720));
	set("fit", "width");
	obs_set_output_source(0, s);
	Wait(300);
	CHECK(size(640, 720));
	CHECK(is(0, 180, 255, 255) && is(639, 539, 255, 255));
	CHECK(is(320, 179, 0, 255) && is(320, 540, 0, 255));
	set("background", "transparent");
	CHECK(is(320, 179, 0, 0) && is(320, 540, 0, 0));
	set("fit", "height");
	CHECK(is(0, 0, 255, 255) && is(639, 719, 255, 255));

	/* the background fades with the picture */
	obs_data_set_double(d, "fade_in", 0.8);
	obs_data_set_string(d, "fade_to", "transparent");
	obs_data_set_string(d, "background", "black");
	set("fit", "width");
	obs_source_media_restart(s);
	Wait(400);
	CheckLevel(s, "background alpha", Grab(s, 320, 20).a, 255, 0.8);
	CheckLevel(s, "picture alpha", Grab(s).a, 255, 0.8);

	obs_set_output_source(0, nullptr);
	Wait(150);
	CHECK(Grab(s).a <= 0);
	obs_source_release(s);
	obs_data_release(d);
	Wait(100);
	CHECK(ResetVideo(1280, 720));
}

/* any other file: must open, play and show a picture (if it has one) */
static void TestFile(const char *file, bool hw)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", file);
	obs_data_set_double(d, "start", 0.5);
	obs_data_set_double(d, "fade_in", 0.8);
	obs_data_set_bool(d, "hw_decode", hw);
	obs_source_t *s = obs_source_create("media_clip_source", "file", d, nullptr);
	obs_source_add_audio_capture_callback(s, OnAudio, nullptr);
	g_peak = 0;
	obs_set_output_source(0, s);
	Wait(450);
	const double level = std::min(1.0, Seconds(s) / 0.8);
	const Pixel f = Grab(s);
	Wait(550);
	const Pixel p = Grab(s);
	/* the fade scales the picture evenly and leaves its alpha alone */
	CHECK_NEAR(f.r, p.r < 0 ? -1 : p.r * level, 12);
	CHECK_NEAR(f.a, p.a, 1);
	const char *name = strrchr(file, '/');
	printf("%s%s: %ux%u, state %d at %.2f s, pixel %d %d %d %d, peak %.3f\n", name ? name + 1 : file,
	       hw ? " (hw)" : "", obs_source_get_width(s), obs_source_get_height(s),
	       (int)obs_source_media_get_state(s), Seconds(s), p.r, p.g, p.b, p.a, g_peak.load());
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	obs_set_output_source(0, nullptr);
	obs_source_remove_audio_capture_callback(s, OnAudio, nullptr);
	obs_source_release(s);
	obs_data_release(d);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, nullptr, _IONBF, 0);
	QApplication app(argc, argv);
	if (argc < 4)
		return 2;
	/* libobs looks for its modules next to the exe: add the OBS folder */
	wchar_t dir[MAX_PATH];
	GetCurrentDirectoryW(MAX_PATH, dir);
	AddDllDirectory(dir);
	base_set_log_handler(
		[](int level, const char *f, va_list a, void *) {
			char buf[2048];
			vsnprintf(buf, sizeof(buf), f, a);
			if (level <= LOG_WARNING || strstr(buf, "media-clip") || getenv("MC_LOG"))
				printf("  log: %s\n", buf);
		},
		nullptr);
	if (!obs_startup("it-IT", nullptr, nullptr))
		return 2;
	obs_audio_info ai = {48000, SPEAKERS_STEREO};
	obs_reset_audio(&ai);
	if (!ResetVideo(1280, 720))
		return 2;
	obs_module_t *m = nullptr;
	CHECK(obs_open_module(&m, argv[1], argv[2]) == MODULE_SUCCESS);
	CHECK(m && obs_init_module(m));

	if (strcmp(argv[3], "--files") == 0) {
		for (int i = 4; i < argc; i++) {
			TestFile(argv[i], false);
			TestFile(argv[i], true);
		}
	} else {
		TestPlayback(argv[3]);
		TestVolume(argv[3]);
		TestFit(argv[3]);
		if (argc > 4)
			TestSound(argv[3], argv[4]);
	}

	obs_shutdown();
	printf("leaks: %ld\n", bnum_allocs());
	CHECK(bnum_allocs() == 0);
	printf("smoke: %d failures\n", fails);
	return fails;
}
