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

#include <winsock2.h>
#include <windows.h>

#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <set>
#include <vector>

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

/* the picture, drawn on transparent like in an SDR scene (premultiplied) */
struct Image {
	uint32_t cx = 0, cy = 0;
	std::vector<uint8_t> data;
	Pixel At(int x, int y) const
	{
		Pixel p;
		if (data.empty() || x < 0 || y < 0 || x >= (int)cx || y >= (int)cy)
			return p;
		const uint8_t *c = &data[4 * ((size_t)y * cx + x)];
		p.r = c[0];
		p.g = c[1];
		p.b = c[2];
		p.a = c[3];
		return p;
	}
};

static Image GrabAll(obs_source_t *s)
{
	Image image;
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
				image.cx = cx;
				image.cy = cy;
				image.data.resize((size_t)cx * cy * 4);
				for (uint32_t i = 0; i < cy; i++)
					memcpy(&image.data[(size_t)i * cx * 4], data + (size_t)i * line, cx * 4);
				gs_stagesurface_unmap(st);
			}
		}
		gs_stagesurface_destroy(st);
		gs_texrender_destroy(tr);
	}
	obs_leave_graphics();
	return image;
}

/* one pixel, by default the centre */
static Pixel Grab(obs_source_t *s, int x = -1, int y = -1)
{
	const Image i = GrabAll(s);
	return i.At(x < 0 ? (int)i.cx / 2 : x, y < 0 ? (int)i.cy / 2 : y);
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

/* opening a big file takes a while: by the clip, not by the clock */
static void WaitFor(obs_source_t *s, double seconds)
{
	for (int i = 0; i < 1000 && Seconds(s) < seconds; i++)
		Wait(4);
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
	if (r == OBS_VIDEO_SUCCESS)
		obs_set_video_levels(300, 1000); /* as OBS does: without them HDR is black */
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

/* ---- background with its own fade ---------------------------------------- */

/* green card as big as the canvas, below the clip */
static void RegisterCard()
{
	static obs_source_info card = {};
	card.id = "test_card";
	card.type = OBS_SOURCE_TYPE_INPUT;
	card.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	card.get_name = [](void *) { return "card"; };
	card.create = [](obs_data_t *, obs_source_t *s) { return (void *)s; };
	card.destroy = [](void *) {};
	card.get_width = [](void *) { return 4096u; };
	card.get_height = [](void *) { return 4096u; };
	card.video_render = [](void *, gs_effect_t *) {
		gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
		vec4 green;
		vec4_set(&green, 0, 1, 0, 1);
		gs_effect_set_vec4(gs_effect_get_param_by_name(solid, "color"), &green);
		while (gs_effect_loop(solid, "Solid"))
			gs_draw_sprite(nullptr, 0, 4096, 4096);
	};
	obs_register_source(&card);
}

/* Serves a file over HTTP; the first answer after Delay() is late. */
class SlowServer {
public:
	explicit SlowServer(const char *file)
	{
		std::ifstream f(file, std::ios::binary);
		data.assign(std::istreambuf_iterator<char>(f), {});
		WSADATA w;
		WSAStartup(MAKEWORD(2, 2), &w);
		listener = socket(AF_INET, SOCK_STREAM, 0);
		sockaddr_in a = {};
		a.sin_family = AF_INET;
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		int size = sizeof(a);
		bind(listener, (sockaddr *)&a, size);
		listen(listener, 8);
		getsockname(listener, (sockaddr *)&a, &size);
		url = "http://127.0.0.1:" + std::to_string(ntohs(a.sin_port)) + "/clip.mp4";
		thread = std::thread([this]() {
			for (;;) {
				const SOCKET s = accept(listener, nullptr, nullptr);
				if (s == INVALID_SOCKET)
					return;
				Answer(s);
				closesocket(s);
			}
		});
	}
	~SlowServer()
	{
		closesocket(listener);
		thread.join();
		WSACleanup();
	}
	void Delay(int ms) { delay = ms; }
	std::string url;

private:
	void Answer(SOCKET s)
	{
		std::string request;
		char buf[2048];
		while (request.find("\r\n\r\n") == std::string::npos) {
			const int n = recv(s, buf, sizeof(buf), 0);
			if (n <= 0)
				return;
			request.append(buf, n);
		}
		::Sleep(delay.exchange(0));
		size_t from = 0;
		const size_t range = request.find("bytes=");
		if (range != std::string::npos)
			from = std::min(data.size(), (size_t)std::stoull(request.substr(range + 6)));
		std::string head = range != std::string::npos ? "HTTP/1.1 206 Partial Content\r\n" : "HTTP/1.1 200 OK\r\n";
		if (range != std::string::npos)
			head += "Content-Range: bytes " + std::to_string(from) + "-" +
				std::to_string(data.size() - 1) + "/" + std::to_string(data.size()) + "\r\n";
		head += "Accept-Ranges: bytes\r\nConnection: close\r\nContent-Length: " +
			std::to_string(data.size() - from) + "\r\n\r\n";
		send(s, head.data(), (int)head.size(), 0);
		while (from < data.size()) {
			const int n = send(s, data.data() + from, (int)std::min<size_t>(65536, data.size() - from), 0);
			if (n <= 0)
				return;
			from += n;
		}
	}

	std::string data;
	SOCKET listener;
	std::atomic<int> delay{0};
	std::thread thread;
};

/* a clip over the green card, in a scene on air */
struct Stage {
	obs_data_t *d = obs_data_create();
	obs_scene_t *scene = obs_scene_create("stage");
	obs_source_t *clip = nullptr;
	obs_sceneitem_t *item = nullptr;

	Stage(const char *file, const char *fit)
	{
		obs_source_t *card = obs_source_create("test_card", "card", nullptr, nullptr);
		obs_scene_add(scene, card);
		obs_source_release(card);
		obs_data_set_string(d, "file", file);
		obs_data_set_string(d, "fit", fit);
		obs_data_set_string(d, "background", "black");
		obs_data_set_double(d, "background_fade", 0.6);
	}
	void Add()
	{
		clip = obs_source_create("media_clip_source", "clip", d, nullptr);
		item = obs_scene_add(scene, clip);
		obs_sceneitem_set_visible(item, false);
		obs_set_output_source(0, obs_scene_get_source(scene));
	}
	void Set(const char *key, double v)
	{
		obs_data_set_double(d, key, v);
		if (clip)
			obs_source_update(clip, d);
	}
	~Stage()
	{
		obs_set_output_source(0, nullptr);
		Wait(80);
		obs_source_release(clip);
		obs_scene_release(scene);
		obs_data_release(d);
	}
	Pixel At(int x, int y) { return Grab(obs_scene_get_source(scene), x, y); }
	/* how much of the card is covered, where there is no picture: 0..1 */
	double Cover(int x = 5, int y = 5)
	{
		const Pixel p = At(x, y);
		if (p.r > 2 || p.b > 2)
			printf("not a black background: %d %d %d\n", p.r, p.g, p.b);
		CHECK(p.r <= 2 && p.b <= 2);
		const double e = p.g / 255.0;
		return 1 - (e <= 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4));
	}
	void Show(bool on) { obs_sceneitem_set_visible(item, on); }
	int State() { return obs_source_media_get_state(clip); }
};

/* canvas 1280x360, picture 640x360 in the middle: bars 320 wide */
static void TestBackground(const char *white)
{
	ResetVideo(1280, 360);
	Stage s(white, "height");
	s.Set("start", 1);
	s.Set("end", 2.4);
	s.Set("fade_in", 0.4);
	s.Set("fade_out", 0.3);
	s.Add();
	Wait(300);
	const int cx = 640, cy = 180;
	auto is = [&](int x, int r, int g) {
		const Pixel p = s.At(x, cy);
		const bool ok = std::abs(p.r - r) <= 3 && std::abs(p.g - g) <= 3;
		if (!ok)
			printf("at %d: %d %d %d\n", x, p.r, p.g, p.b);
		return ok;
	};
	CHECK(is(5, 0, 255) && is(cx, 0, 255));

	/* in, whole clip, out */
	s.Show(true);
	Wait(200);
	CHECK_NEAR(s.Cover(), 0.35, 0.1);
	Wait(100);
	CHECK_NEAR(s.Cover(), 0.52, 0.1);
	Pixel p = s.At(cx, cy);
	printf("middle of the entry: %d %d %d\n", p.r, p.g, p.b);
	CHECK(p.r > 60 && p.r < 200 && p.g > p.r + 20); /* dim picture, card behind */
	Wait(450);
	CHECK(is(5, 0, 0) && is(319, 0, 0) && is(320, 255, 255) && is(cx, 255, 255));
	Wait(915); /* 0.2 after the end; the clip starts after 0.07 */
	CHECK(s.State() == OBS_MEDIA_STATE_PLAYING);
	const double c1 = s.Cover(), c2 = s.Cover(cx, cy);
	CHECK_NEAR(c1, 0.67, 0.12);
	CHECK_NEAR(c2, c1, 0.06);
	Wait(200);
	CHECK_NEAR(s.Cover(), 0.33, 0.12);
	Wait(300);
	CHECK(s.State() == OBS_MEDIA_STATE_ENDED);
	CHECK(is(5, 0, 255) && is(cx, 0, 255));

	/* restart, seek and pause on air: the background stays */
	obs_source_media_restart(s.clip);
	Wait(200);
	CHECK_NEAR(s.Cover(), 0.33, 0.12); /* it had left: comes back gently */
	obs_source_media_restart(s.clip);
	Wait(50);
	CHECK(s.Cover() > 0.33);
	Wait(500);
	CHECK(is(5, 0, 0));
	obs_source_media_restart(s.clip);
	for (int i = 0; i < 8; i++) {
		CHECK(is(5, 0, 0));
		Wait(15);
	}
	obs_source_media_set_time(s.clip, 700);
	for (int i = 0; i < 5; i++) {
		CHECK(is(5, 0, 0));
		Wait(15);
	}
	obs_source_media_play_pause(s.clip, true);
	Wait(100);
	CHECK(is(5, 0, 0) && is(cx, 255, 255));
	/* restart while leaving: turns back from where it is */
	obs_source_media_play_pause(s.clip, false);
	Wait(950);
	const double leaving = s.Cover();
	obs_source_media_restart(s.clip);
	Wait(60);
	CHECK(leaving > 0.2 && leaving < 0.9);
	CHECK(s.Cover() > leaving - 0.1 && s.Cover() < leaving + 0.35);
	/* stop: gone at once */
	Wait(500);
	CHECK(is(5, 0, 0));
	obs_source_media_stop(s.clip);
	Wait(60);
	CHECK(is(5, 0, 255) && is(cx, 0, 255));
	CHECK(s.State() == OBS_MEDIA_STATE_STOPPED);
	/* fade out and stop: the picture first */
	obs_source_media_restart(s.clip);
	Wait(750);
	obs_source_media_next(s.clip);
	Wait(150);
	p = s.At(cx, cy);
	CHECK(p.r > 80 && p.r < 180 && is(5, 0, 0));
	Wait(450);
	CHECK_NEAR(s.Cover(cx, cy), 0.5, 0.12);
	CHECK(s.State() == OBS_MEDIA_STATE_PLAYING);
	Wait(450);
	CHECK(s.State() == OBS_MEDIA_STATE_ENDED && is(5, 0, 255));

	/* hidden half way, shown again: from zero */
	s.Show(false);
	Wait(100);
	s.Show(true);
	Wait(300);
	CHECK_NEAR(s.Cover(), 0.5, 0.12);
	s.Show(false);
	Wait(30);
	CHECK(is(5, 0, 255));
	s.Show(true);
	Wait(40);
	CHECK(s.Cover() < 0.2);
	for (int i = 0; i < 9; i++) { /* quick on and off, ends on */
		s.Show(i % 2 != 0);
		Wait(12 + i * 3);
	}
	s.Show(true);
	Wait(300);
	CHECK_NEAR(s.Cover(), 0.5, 0.12);
	CHECK_NEAR(Seconds(s.clip), 0.23, 0.1);
	Wait(450);
	CHECK(is(5, 0, 0) && is(cx, 255, 255));

	/* loop: the background never moves */
	obs_data_set_bool(s.d, "loop", true);
	s.Set("end", 1.5);
	Wait(100);
	for (int i = 0; i < 40; i++) {
		CHECK(is(5, 0, 0));
		Wait(30);
	}
	CHECK(s.State() == OBS_MEDIA_STATE_PLAYING);
	/* without "show nothing at the end" the black stays */
	obs_data_set_bool(s.d, "loop", false);
	obs_data_set_bool(s.d, "clear_on_end", false);
	s.Set("end", 1.6);
	Wait(1300);
	CHECK(s.State() == OBS_MEDIA_STATE_ENDED && is(5, 0, 0) && is(cx, 0, 0));
}

static void TestBackgroundFadeTo(const char *white)
{
	ResetVideo(1280, 360);
	Stage s(white, "height");
	s.Set("fade_in", 1.0);
	s.Set("end", 1.8);
	s.Set("fade_out", 0.4);
	s.Add();
	Wait(300);
	/* transparent: to the black background */
	obs_data_set_string(s.d, "fade_to", "transparent");
	s.Set("end", 1.8);
	s.Show(true);
	Wait(300);
	CHECK_NEAR(s.Cover(), 0.5, 0.12);
	Wait(515); /* the clip starts after 0.07 */
	CHECK_NEAR(s.Cover(), 1, 0.01);
	Pixel p = s.At(640, 180);
	CHECK_NEAR(p.r, 190, 25);
	CHECK_NEAR(p.r, p.g, 2);
	s.Show(false);
	/* colour: the whole frame begins and ends with it */
	obs_data_set_string(s.d, "fade_to", "color");
	obs_data_set_int(s.d, "fade_color", 0xFFFF0000); /* blue */
	s.Set("end", 1.8);
	Wait(50);
	s.Show(true);
	Wait(60);
	p = s.At(5, 5);
	printf("colour, entry: %d %d %d\n", p.r, p.g, p.b);
	CHECK(p.r <= 2 && p.b > 40 && p.g > 200);
	Wait(705);
	p = s.At(5, 5);
	CHECK(p.r <= 2 && p.g <= 2);
	CHECK_NEAR(p.b, 255 * 0.3, 25);
	Wait(1400); /* 2.1: 0.3 after the end */
	p = s.At(640, 180);
	CHECK(p.r <= 2 && p.b > 140 && p.b < 220 && p.g > 140 && p.g < 220);
	Wait(450);
	p = s.At(5, 5);
	CHECK(p.g == 255 && p.b == 0);
}

/* the background comes in while the file is still being opened */
static void TestSlowFile(const char *white)
{
	ResetVideo(1280, 360);
	SlowServer server(white);
	for (bool known : {false, true}) {
		Stage s(server.url.c_str(), "height");
		s.Set("fade_in", 0.3);
		if (!known)
			server.Delay(1100);
		s.Add();
		if (known) {
			Wait(500);
			CHECK(s.State() == OBS_MEDIA_STATE_STOPPED);
			server.Delay(1100);
		}
		s.Show(true);
		Wait(300);
		CHECK(s.State() != OBS_MEDIA_STATE_PLAYING);
		CHECK_NEAR(s.Cover(), 0.5, 0.12);
		CHECK_NEAR(s.Cover(640, 180), 0.5, 0.12);
		Wait(450);
		CHECK(s.State() != OBS_MEDIA_STATE_PLAYING);
		CHECK(s.Cover() > 0.99 && s.Cover(640, 180) > 0.99);
		int waited = 750;
		while (s.State() != OBS_MEDIA_STATE_PLAYING && waited < 4000) {
			CHECK(s.Cover() > 0.99);
			Wait(20);
			waited += 20;
		}
		printf("slow file (%s): playing after %d ms\n", known ? "known" : "new", waited);
		Wait(500);
		CHECK(s.At(640, 180).r >= 253 && s.Cover() > 0.99);
		/* hidden while it opens; then stopped with a fade while it opens */
		s.Show(false);
		Wait(100);
		server.Delay(700);
		s.Show(true);
		Wait(200);
		s.Show(false);
		Wait(30);
		CHECK(s.Cover() < 0.01);
		Wait(800);
		CHECK(s.State() == OBS_MEDIA_STATE_STOPPED);
		server.Delay(1500);
		s.Show(true);
		Wait(700);
		obs_source_media_next(s.clip);
		Wait(300);
		CHECK_NEAR(s.Cover(), 0.5, 0.15);
		Wait(450);
		CHECK(s.Cover() < 0.01);
		Wait(600);
		CHECK(s.Cover() < 0.01 && s.State() == OBS_MEDIA_STATE_STOPPED);
	}
	/* missing file: no black frame */
	Stage s("C:/does-not-exist.mp4", "height");
	s.Add();
	Wait(100);
	s.Show(true);
	for (int i = 0; i < 20; i++) {
		CHECK(s.Cover() < 0.05);
		Wait(20);
	}
	CHECK(s.State() == OBS_MEDIA_STATE_ERROR && s.Cover() < 0.001);
}

/* white videos of other proportions on a 16:9 canvas */
static void TestShape(const char *file)
{
	ResetVideo(1280, 720);
	for (const char *fit : {"width", "height"}) {
		Stage s(file, fit);
		s.Set("fade_in", 0.3);
		s.Set("fade_out", 0.2);
		s.Set("end", 1.2);
		s.Add();
		Wait(400);
		s.Show(true);
		Wait(300);
		const Pixel half = s.At(5, 5);
		Wait(450);
		int black = 0, white = 0, other = 0;
		for (int i = 0; i < 16; i++) {
			const Pixel p = fit[0] == 'w' ? s.At(640, i * 47) : s.At(i * 85, 360);
			(p.r <= 2 && p.g <= 2 ? black : p.r >= 250 && p.g >= 250 ? white : other)++;
		}
		WaitFor(s.clip, 1.199);
		Wait(300); /* half way out */
		const double out = s.Cover(640, 360);
		Wait(500);
		const Pixel end = s.At(640, 360);
		printf("%s, %s: %d black and %d white points, card at half way %d, out %.2f\n",
		       strrchr(file, '/') ? strrchr(file, '/') + 1 : file, fit, black, white, half.g, out);
		CHECK(half.g > 150 && other == 0 && white >= 8);
		CHECK_NEAR(out, 0.5, 0.17);
		CHECK(end.g == 255 && end.r == 0);
	}
}

/* ---- crop ----------------------------------------------------------------- */

/* A white video with coloured borders, a tenth of its size on every side. */
static void TestCrop(const char *file)
{
	ResetVideo(1280, 720);
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", file);
	obs_source_t *s = obs_source_create("media_clip_source", "crop", d, nullptr);
	Wait(500);
	obs_set_output_source(0, s);
	Wait(400);
	const int w = (int)obs_source_get_width(s), h = (int)obs_source_get_height(s);
	printf("%s: %dx%d\n", strrchr(file, '/') ? strrchr(file, '/') + 1 : file, w, h);
	auto set = [&](int top, int bottom, int left, int right, const char *fit) {
		obs_data_set_int(d, "crop_top", top);
		obs_data_set_int(d, "crop_bottom", bottom);
		obs_data_set_int(d, "crop_left", left);
		obs_data_set_int(d, "crop_right", right);
		obs_data_set_string(d, "fit", fit);
		obs_data_set_string(d, "background", "black");
		obs_source_update(s, d);
		Wait(80);
	};
	auto size = [s](int cx, int cy) {
		return (int)obs_source_get_width(s) == cx && (int)obs_source_get_height(s) == cy;
	};
	auto level = [s](int x, int y) { /* 255 white, 0 black, -1 a border */
		const Pixel p = Grab(s, x, y);
		if (p.r >= 235 && p.g >= 235 && p.b >= 235)
			return 255;
		return p.r <= 3 && p.g <= 3 && p.b <= 3 ? 0 : -1;
	};
	const int bw = w / 10, bh = h / 10, m = 4;
	CHECK(level(w / 2, m) == -1 && level(w / 2, h - m) == -1 && level(m, h / 2) == -1 && level(w - m, h / 2) == -1);

	/* each side takes away its own border */
	set(bh, 0, 0, 0, "original");
	CHECK(size(w, h - bh));
	CHECK(level(w / 2, m) == 255 && level(w / 2, h - bh - m) == -1 && level(m, h / 2) == -1);
	set(0, bh, 0, 0, "original");
	CHECK(level(w / 2, m) == -1 && level(w / 2, h - bh - m) == 255);
	set(0, 0, bw, 0, "original");
	CHECK(size(w - bw, h));
	CHECK(level(m, h / 2) == 255 && level(w - bw - m, h / 2) == -1);
	set(0, 0, 0, bw, "original");
	CHECK(level(m, h / 2) == -1 && level(w - bw - m, h / 2) == 255);

	/* fitted: bars above and below cut, picture still wider than the canvas */
	const int cx = w - 2 * bw, cy = h - 2 * bh;
	for (const char *fit : {"width", "height"}) {
		set(bh, bh, bw, bw, fit);
		CHECK(size(1280, 720));
		const double scale = fit[0] == 'w' ? 1280.0 / cx : 720.0 / cy;
		const int left = (int)((1280 - cx * scale) / 2), top = (int)((720 - cy * scale) / 2);
		CHECK(level(640, 360) == 255);
		CHECK(level(std::max(left, 0) + m, 360) == 255 && level(640, std::max(top, 0) + m) == 255);
		CHECK(level(1279 - std::max(left, 0) - m, 360) == 255 && level(640, 719 - std::max(top, 0) - m) == 255);
		if (left > m) /* no border on the background */
			CHECK(level(left - m, 360) == 0 && level(1279 - left + m, 360) == 0 && level(m, m) == 0);
		if (top > m)
			CHECK(level(640, top - m) == 0 && level(640, 719 - top + m) == 0);
	}
	set(bh, bh, 0, 0, "width"); /* the sides are kept */
	const int top = (int)((720 - cy * 1280.0 / w) / 2);
	CHECK(level(m, 360) == -1);
	if (top > m)
		CHECK(level(640, top - m) == 0 && level(640, top + m) == 255);

	/* a crop bigger than the picture is refused, 0 is as before */
	set(h, 0, 0, 0, "original");
	CHECK(size(w, h) && level(w / 2, m) == -1 && level(w / 2, h / 2) == 255);
	set(0, 0, 0, 0, "original");
	CHECK(size(w, h) && level(w / 2, m) == -1);

	/* faded too */
	obs_data_set_double(d, "fade_in", 0.8);
	set(bh, bh, bw, bw, "original");
	obs_source_media_restart(s);
	Wait(400);
	CHECK(size(cx, cy));
	CheckLevel(s, "cropped", Grab(s, m, m).r, 255, 0.8);
	obs_set_output_source(0, nullptr);
	Wait(100);
	CHECK(size(cx, cy)); /* also when it is not playing */
	obs_source_release(s);
	obs_data_release(d);
	Wait(100);
}

/* A video of one grey, another one at every picture, with red borders of a tenth
 * of its size: cropped, all that is seen must belong to the same picture. */
static void TestCropMoving(const char *file)
{
	ResetVideo(1280, 720);
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", file);
	obs_data_set_string(d, "background", "black");
	obs_source_t *s = obs_source_create("media_clip_source", "moving", d, nullptr);
	Wait(500);
	const int w = (int)obs_source_get_width(s), h = (int)obs_source_get_height(s);
	const int bw = w / 10, bh = h / 10;
	for (const char *fit : {"original", "width", "height"}) {
		for (const char *sides : {"none", "all", "left and right", "above and below"}) {
			const bool x = sides[0] == 'l' || strcmp(sides, "all") == 0;
			const bool y = strcmp(sides, "above and below") == 0 || strcmp(sides, "all") == 0;
			/* cropped from the first picture on: nothing old to look at */
			obs_set_output_source(0, nullptr);
			Wait(60);
			obs_data_set_int(d, "crop_left", x ? bw : 0);
			obs_data_set_int(d, "crop_right", x ? bw : 0);
			obs_data_set_int(d, "crop_top", y ? bh : 0);
			obs_data_set_int(d, "crop_bottom", y ? bh : 0);
			obs_data_set_string(d, "fit", fit);
			obs_source_update(s, d);
			obs_set_output_source(0, s);
			Wait(50);
			WaitFor(s, 0.15);
			/* the grey area on the source */
			const int cw = x ? w - 2 * bw : w, ch = y ? h - 2 * bh : h;
			const double cx = fit[0] == 'o' ? cw : 1280, cy = fit[0] == 'o' ? ch : 720;
			const double k = fit[0] == 'o' ? 1 : fit[0] == 'w' ? cx / cw : cy / ch;
			const double gw = (w - 2 * bw) * k, gh = (h - 2 * bh) * k;
			const double l = std::max(0.0, (cx - gw) / 2), t = std::max(0.0, (cy - gh) / 2);
			const double m = 1 + 3 * std::max(1.0, k); /* off the smeared edge of the red */
			std::set<int> levels;
			int torn = 0;
			for (int n = 0; n < 12; n++) {
				const Image image = GrabAll(s);
				const Pixel first = image.At((int)cx / 2, (int)cy / 2);
				levels.insert(first.r / 10);
				bool same = first.r > 20;
				for (int i = 0; i < 9; i++)
					for (int j = 0; j < 9; j++) {
						const Pixel p = image.At((int)(l + m + (cx - 2 * l - 2 * m) * i / 8.01),
									 (int)(t + m + (cy - 2 * t - 2 * m) * j / 8.01));
						const bool ok = std::abs(p.r - first.r) <= 3 && std::abs(p.g - first.r) <= 3 &&
								std::abs(p.b - first.r) <= 3;
						if (!ok && same && !torn)
							printf("point %d,%d: %d %d %d, middle %d\n", i, j, p.r, p.g, p.b, first.r);
						same = same && ok;
					}
				torn += !same;
				Wait(37);
			}
			if (torn || levels.size() < 4) {
				printf("%s %dx%d, fit %s, crop %s: %d of 12 torn, %d levels\n",
				       strrchr(file, '/') ? strrchr(file, '/') + 1 : file, w, h, fit, sides, torn,
				       (int)levels.size());
				fails++;
			}
		}
	}
	obs_set_output_source(0, nullptr);
	Wait(60);
	obs_source_release(s);
	obs_data_release(d);
	Wait(100);
}

/* Colours and alpha are the same with the sides cropped or not (any format).
 * The sums are to compare two builds of the plugin. */
static void TestCropColours(const char *file)
{
	ResetVideo(1280, 720);
	for (const char *background : {"transparent", "black"}) {
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "file", file);
		obs_data_set_string(d, "background", background);
		obs_source_t *s = obs_source_create("media_clip_source", "colours", d, nullptr);
		obs_set_output_source(0, s);
		Wait(300);
		obs_source_media_play_pause(s, true);
		obs_source_media_set_time(s, 500);
		Wait(300);
		std::string sums;
		Image whole;
		for (const char *fit : {"original", "width", "height"}) {
			obs_data_set_string(d, "fit", fit);
			obs_source_update(s, d);
			Wait(60);
			whole = GrabAll(s);
			unsigned sum = 2166136261u;
			for (uint8_t b : whole.data)
				sum = (sum ^ b) * 16777619u;
			sums += " " + std::to_string(sum);
		}
		obs_data_set_int(d, "crop_left", 40);
		obs_data_set_int(d, "crop_right", 40);
		obs_source_update(s, d);
		Wait(60);
		const Image cropped = GrabAll(s);
		int worst = 0, seen = 0, off = 0;
		CHECK(cropped.data.size() == whole.data.size() && !whole.data.empty());
		for (int y = 0; y < 720; y++)
			for (int x = 0; x < 1280; x++) {
				const Pixel a = whole.At(x, y), b = cropped.At(x, y);
				if (b.a <= 0 || (b.r == 0 && b.g == 0 && b.b == 0))
					continue; /* cut away */
				/* sharp edges are not compared: HDR is converted before the
				 * scaling and not after, and the crop leaves no trace of
				 * what is beyond it */
				bool flat = true;
				for (const int k : {-2, 2}) {
					const Pixel u = whole.At(x + k, y), v = whole.At(x, y + k), c = cropped.At(x + k, y);
					for (const Pixel &n : {u, v})
						flat = flat && std::abs(n.r - a.r) + std::abs(n.g - a.g) + std::abs(n.b - a.b) <= 6;
					flat = flat && c.a > 0 && (c.r || c.g || c.b);
				}
				if (!flat)
					continue;
				seen++;
				const int e = std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b),
							std::abs(a.a - b.a)});
				worst = std::max(worst, e);
				off += e > 2;
			}
		printf("%s, %s: %d pixels, %d differ, by %d at most, sums%s\n",
		       strrchr(file, '/') ? strrchr(file, '/') + 1 : file, background, seen, off, worst, sums.c_str());
		CHECK(seen > 100000 && off <= seen / 10000); /* a few corners */
		obs_set_output_source(0, nullptr);
		Wait(60);
		obs_source_release(s);
		obs_data_release(d);
		Wait(60);
	}
}

