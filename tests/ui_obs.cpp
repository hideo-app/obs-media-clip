// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Test plugin: opens the properties of a clip source in the real OBS, uses the
// embedded editor with the mouse and checks the settings. See CMakeLists.txt.

#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QImage>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPushButton>
#include <QTimer>

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <string>

#include <windows.h>

static QString g_out;

/* obs64.exe has no console */
static void Log(const char *format, ...)
{
	FILE *f = fopen((g_out + "/ui.log").toUtf8().constData(), "a");
	if (!f)
		return;
	va_list a;
	va_start(a, format);
	vfprintf(f, format, a);
	va_end(a);
	fclose(f);
}
#define printf Log
#include "check.hpp"

OBS_DECLARE_MODULE()

static void Wait(int ms)
{
	QEventLoop loop;
	QTimer::singleShot(ms, &loop, &QEventLoop::quit);
	loop.exec();
}

static QDialog *Window()
{
	for (QWidget *w : QApplication::topLevelWidgets())
		if (w->isVisible() && strcmp(w->metaObject()->className(), "OBSBasicProperties") == 0)
			return (QDialog *)w;
	return nullptr;
}

static void Shot(QWidget *w, const char *name)
{
	/* the window alone, never what other programs show over it */
	const HWND h = (HWND)w->winId();
	RECT r;
	GetWindowRect(h, &r);
	const int cx = r.right - r.left, cy = r.bottom - r.top;
	QImage image(cx, cy, QImage::Format_RGB32);
	image.fill(Qt::black);
	const HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
	const HBITMAP bitmap = CreateCompatibleBitmap(screen, cx, cy);
	const HGDIOBJ old = SelectObject(dc, bitmap);
	PrintWindow(h, dc, 2 /* PW_RENDERFULLCONTENT */);
	SelectObject(dc, old);
	BITMAPINFO info = {};
	info.bmiHeader = {sizeof(BITMAPINFOHEADER), cx, -cy, 1, 32, BI_RGB};
	GetDIBits(dc, bitmap, 0, cy, image.bits(), &info, DIB_RGB_COLORS);
	DeleteObject(bitmap);
	DeleteDC(dc);
	ReleaseDC(nullptr, screen);
	image.save(g_out + "/" + name);
}

static void Mouse(QWidget *w, QEvent::Type type, QPointF at)
{
	const bool move = type == QEvent::MouseMove;
	QMouseEvent e(type, at, w->mapToGlobal(at), move ? Qt::NoButton : Qt::LeftButton,
		      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, Qt::NoModifier);
	QApplication::sendEvent(w, &e);
}

static void Drag(QWidget *w, double from, double to, double y)
{
	Mouse(w, QEvent::MouseButtonPress, {from, y});
	Mouse(w, QEvent::MouseMove, {(from + to) / 2, y});
	Mouse(w, QEvent::MouseMove, {to, y});
	Mouse(w, QEvent::MouseButtonRelease, {to, y});
}

/* the parts of the editor fit in the window, none over another */
static bool Overlaps(QWidget *panel)
{
	const auto parts = panel->findChildren<QWidget *>(Qt::FindDirectChildrenOnly);
	for (QWidget *a : parts)
		for (QWidget *b : parts)
			if (a != b && a->isVisible() && b->isVisible() && a->geometry().intersects(b->geometry()))
				return true;
	return panel->height() > panel->parentWidget()->height();
}

static double Get(obs_source_t *s, const char *key)
{
	obs_data_t *d = obs_source_get_settings(s);
	const double v = obs_data_get_double(d, key);
	obs_data_release(d);
	return v;
}

static bool HasEditButton(QWidget *w)
{
	for (QPushButton *b : w->findChildren<QPushButton *>())
		if (b->isVisible() && b->text().startsWith(QString::fromUtf8("Edit clip")))
			return true;
	return false;
}