/* ---- what OBS puts in a recording ---------------------------------------- */

/* the whole mix, as the encoders get it */
struct Mix {
	std::mutex m;
	uint64_t from = 0;
	std::vector<float> data;
	std::vector<std::pair<uint64_t, int>> luma; /* centre of each picture */

	static void Audio(void *p, size_t, audio_data *a)
	{
		Mix &x = *(Mix *)p;
		std::lock_guard<std::mutex> l(x.m);
		if (!x.from)
			x.from = a->timestamp;
		const float *f = (const float *)a->data[0];
		x.data.insert(x.data.end(), f, f + a->frames);
	}
	static void Video(void *p, video_data *v)
	{
		Mix &x = *(Mix *)p;
		std::lock_guard<std::mutex> l(x.m);
		x.luma.push_back({v->timestamp, v->data[0][360 * v->linesize[0] + 640]});
	}
	Mix(bool video = false)
	{
		obs_add_raw_audio_callback(0, nullptr, Audio, this);
		if (video)
			obs_add_raw_video_callback(nullptr, Video, this);
		withVideo = video;
	}
	~Mix()
	{
		obs_remove_raw_audio_callback(0, Audio, this);
		if (withVideo)
			obs_remove_raw_video_callback(Video, this);
	}
	size_t Index(uint64_t ts) const { return ts < from ? 0 : (size_t)((ts - from) * 48 / 1000000); }
	bool withVideo = false;
};