static void Press(QWidget *w, QDialogButtonBox::StandardButton b)
{
	auto *box = w->findChild<QDialogButtonBox *>("buttonBox");
	CHECK(box != nullptr);
	if (box)
		box->button(b)->click();
}

static void Test()
{
	obs_frontend_set_preview_program_mode(false); /* OBS remembers it */
	Wait(300);
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", getenv("MC_UI_CLIP"));
	obs_data_set_double(d, "start", 4.0);
	obs_data_set_double(d, "end", 15.0);
	obs_data_set_double(d, "fade_in", 2.0);
	obs_source_t *s = obs_source_create("media_clip_source", "clip", d, nullptr);
	obs_data_release(d);
	CHECK(s != nullptr);
	obs_source_t *scene = obs_frontend_get_current_scene();
	obs_scene_add(obs_scene_from_source(scene), s);
	obs_source_release(scene);
	Wait(500);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING); /* on air */

	obs_frontend_open_source_properties(s);
	Wait(1500);
	QDialog *w = Window();
	CHECK(w != nullptr);
	QWidget *panel = w ? w->findChild<QWidget *>("mediaClipEditor") : nullptr;
	CHECK(panel != nullptr);
	if (!panel) {
		if (w)
			Shot(w, "ui1.png");
		obs_source_release(s);
		return;
	}
	CHECK(!HasEditButton(w));
	CHECK(!w->findChild<QWidget *>("preview")->isVisible());
	printf("window %dx%d, panel %dx%d\n", w->width(), w->height(), panel->width(), panel->height());

	const auto spins = panel->findChildren<QDoubleSpinBox *>();
	CHECK(spins.size() == 7);
	CHECK_NEAR(spins[0]->value(), 4, 0);
	CHECK_NEAR(spins[1]->value(), 15, 0);
	CHECK_NEAR(spins[2]->value(), 2, 0);
	QWidget *line = nullptr;
	for (QWidget *c : panel->findChildren<QWidget *>())
		if (c->sizeHint() == QSize(700, 116))
			line = c;
	CHECK(line != nullptr);
	const double width = line->width() - 28;
	auto x = [width](double t) { return 14 + t / 20.0 * width; };

	/* start 4 -> 6 s, fade out 0 -> 3 s, end typed; the clip on air goes on */
	Drag(line, x(4), x(6), 80);
	Drag(line, x(15), x(12), 33);
	spins[1]->setValue(16.5);
	Drag(line, x(9), x(9), 80); /* playhead */
	CHECK_NEAR(Get(s, "start"), 6, 0.05);
	CHECK_NEAR(Get(s, "end"), 16.5, 0.001);
	CHECK_NEAR(Get(s, "fade_in"), 2, 0.001);
	CHECK_NEAR(Get(s, "fade_out"), 3, 0.05);
	/* own fades for the sound: they begin as a copy, then move alone */
	QCheckBox *separate = nullptr;
	for (QCheckBox *c : panel->findChildren<QCheckBox *>())
		if (c->text().startsWith("Separate"))
			separate = c;
	CHECK(separate && separate->isEnabled() && !spins[4]->isVisible());
	separate->click();
	Wait(50);
	CHECK(spins[4]->isVisible());
	CHECK_NEAR(Get(s, "audio_fade_in"), 2, 0.001);
	CHECK_NEAR(Get(s, "audio_fade_out"), 3, 0.05);
	Drag(line, x(8), x(10), line->height() - 14);
	CHECK_NEAR(Get(s, "audio_fade_in"), 4, 0.1);
	CHECK_NEAR(Get(s, "fade_in"), 2, 0.001);
	spins[5]->setValue(1.5);
	CHECK_NEAR(Get(s, "audio_fade_out"), 1.5, 0.001);
	CHECK_NEAR(Get(s, "fade_out"), 3, 0.05);
	/* volume, by hand and measured; one more change stops the measure */
	QPushButton *normalize = nullptr;
	for (QPushButton *b : panel->findChildren<QPushButton *>())
		if (b->text() == "Normalize")
			normalize = b;
	CHECK(normalize && normalize->isEnabled() && spins[6]->isEnabled());
	spins[6]->setValue(-20);
	CHECK_NEAR(Get(s, "volume"), -20, 0.001);
	auto measure = [&]() {
		normalize->click();
		for (int i = 0; i < 100 && normalize->text() != "Normalize"; i++)
			Wait(50);
		CHECK(normalize->text() == "Normalize");
		CHECK_NEAR(Get(s, "volume"), spins[6]->value(), 0.001);
		for (QLabel *l : panel->findChildren<QLabel *>())
			if (l->text().contains("LUFS"))
				printf("%s, volume %.1f dB\n", l->text().toUtf8().constData(), spins[6]->value());
	};
	measure();
	const double volume = Get(s, "volume");
	CHECK(volume != -20 && volume > -60);
	measure(); /* the volume in use does not count */
	CHECK_NEAR(Get(s, "volume"), volume, 0.001);
	auto measured = [panel]() {
		for (QLabel *l : panel->findChildren<QLabel *>())
			if (l->text().contains("LUFS"))
				return true;
		return false;
	};
	CHECK(measured());
	const int64_t t0 = obs_source_media_get_time(s);
	Wait(700);
	CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	CHECK_NEAR(obs_source_media_get_time(s) - t0, 700, 120);
	Shot(w, "ui1.png");
	CHECK(!Overlaps(panel));

	/* another property rebuilds the form: the editor stays, no button */
	d = obs_data_create();
	obs_data_set_string(d, "fade_to", "color");
	obs_source_update(s, d);
	obs_data_release(d);
	obs_source_update_properties(s);
	Wait(400);
	CHECK(w->findChildren<QWidget *>("mediaClipEditor").size() == 1);
	CHECK(!HasEditButton(w));
	CHECK_NEAR(spins[0]->value(), 6, 0.05);

	/* the background is asked only if the picture can leave some canvas free */
	auto shows = [w](const char *text) {
		for (QLabel *l : w->findChildren<QLabel *>())
			if (l->isVisible() && l->text().startsWith(text))
				return true;
		return false;
	};
	CHECK(shows("Picture size") && !shows("Background"));
	d = obs_data_create();
	obs_data_set_string(d, "fit", "height");
	obs_source_update(s, d);
	obs_data_release(d);
	obs_source_update_properties(s);
	Wait(400);
	CHECK(shows("Background") && !shows("Background fade"));
	d = obs_data_create();
	obs_data_set_string(d, "background", "black");
	obs_source_update(s, d);
	obs_data_release(d);
	obs_source_update_properties(s);
	Wait(300);
	CHECK(shows("Background fade"));
	obs_video_info canvas = {};
	obs_get_video_info(&canvas);
	CHECK(obs_source_get_width(s) == canvas.base_width && obs_source_get_height(s) == canvas.base_height);

	/* sound from another file: a tick shows its field; missing, then found */
	auto label = [w](const char *text) {
		for (QLabel *l : w->findChildren<QLabel *>())
			if (l->isVisible() && l->text().startsWith(text))
				return true;
		return false;
	};
	CHECK(!label("Audio file"));
	QCheckBox *replace = nullptr;
	for (QCheckBox *c : w->findChildren<QCheckBox *>())
		if (c->text().startsWith("Replace the audio"))
			replace = c;
	CHECK(replace != nullptr);
	if (replace)
		replace->click();
	Wait(300);
	CHECK(label("Audio file"));
	for (const char *file : {"C:/does-not-exist.wav", (const char *)getenv("MC_UI_SOUND")}) {
		d = obs_data_create();
		obs_data_set_string(d, "audio_file", file);
		obs_source_update(s, d);
		obs_data_release(d);
		obs_source_update_properties(s);
		Wait(700);
		CHECK(label("Cannot open the audio") == (strstr(file, "not-exist") != nullptr));
		CHECK(!Overlaps(panel));
		CHECK_NEAR(spins[0]->value(), 6, 0.05);
		CHECK(obs_source_media_get_state(s) == OBS_MEDIA_STATE_PLAYING);
	}
	CHECK(!measured());
	CHECK_NEAR(Get(s, "volume"), volume, 0.001);
	Shot(w, "ui4.png");

	/* another file: the points and the sound are reset, the fades stay */
	d = obs_data_create();
	obs_data_set_string(d, "file", getenv("MC_UI_CLIP2"));
	obs_source_update(s, d);
	obs_data_release(d);
	Wait(1000);
	CHECK_NEAR(spins[0]->value(), 0, 0);
	CHECK_NEAR(spins[1]->value(), 6, 0.1);
	CHECK_NEAR(Get(s, "start"), 0, 0);
	CHECK_NEAR(Get(s, "end"), 0, 0);
	CHECK_NEAR(Get(s, "volume"), 0, 0);
	d = obs_source_get_settings(s);
	CHECK(!obs_data_get_bool(d, "audio_replace"));
	obs_data_release(d);
	CHECK(!label("Audio file"));
	Shot(w, "ui2.png");

	/* Cancel puts everything back, without asking to save. (MC_UI_CLIP2 must
	 * not be longer than MC_UI_CLIP: libobs moves a setting that grows to
	 * the end, and OBS then asks for any source.) */
	QTimer::singleShot(400, qApp, [s]() {
		if (QWidget *box = QApplication::activeModalWidget()) {
			obs_data_t *now = obs_source_get_settings(s);
			printf("unexpected question, settings: %s\n", obs_data_get_json(now));
			obs_data_release(now);
			CHECK(!"question on Cancel");
			box->close();
		}
	});
	Press(w, QDialogButtonBox::Cancel);
	Wait(500);
	CHECK(Window() == nullptr);
	CHECK_NEAR(Get(s, "start"), 4, 0);
	CHECK_NEAR(Get(s, "end"), 15, 0);
	CHECK_NEAR(Get(s, "fade_out"), 0, 0);
	CHECK_NEAR(Get(s, "volume"), 0, 0);
	CHECK_NEAR(Get(s, "audio_fade_in"), 0, 0);

	/* opened again, OK right after a change */
	obs_frontend_open_source_properties(s);
	Wait(1000);
	w = Window();
	panel = w ? w->findChild<QWidget *>("mediaClipEditor") : nullptr;
	CHECK(panel != nullptr);
	if (panel) {
		panel->findChildren<QDoubleSpinBox *>()[0]->setValue(5);
		Press(w, QDialogButtonBox::Ok);
	}
	Wait(500);
	CHECK(Window() == nullptr);
	CHECK_NEAR(Get(s, "start"), 5, 0);
	obs_source_media_restart(s);
	Wait(300);
	CHECK(obs_source_media_get_duration(s) == 10000);

	/* no file yet */
	obs_source_t *empty = obs_source_create("media_clip_source", "empty", nullptr, nullptr);
	obs_frontend_open_source_properties(empty);
	Wait(800);
	w = Window();
	CHECK(w && w->findChild<QWidget *>("mediaClipEditor"));
	if (w) {
		Shot(w, "ui3.png");
		w->close();
	}
	Wait(300);
	obs_source_release(empty);
	obs_source_release(s);
}

/* Scenes switched before the transition ends, clips shown and hidden: in the
 * end only the clip on air may play. */
static void TestScenes(bool studio)
{
	obs_frontend_set_preview_program_mode(studio);
	obs_frontend_set_transition_duration(600);
	obs_frontend_source_list transitions = {};
	obs_frontend_get_transitions(&transitions);
	for (size_t i = 0; i < transitions.sources.num; i++)
		if (strcmp(obs_source_get_id(transitions.sources.array[i]), "fade_transition") == 0)
			obs_frontend_set_current_transition(transitions.sources.array[i]);
	obs_frontend_source_list_free(&transitions);

	const int N = 3;
	obs_source_t *clips[N], *scenes[N];
	obs_sceneitem_t *items[N];
	for (int i = 0; i < N; i++) {
		const std::string name = std::string(studio ? "studio " : "scene ") + std::to_string(i);
		obs_scene_t *scene = obs_scene_create(name.c_str());
		obs_data_t *d = obs_data_create();
		obs_data_set_string(d, "file", getenv("MC_UI_CLIP"));
		obs_data_set_double(d, "fade_in", 0.5);
		clips[i] = obs_source_create("media_clip_source", ("clip of " + name).c_str(), d, nullptr);
		obs_data_release(d);
		items[i] = obs_scene_add(scene, clips[i]);
		for (bool show : {true, false}) {
			obs_source_t *t = obs_source_create_private("fade_transition", "item", nullptr);
			obs_sceneitem_set_transition(items[i], show, t);
			obs_sceneitem_set_transition_duration(items[i], show, 300);
			obs_source_release(t);
		}
		scenes[i] = obs_scene_get_source(scene);
	}
	unsigned seed = 1;
	auto random = [&seed](int n) {
		seed = seed * 1103515245 + 12345;
		return (int)(seed >> 16) % n;
	};
	int now = 0, mistakes = 0, onAir = 0;
	for (int round = 0; round < 10; round++) {
		std::string log;
		for (int k = 0; k < 4; k++) {
			const int what = random(4);
			if (what == 0) {
				const int i = random(N);
				obs_sceneitem_set_visible(items[i], !obs_sceneitem_visible(items[i]));
				log += " item" + std::to_string(i);
			} else {
				now = random(N);
				if (studio) {
					obs_frontend_set_current_preview_scene(scenes[now]);
					obs_frontend_preview_program_trigger_transition();
				} else {
					obs_frontend_set_current_scene(scenes[now]);
				}
				log += " scene" + std::to_string(now);
			}
			const int ms = random(500);
			log += "+" + std::to_string(ms);
			Wait(ms);
		}
		Wait(1100);
		/* the scene that is really put out: a copy, in studio mode */
		obs_source_t *transition = obs_get_output_source(0);
		obs_source_t *program = obs_transition_get_active_source(transition);
		obs_source_release(transition);
		for (int i = 0; i < N; i++) {
			obs_sceneitem_t *item =
				obs_scene_find_source(obs_scene_from_source(program), obs_source_get_name(clips[i]));
			const bool on = item && obs_sceneitem_visible(item);
			onAir += on;
			const bool active = obs_source_active(clips[i]);
			const bool playing = obs_source_media_get_state(clips[i]) == OBS_MEDIA_STATE_PLAYING;
			if (on != active) /* by OBS, with any source: not our fault */
				mistakes++;
			if (on != playing) {
				printf("%s round %d, clip %d: on air %d, active %d, playing %d after%s\n",
				       studio ? "studio" : "plain", round, i, on, active, playing, log.c_str());
				fails++;
			}
		}
		obs_source_release(program);
	}
	printf("%s: %d clips on air in 10 rounds, OBS was wrong %d times about what is active\n",
	       studio ? "studio" : "plain", onAir, mistakes);
	CHECK(onAir >= 4);
	for (int i = 0; i < N; i++) {
		obs_source_release(scenes[i]);
		obs_source_release(clips[i]);
	}
}