struct Span {
	double start = -1, end = -1; /* ms from the first time given: first and last sound */
	int holes = 0;               /* silences of 64 samples or more in between */
	int clicks = 0;              /* steps in the 440 Hz wave */
	std::string where;
};

static Span Listen(Mix &x, uint64_t a, uint64_t b)
{
	std::lock_guard<std::mutex> l(x.m);
	Span r;
	const size_t i0 = x.Index(a), i1 = std::min(x.data.size(), x.Index(b));
	size_t first = i1, last = 0;
	for (size_t i = i0; i < i1; i++) {
		if (std::fabs(x.data[i]) > 1e-4f) {
			first = std::min(first, i);
			last = i;
		}
	}
	if (first >= i1)
		return r;
	r.start = (first - i0) / 48.0;
	r.end = (last - i0) / 48.0;
	auto note = [&](const char *what, size_t i, size_t n) {
		char t[64];
		snprintf(t, sizeof(t), " %s@%.1fms(%zu)", what, (i - first) / 48.0, n);
		if (r.where.size() < 300)
			r.where += t;
	};
	size_t zeros = 0, lastClick = 0;
	for (size_t i = first; i <= last; i++) {
		if (std::fabs(x.data[i]) <= 1e-4f) {
			zeros++;
		} else {
			if (zeros >= 64) {
				r.holes++;
				note("hole", i - zeros, zeros);
			}
			zeros = 0;
		}
		/* the edges of holes are not counted twice */
		if (i > first + 1 && i < last && std::fabs(x.data[i + 1] - 2 * x.data[i] + x.data[i - 1]) > 0.006f &&
		    i > lastClick + 200) {
			lastClick = i;
			r.clicks++;
			note("click", i, 0);
		}
	}
	return r;
}