/* ---- background with its own fade ---- */

struct Pixel {
	int r = -1, g = -1, b = -1;
};

/* what OBS puts out, at a point given in parts of the canvas */
static Pixel Program(double x, double y)
{
	Pixel p;
	obs_video_info vi = {};
	obs_get_video_info(&vi);
	const uint32_t cx = vi.base_width, cy = vi.base_height;
	obs_source_t *out = obs_get_output_source(0);
	obs_enter_graphics();
	gs_texrender_t *tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	gs_stagesurf_t *st = gs_stagesurface_create(cx, cy, GS_RGBA);
	if (gs_texrender_begin_with_color_space(tr, cx, cy, GS_CS_SRGB)) {
		vec4 zero;
		vec4_zero(&zero);
		gs_clear(GS_CLEAR_COLOR, &zero, 0, 0);
		gs_ortho(0, (float)cx, 0, (float)cy, -100, 100);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_ZERO);
		obs_source_video_render(out);
		gs_blend_state_pop();
		gs_texrender_end(tr);
		gs_stage_texture(st, gs_texrender_get_texture(tr));
		uint8_t *data;
		uint32_t line;
		if (gs_stagesurface_map(st, &data, &line)) {
			const uint8_t *c = data + line * (uint32_t)(y * cy) + 4 * (uint32_t)(x * cx);
			p.r = c[0];
			p.g = c[1];
			p.b = c[2];
			gs_stagesurface_unmap(st);
		}
	}
	gs_stagesurface_destroy(st);
	gs_texrender_destroy(tr);
	obs_leave_graphics();
	obs_source_release(out);
	return p;
}