static obs_source_t *Tone(const char *file, double start, double end, bool loop)
{
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", file);
	obs_data_set_double(d, "start", start);
	obs_data_set_double(d, "end", end);
	obs_data_set_bool(d, "loop", loop);
	obs_source_t *s = obs_source_create("media_clip_source", "tone", d, nullptr);
	obs_data_release(d);
	Wait(500);
	return s;
}

/* MC_REC = file.mkv: also a real recording, with FLAC sound. Now and then OBS
 * crashes when it stops: ffmpeg_output frees its encoder while a picture is
 * still being encoded. The recording is complete by then. */
struct Recording {
	obs_output_t *out = nullptr;
	Recording()
	{
		const char *path = getenv("MC_REC");
		if (!path)
			return;
		obs_module_t *m = nullptr;
		char dir[MAX_PATH]; /* absolute, or its DLLs are not found */
		GetFullPathNameA("..\\..", MAX_PATH, dir, nullptr);
		const std::string obs = dir;
		CHECK(obs_open_module(&m, (obs + "/core/obs-ffmpeg/obs-ffmpeg.dll").c_str(),
				      (obs + "/data/obs-plugins/obs-ffmpeg").c_str()) == MODULE_SUCCESS);
		CHECK(m && obs_init_module(m));
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "url", path);
		obs_data_set_string(d, "format_name", "matroska");
		obs_data_set_string(d, "video_encoder", "mpeg4");
		obs_data_set_int(d, "video_encoder_id", 12); /* AV_CODEC_ID_MPEG4 */
		obs_data_set_int(d, "video_bitrate", 1000);
		obs_data_set_string(d, "video_settings", "threads=1"); /* with more it can hang */
		obs_data_set_string(d, "audio_encoder", "flac");
		obs_data_set_int(d, "audio_encoder_id", 0x1500c); /* AV_CODEC_ID_FLAC */
		obs_data_set_int(d, "audio_bitrate", 320);
		obs_data_set_int(d, "gop_size", 250);
		out = obs_output_create("ffmpeg_output", "rec", d, nullptr);
		obs_data_release(d);
		obs_output_set_mixers(out, 1);
		obs_output_set_media(out, obs_get_video(), obs_get_audio());
		CHECK(obs_output_start(out));
		Wait(500);
	}
	~Recording()
	{
		if (!out)
			return;
		obs_output_stop(out);
		Wait(1000);
		obs_output_release(out);
	}
};

/* starts on air: no hole in the sound (file: a 440 Hz tone, peak 0.088) */
static void TestStarts(const char *file, int count)
{
	obs_source_t *s = Tone(file, 0.5, 0, false);
	int bad = 0, clicks = 0, late = 0;
	double lo = 1e9, hi = 0;
	{
		Recording rec;
		Mix x;
		for (int i = 0; i < count; i++) {
			const uint64_t a = os_gettime_ns();
			obs_set_output_source(0, s);
			Wait(1750 + i % 7);
			const uint64_t b = os_gettime_ns();
			const double at = Seconds(s);
			const int state = obs_source_media_get_state(s);
			obs_set_output_source(0, nullptr);
			Wait(150);
			const Span r = Listen(x, a, b - 30000000);
			if (r.start < 0 && state != OBS_MEDIA_STATE_PLAYING) {
				late++; /* very busy computer: the file is still being opened */
				continue;
			}
			lo = std::min(lo, r.start);
			hi = std::max(hi, r.start);
			bad += r.holes > 0 || r.start < 0;
			clicks += r.clicks;
			if (r.holes || r.start < 0 || r.clicks > 0)
				printf("start %d: from %.1f ms, state %d at %.2f s, mixed up to %.0f of %.0f ms:%s\n", i,
				       r.start, state, at, x.data.size() / 48.0 - (double)(a - x.from) / 1e6,
				       (b - a) / 1e6, r.where.c_str());
		}
	}
	printf("STARTS %s: %d of %d with holes, %d clicks, %d not opened in time, sound after %.0f-%.0f ms\n", file, bad, count,
	       clicks, late, lo, hi);
	CHECK(bad == 0 && late <= count / 10);
	obs_source_release(s);
	Wait(50);
}