static void TestBackground()
{
	obs_frontend_set_preview_program_mode(false);
	obs_frontend_set_transition_duration(1450);
	obs_source_t *scenes[4];
	for (int i = 0; i < 4; i++) {
		scenes[i] = obs_scene_get_source(obs_scene_create((std::string("background ") + "ABCD"[i]).c_str()));
		obs_data_t *d = obs_data_create();
		obs_data_set_int(d, "color", i == 3 ? 0xFF00FF00 : 0xFF400000);
		obs_data_set_int(d, "width", 4096);
		obs_data_set_int(d, "height", 4096);
		obs_source_t *card = obs_source_create("color_source", ("card " + std::to_string(i)).c_str(), d, nullptr);
		CHECK(card != nullptr);
		obs_scene_add(obs_scene_from_source(scenes[i]), card);
		obs_source_release(card);
		obs_data_release(d);
	}
	obs_data_t *d = obs_data_create();
	obs_data_set_string(d, "file", getenv("MC_UI_WHITE")); /* 4:3 */
	obs_data_set_double(d, "start", 1.0);
	obs_data_set_double(d, "fade_in", 0.3);
	obs_data_set_string(d, "fit", "height");
	obs_data_set_string(d, "background", "black");
	obs_data_set_double(d, "background_fade", 0.6);
	obs_source_t *clip = obs_source_create("media_clip_source", "background clip", d, nullptr);
	obs_data_release(d);
	obs_sceneitem_t *item = obs_scene_add(obs_scene_from_source(scenes[3]), clip);
	obs_sceneitem_set_visible(item, false);

	auto side = [](int g) {
		const Pixel p = Program(0.03, 0.5);
		const bool ok = p.r <= 3 && p.b <= 3 && std::abs(p.g - g) <= 3;
		if (!ok)
			printf("side: %d %d %d instead of green %d\n", p.r, p.g, p.b, g);
		return ok;
	};
	auto on = [&]() {
		const Pixel p = Program(0.5, 0.5);
		if (p.r < 250 || p.g < 250)
			printf("middle: %d %d %d instead of white\n", p.r, p.g, p.b);
		return p.r >= 250 && p.g >= 250;
	};

	/* scenes changed while they are still changing, then the clip */
	const int gaps[][4] = {{300, 300, 300, 400}, {500, 400, 300, 0}, {350, 500, 450, 1000}, {300, 300, 500, 1600}};
	for (const auto &gap : gaps) {
		obs_sceneitem_set_visible(item, false);
		for (int i = 0; i < 4; i++) {
			obs_frontend_set_current_scene(scenes[i]);
			Wait(gap[i]);
		}
		obs_sceneitem_set_visible(item, true);
		QElapsedTimer t;
		t.start();
		Wait(200);
		CHECK(obs_source_media_get_state(clip) == OBS_MEDIA_STATE_PLAYING);
		CHECK_NEAR(obs_source_media_get_time(clip), t.elapsed() - 110, 80);
		if (gap[3] >= 1600) { /* the scene is still: half way in */
			Wait(100);
			const Pixel p = Program(0.03, 0.5);
			printf("half way in: %d %d %d\n", p.r, p.g, p.b);
			CHECK(p.g > 150 && p.g < 215 && p.r <= 3);
		}
		Wait(1700);
		CHECK(side(0) && on());
		CHECK_NEAR(obs_source_media_get_time(clip), t.elapsed() - 110, 80);
	}

	/* hidden at once, shown again: from zero */
	obs_sceneitem_set_visible(item, false);
	Wait(100);
	CHECK(side(255));
	for (int i = 0; i < 8; i++) {
		obs_sceneitem_set_visible(item, i % 2 == 0);
		Wait(20 + i * 10);
	}
	obs_sceneitem_set_visible(item, true);
	Wait(60);
	CHECK(Program(0.03, 0.5).g > 225);
	Wait(840);
	CHECK(side(0) && on());

	/* a hide transition: the clip goes on as it is until it is over */
	obs_source_t *hide = obs_source_create_private("fade_transition", "hide", nullptr);
	obs_sceneitem_set_transition(item, false, hide);
	obs_sceneitem_set_transition_duration(item, false, 700);
	obs_source_release(hide);
	const int64_t before = obs_source_media_get_time(clip);
	obs_sceneitem_set_visible(item, false);
	int last = 0;
	for (int i = 0; i < 5; i++) {
		Wait(100);
		const Pixel p = Program(0.03, 0.5);
		CHECK(p.g >= last && p.r <= 3); /* uncovered bit by bit */
		last = p.g;
	}
	CHECK(last > 80 && last < 253);
	CHECK(obs_source_media_get_state(clip) == OBS_MEDIA_STATE_PLAYING);
	CHECK_NEAR(obs_source_media_get_time(clip) - before, 500, 120);
	Wait(500);
	CHECK(side(255));
	CHECK(obs_source_media_get_state(clip) == OBS_MEDIA_STATE_STOPPED);
	obs_sceneitem_set_visible(item, true);
	Wait(300);
	const Pixel p = Program(0.03, 0.5);
	CHECK(p.g > 150 && p.g < 215);

	/* scene left half way in, then back */
	obs_frontend_set_current_scene(scenes[0]);
	Wait(1800);
	CHECK(obs_source_media_get_state(clip) == OBS_MEDIA_STATE_STOPPED);
	obs_frontend_set_current_scene(scenes[3]);
	Wait(1800);
	CHECK(side(0) && on());

	obs_frontend_set_current_scene(scenes[0]);
	Wait(1600);
	obs_source_release(clip);
	for (obs_source_t *s : scenes)
		obs_source_release(s);
}

static void OnEvent(obs_frontend_event e, void *)
{
	if (e != OBS_FRONTEND_EVENT_FINISHED_LOADING)
		return;
	QTimer::singleShot(1000, qApp, []() {
		if (!getenv("MC_UI_SKIP")) /* to compare the leaks of OBS alone */
		{
			const char *only = getenv("MC_UI_ONLY");
			if (!only || strcmp(only, "editor") == 0)
				Test();
			if (!only || strcmp(only, "background") == 0)
				TestBackground();
			if (!only || strcmp(only, "scenes") == 0) {
				TestScenes(false);
				TestScenes(true);
			}
		}
		printf("ui: %d failures\n", fails);
		((QMainWindow *)obs_frontend_get_main_window())->close();
	});
}

bool obs_module_load(void)
{
	const char *out = getenv("MC_UI_OUT");
	if (!out)
		return false;
	g_out = QString::fromUtf8(out);
	if (getenv("MC_UI_RUNNING")) /* OBS can find the module twice */
		return false;
	_putenv("MC_UI_RUNNING=1");
	obs_frontend_add_event_callback(OnEvent, nullptr);
	return true;
}