/* pause, resume, seek, loop, volume, fade out: no steps, no late sound */
static void TestControls(const char *file, int rounds)
{
	for (int k = 0; k < rounds; k++) {
		obs_source_t *s = Tone(file, 1, 3, true); /* whole periods: the loop joins up */
		{
			Mix x;
			const auto say = [&](const char *what, const Span &r) {
				printf("CONTROL %-7s %6.1f - %6.1f ms, %d holes, %d clicks%s\n", what, r.start, r.end,
				       r.holes, r.clicks, r.where.c_str());
			};
			uint64_t a = os_gettime_ns();
			obs_set_output_source(0, s);
			Wait(4700 + 3 * k);
			uint64_t b = os_gettime_ns();
			Wait(60);
			Span r = Listen(x, a, b - 30000000);
			say("loop", r);
			CHECK(r.holes == 0 && r.clicks == 0 && r.start > 0);

			a = os_gettime_ns();
			obs_source_media_play_pause(s, true);
			Wait(400);
			r = Listen(x, a, os_gettime_ns());
			say("pause", r);
			CHECK(r.clicks == 0 && r.holes == 0 && r.end < 40);

			a = os_gettime_ns();
			obs_source_media_play_pause(s, false);
			Wait(400);
			r = Listen(x, a, os_gettime_ns());
			say("resume", r);
			CHECK(r.clicks == 0 && r.holes == 0 && r.start > 0 && r.start < 130);

			a = os_gettime_ns();
			obs_source_media_set_time(s, 1000);
			Wait(500);
			r = Listen(x, a, os_gettime_ns());
			say("seek", r);
			CHECK(r.clicks == 0 && r.holes == 1);

			obs_data_t *d = obs_source_get_settings(s);
			a = os_gettime_ns();
			obs_data_set_double(d, "volume", -12);
			obs_source_update(s, d);
			Wait(150);
			obs_data_set_double(d, "volume", 0);
			obs_source_update(s, d);
			obs_data_release(d);
			Wait(250);
			r = Listen(x, a, os_gettime_ns());
			say("volume", r);
			CHECK(r.clicks == 0 && r.holes == 0);

			a = os_gettime_ns();
			obs_source_media_next(s); /* fade out and stop: 1 s */
			Wait(1300);
			r = Listen(x, a, os_gettime_ns());
			say("fade", r);
			CHECK(r.clicks == 0 && r.holes == 0);
			CHECK_NEAR(r.end, 1000, 25);
			{
				/* level half way */
				std::lock_guard<std::mutex> l(x.m);
				const size_t i = x.Index(a + 500000000);
				float peak = 0;
				for (size_t j = i - 60; j < i + 60 && j < x.data.size(); j++)
					peak = std::max(peak, std::fabs(x.data[j]));
				printf("CONTROL level in the middle of the fade: %.4f\n", peak);
				CHECK_NEAR(peak, 0.0442, 0.003);
			}

			obs_source_media_restart(s);
			Wait(700);
			a = os_gettime_ns();
			obs_source_media_stop(s);
			Wait(300);
			r = Listen(x, a, os_gettime_ns());
			say("stop", r);
			CHECK(r.clicks == 0 && r.holes == 0 && r.end < 40);
			obs_set_output_source(0, nullptr);
		}
		obs_source_release(s);
		Wait(50);
	}
}

/* file with a white flash and a beep at each second, 0.1 s long */
static void TestSync(const char *file, int starts)
{
	obs_source_t *s = Tone(file, 0.5, 0, false);
	std::vector<double> off;
	for (int k = 0; k < starts; k++) {
		Mix x(true);
		obs_set_output_source(0, s);
		Wait(5900 + 5 * k);
		obs_set_output_source(0, nullptr);
		Wait(100);
		std::lock_guard<std::mutex> l(x.m);
		for (size_t i = 1; i < x.luma.size(); i++) {
			if (x.luma[i - 1].second > 100 || x.luma[i].second < 100)
				continue;
			const uint64_t t = x.luma[i].first;
			const size_t c = x.Index(t);
			for (size_t j = c > 9600 ? c - 9600 : 0; j < c + 9600 && j < x.data.size(); j++) {
				if (std::fabs(x.data[j]) > 0.01f) {
					off.push_back(((double)j - (double)c) / 48.0);
					break;
				}
			}
		}
	}
	double sum = 0, lo = 1e9, hi = -1e9;
	for (double o : off) {
		sum += o;
		lo = std::min(lo, o);
		hi = std::max(hi, o);
	}
	printf("SYNC %s: beep %+.1f ms after the flash (%.1f to %.1f, %zu flashes)\n", file, sum / off.size(), lo, hi,
	       off.size());
	CHECK(off.size() >= (size_t)starts * 4);
	CHECK_NEAR(sum / off.size(), 0, 20);
	obs_source_release(s);
	Wait(50);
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
	} else if (strcmp(argv[3], "--starts") == 0 && argc > 5) {
		TestStarts(argv[5], atoi(argv[4]));
	} else if (strcmp(argv[3], "--controls") == 0 && argc > 5) {
		TestControls(argv[5], atoi(argv[4]));
	} else if (strcmp(argv[3], "--sync") == 0 && argc > 5) {
		TestSync(argv[5], atoi(argv[4]));
	} else if (strcmp(argv[3], "--crop") == 0) {
		for (int i = 4; i < argc; i++)
			TestCrop(argv[i]);
	} else if (strcmp(argv[3], "--moving") == 0) {
		for (int i = 4; i < argc; i++)
			TestCropMoving(argv[i]);
	} else if (strcmp(argv[3], "--colours") == 0) {
		for (int i = 4; i < argc; i++)
			TestCropColours(argv[i]);
	} else if (strcmp(argv[3], "--background") == 0 && argc > 4) {
		RegisterCard();
		if (argc == 5) {
			TestBackground(argv[4]);
			TestBackgroundFadeTo(argv[4]);
			TestSlowFile(argv[4]);
		}
		for (int i = 5; i < argc; i++)
			TestShape(argv[i]);
	} else {
		TestPlayback(argv[3]);
		TestVolume(argv[3]);
		TestFit(argv[3]);
		if (argc > 4)
			TestSound(argv[3], argv[4]);
	}

	obs_shutdown();
	printf("leaks: %ld\n", bnum_allocs());
	/* a scene put out leaves 3 in libobs 33.1, with no clip at all too */
	CHECK(bnum_allocs() <= (strcmp(argv[3], "--background") == 0 ? 3 : 0));
	printf("smoke: %d failures\n", fails);
	return fails;
}
