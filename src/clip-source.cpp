// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-source.hpp"
#include "clip-editor.hpp"
#include "loudness.hpp"

#include <graphics/matrix4.h>
#include <util/platform.h>

#include <algorithm>
#include <cmath>
#include <vector>

#define S_FILE "file"
#define S_REPLACE "audio_replace"
#define S_AUDIO_FILE "audio_file"
#define S_START "start"
#define S_END "end"
#define S_FADE_IN "fade_in"
#define S_FADE_OUT "fade_out"
#define S_AUDIO_FADES "audio_fades"
#define S_AUDIO_IN "audio_fade_in"
#define S_AUDIO_OUT "audio_fade_out"
#define S_VOLUME "volume"
#define S_FIT "fit"
#define S_BACKGROUND "background"
#define S_BACKGROUND_FADE "background_fade"
#define S_CROP_TOP "crop_top"
#define S_CROP_BOTTOM "crop_bottom"
#define S_CROP_LEFT "crop_left"
#define S_CROP_RIGHT "crop_right"
#define S_FADE_TO "fade_to"
#define S_COLOR "fade_color"
#define S_LOOP "loop"
#define S_RESTART "restart_on_activate"
#define S_CLEAR "clear_on_end"
#define S_HW "hw_decode"

#define CHILD_ID "media_clip_video"
#define T_(x) obs_module_text(x)
#define CLIP_LOG(level, format, ...) \
	blog(level, "[media-clip] '%s': " format, obs_source_get_name(source), ##__VA_ARGS__)

using namespace mc;

static gs_effect_t *g_effect = nullptr;

static int64_t ToUs(double seconds)
{
	return (int64_t)std::llround(std::max(0.0, seconds) * 1000.0) * 1000;
}

/* ---- pictures ------------------------------------------------------------ */

static video_format ToObsFormat(int f)
{
	switch (f) {
	case AV_PIX_FMT_YUV420P:
	case AV_PIX_FMT_YUVJ420P: return VIDEO_FORMAT_I420;
	case AV_PIX_FMT_YUV422P:
	case AV_PIX_FMT_YUVJ422P: return VIDEO_FORMAT_I422;
	case AV_PIX_FMT_YUV444P:
	case AV_PIX_FMT_YUVJ444P: return VIDEO_FORMAT_I444;
	case AV_PIX_FMT_YUV420P10LE: return VIDEO_FORMAT_I010;
	case AV_PIX_FMT_YUV422P10LE: return VIDEO_FORMAT_I210;
	case AV_PIX_FMT_YUV444P12LE: return VIDEO_FORMAT_I412;
	case AV_PIX_FMT_YUVA420P: return VIDEO_FORMAT_I40A;
	case AV_PIX_FMT_YUVA422P: return VIDEO_FORMAT_I42A;
	case AV_PIX_FMT_YUVA444P: return VIDEO_FORMAT_YUVA;
	case AV_PIX_FMT_YUVA444P12LE: return VIDEO_FORMAT_YA2L;
	case AV_PIX_FMT_YUYV422: return VIDEO_FORMAT_YUY2;
	case AV_PIX_FMT_UYVY422: return VIDEO_FORMAT_UYVY;
	case AV_PIX_FMT_NV12: return VIDEO_FORMAT_NV12;
	case AV_PIX_FMT_P010LE: return VIDEO_FORMAT_P010;
	case AV_PIX_FMT_BGRA: return VIDEO_FORMAT_BGRA;
	case AV_PIX_FMT_RGBA: return VIDEO_FORMAT_RGBA;
	case AV_PIX_FMT_BGR0: return VIDEO_FORMAT_BGRX;
	default: return VIDEO_FORMAT_NONE;
	}
}

static video_colorspace ToObsColorspace(const AVFrame *f)
{
	const bool hlg = f->color_trc == AVCOL_TRC_ARIB_STD_B67;
	const bool bt2020 = f->colorspace == AVCOL_SPC_BT2020_NCL || f->colorspace == AVCOL_SPC_BT2020_CL ||
			    f->color_primaries == AVCOL_PRI_BT2020;
	if (bt2020)
		return hlg ? VIDEO_CS_2100_HLG : VIDEO_CS_2100_PQ;
	switch (f->colorspace) {
	case AVCOL_SPC_BT709:
		return f->color_trc == AVCOL_TRC_IEC61966_2_1 ? VIDEO_CS_SRGB : VIDEO_CS_709;
	case AVCOL_SPC_FCC:
	case AVCOL_SPC_BT470BG:
	case AVCOL_SPC_SMPTE170M:
	case AVCOL_SPC_SMPTE240M:
		return VIDEO_CS_601;
	default:
		return VIDEO_CS_DEFAULT;
	}
}

void ClipSource::OutputVideo(const MediaItem &item, uint64_t ts, bool still)
{
	const AVFrame *f = item.frame.get();
	obs_source_frame out = {};
	out.format = ToObsFormat(f->format);
	if (out.format == VIDEO_FORMAT_NONE)
		return;
	for (int i = 0; i < MAX_AV_PLANES && i < AV_NUM_DATA_POINTERS; i++) {
		out.data[i] = f->data[i];
		out.linesize[i] = (uint32_t)std::abs(f->linesize[i]);
	}
	/* bottom-up picture */
	if (f->linesize[0] < 0 && !f->data[1]) {
		out.data[0] = f->data[0] + (int64_t)f->linesize[0] * (f->height - 1);
		out.flip = true;
	}
	out.width = f->width;
	out.height = f->height;
	out.timestamp = ts;
	out.max_luminance = maxLuminance;
	out.full_range = f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P ||
			 f->format == AV_PIX_FMT_YUVJ422P || f->format == AV_PIX_FMT_YUVJ444P;
	switch (f->color_trc) {
	case AVCOL_TRC_SMPTE2084: out.trc = VIDEO_TRC_PQ; break;
	case AVCOL_TRC_ARIB_STD_B67: out.trc = VIDEO_TRC_HLG; break;
	case AVCOL_TRC_IEC61966_2_1: out.trc = VIDEO_TRC_SRGB; break;
	default: out.trc = VIDEO_TRC_DEFAULT;
	}
	const video_range_type range = out.full_range ? VIDEO_RANGE_FULL : VIDEO_RANGE_PARTIAL;
	video_format_get_parameters_for_format(ToObsColorspace(f), range, out.format, out.color_matrix,
					       out.color_range_min, out.color_range_max);
	if (still) {
		/* Uploaded at once: a queued picture is lost if the source is not
		 * drawn in that very frame. Drop what is left from the playback. */
		if (queued)
			obs_source_output_video(child, nullptr);
		queued = false;
		obs_source_preload_video(child, &out);
		obs_source_show_preloaded_video(child);
	} else {
		queued = true;
		obs_source_output_video(child, &out);
	}
}

/* libobs appends a block to its queue when the timestamp is within 70 ms of the
 * end of the previous one, whatever the exact value. Otherwise it puts it in
 * its place and drops what follows. To replace sound already sent, or to start
 * at an exact time, a short block is therefore sent far ahead first: the next
 * one is then never "near", and drops it. That block also takes what is left
 * in the resampler and in the filters. */
void ClipSource::OutputAudio(const MediaItem &item, uint64_t ts, bool jump, size_t before)
{
	static const speaker_layout layouts[] = {SPEAKERS_UNKNOWN, SPEAKERS_MONO,    SPEAKERS_STEREO,
						 SPEAKERS_2POINT1, SPEAKERS_4POINT0, SPEAKERS_4POINT1,
						 SPEAKERS_5POINT1, SPEAKERS_UNKNOWN, SPEAKERS_7POINT1};
	const size_t ch = item.planes.size();
	if (!ch || ch >= std::size(layouts))
		return;
	obs_source_audio out = {};
	out.speakers = layouts[ch];
	out.format = AUDIO_FORMAT_FLOAT_PLANAR;
	out.samples_per_sec = item.sampleRate;
	if (jump) {
		const std::vector<float> silence(before ? 0 : 256);
		for (size_t i = 0; i < ch; i++)
			out.data[i] = (const uint8_t *)(before ? item.planes[i].data() : silence.data());
		out.frames = (uint32_t)(before ? before : silence.size());
		out.timestamp = std::max(ts, audioEnd) + 200000000;
		obs_source_output_audio(source, &out);
	}
	for (size_t i = 0; i < ch; i++)
		out.data[i] = (const uint8_t *)(item.planes[i].data() + before);
	out.frames = (uint32_t)(item.Samples() - before);
	out.timestamp = ts;
	obs_source_output_audio(source, &out);
	audioEnd = ts + out.frames * 1000000000ull / item.sampleRate;
}

/* ---- source -------------------------------------------------------------- */

static std::atomic<unsigned> g_nextId{1};

ClipSource::ClipSource(obs_data_t *settings, obs_source_t *src) : source(src), editorId(g_nextId++)
{
	editor = obs_data_get_bool(settings, MC_S_EDITOR);
	child = obs_source_create_private(CHILD_ID, "media clip video", nullptr);
	obs_source_add_active_child(source, child);
	/* the player already hands pictures over on time; the timing of the
	 * buffered mode falls behind after every pause */
	obs_source_set_async_unbuffered(child, true);

	ClipPlayer::Callbacks cb;
	cb.now = []() { return os_gettime_ns(); };
	cb.video = [this](const MediaItem &i, uint64_t ts, bool still) { OutputVideo(i, ts, still); };
	cb.audio = [this](const MediaItem &i, uint64_t ts, bool jump, size_t before) {
		OutputAudio(i, ts, jump, before);
	};
	cb.opened = [this](const MediaInfo &i) {
		const bool side = i.rotation == 90 || i.rotation == 270;
		width = side ? i.height : i.width;
		height = side ? i.width : i.height;
		maxLuminance = i.maxLuminance;
		CheckCrop();
		obs_source_set_async_rotation(child, i.rotation);
		CLIP_LOG(LOG_INFO, "opened: %dx%d, %.3f s, audio: %s", i.width, i.height, i.durationUs / 1e6,
			 i.hasAudio ? "yes" : "no");
		if (!i.soundError.empty())
			CLIP_LOG(LOG_WARNING, "cannot open the audio file, the original audio is used: %s",
				 i.soundError.c_str());
		if (i.durationUs <= 0) /* no timeline: show the plain fields */
			obs_source_update_properties(source);
	};
	cb.error = [this](const std::string &e) {
		width = height = 0;
		CLIP_LOG(LOG_WARNING, "cannot open the file: %s", e.c_str());
	};
	cb.started = [this]() { obs_source_media_started(source); };
	cb.stopped = [this]() { obs_source_output_video(child, nullptr); };
	cb.ended = [this]() {
		if (clearOnEnd)
			obs_source_output_video(child, nullptr);
		obs_source_media_ended(source);
	};
	player = std::make_unique<ClipPlayer>(cb);
	/* a scene collection can hold many clips: only those on screen (preview,
	 * program, projectors) are kept ready, see Show() */
	player->SetReady(editor);

	if (!editor) {
		hkPlay = obs_hotkey_pair_register_source(
			source, "MediaClip.Play", T_("Hotkey.Play"), "MediaClip.Pause", T_("Hotkey.Pause"),
			[](void *d, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed) {
				auto *s = (ClipSource *)d;
				if (!pressed || s->player->GetStatus().state == PlayState::Playing)
					return false;
				obs_source_media_play_pause(s->source, false);
				return true;
			},
			[](void *d, obs_hotkey_pair_id, obs_hotkey_t *, bool pressed) {
				auto *s = (ClipSource *)d;
				if (!pressed || s->player->GetStatus().state != PlayState::Playing)
					return false;
				obs_source_media_play_pause(s->source, true);
				return true;
			},
			this, this);
		hkRestart = obs_hotkey_register_source(
			source, "MediaClip.Restart", T_("Hotkey.Restart"),
			[](void *d, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (pressed)
					obs_source_media_restart(((ClipSource *)d)->source);
			},
			this);
		hkStop = obs_hotkey_register_source(
			source, "MediaClip.Stop", T_("Hotkey.Stop"),
			[](void *d, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (pressed)
					obs_source_media_stop(((ClipSource *)d)->source);
			},
			this);
		hkFade = obs_hotkey_register_source(
			source, "MediaClip.FadeOutStop", T_("Hotkey.FadeOutStop"),
			[](void *d, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
				if (pressed)
					((ClipSource *)d)->FadeOutAndStop();
			},
			this);
	}

	ReadCanvas();
	Update(settings);
	if (editor)
		player->Seek(ReadParams(settings).startUs);
	else if (!restartOnActivate)
		player->Restart();
}

ClipSource::~ClipSource()
{
	obs_hotkey_pair_unregister(hkPlay);
	obs_hotkey_unregister(hkRestart);
	obs_hotkey_unregister(hkStop);
	obs_hotkey_unregister(hkFade);
	player.reset(); /* joins the thread: no more callbacks */
	obs_source_remove_active_child(source, child);
	obs_source_release(child);
	obs_enter_graphics();
	gs_texrender_destroy(texrender);
	gs_texrender_destroy(cropTarget);
	obs_leave_graphics();
}

/* 0 = the background comes and goes with the picture */
static int64_t BackgroundFade(obs_data_t *s)
{
	const char *how = obs_data_get_string(s, S_FIT);
	if ((strcmp(how, "width") != 0 && strcmp(how, "height") != 0) ||
	    strcmp(obs_data_get_string(s, S_BACKGROUND), "black") != 0)
		return 0;
	return ToUs(obs_data_get_double(s, S_BACKGROUND_FADE));
}

ClipParams ClipSource::ReadParams(obs_data_t *s)
{
	ClipParams p;
	p.path = obs_data_get_string(s, S_FILE);
	if (obs_data_get_bool(s, S_REPLACE))
		p.soundPath = obs_data_get_string(s, S_AUDIO_FILE);
	p.hwDecode = obs_data_get_bool(s, S_HW);
	p.loop = obs_data_get_bool(s, S_LOOP);
	p.startUs = ToUs(obs_data_get_double(s, S_START));
	p.endUs = ToUs(obs_data_get_double(s, S_END));
	p.fadeInUs = ToUs(obs_data_get_double(s, S_FADE_IN));
	p.fadeOutUs = ToUs(obs_data_get_double(s, S_FADE_OUT));
	p.audioFades = obs_data_get_bool(s, S_AUDIO_FADES);
	p.audioInUs = ToUs(obs_data_get_double(s, S_AUDIO_IN));
	p.audioOutUs = ToUs(obs_data_get_double(s, S_AUDIO_OUT));
	p.volumeDb = std::clamp(obs_data_get_double(s, S_VOLUME), kMinVolumeDb, kMaxVolumeDb);
	if (obs_data_get_bool(s, S_CLEAR) && !obs_data_get_bool(s, MC_S_EDITOR))
		p.tailUs = BackgroundFade(s);
	return p;
}

void ClipSource::Update(obs_data_t *s)
{
	const ClipParams p = ReadParams(s);
	const char *to = obs_data_get_string(s, S_FADE_TO);
	toTransparent = strcmp(to, "transparent") == 0;
	fadeColor = strcmp(to, "color") == 0 ? (uint32_t)obs_data_get_int(s, S_COLOR) : 0xFF000000;
	const char *how = obs_data_get_string(s, S_FIT);
	fit = strcmp(how, "width") == 0 ? Fit::Width : strcmp(how, "height") == 0 ? Fit::Height : Fit::Original;
	auto pixels = [s](const char *key) { return (int)std::clamp<long long>(obs_data_get_int(s, key), 0, 1000000); };
	const Crop c{pixels(S_CROP_TOP), pixels(S_CROP_BOTTOM), pixels(S_CROP_LEFT), pixels(S_CROP_RIGHT)};
	const Crop old = crop.exchange(c);
	if (old.top != c.top || old.bottom != c.bottom || old.left != c.left || old.right != c.right)
		CheckCrop();
	blackBackground = strcmp(obs_data_get_string(s, S_BACKGROUND), "black") == 0;
	backgroundFadeUs = BackgroundFade(s);
	fadeInUs = p.fadeInUs;
	clearOnEnd = obs_data_get_bool(s, S_CLEAR);
	restartOnActivate = obs_data_get_bool(s, S_RESTART);
	fadeOutUs = std::max(p.fadeOutUs, p.SoundOut());

	const bool newFile = p.path != player->GetParams().path;
	player->SetParams(p);
	/* file chosen while the source is on air */
	if (newFile && !editor && onAir)
		player->Restart();
}

/* ---- on air or not ------------------------------------------------------- */

/* Clips found in what OBS puts out, looked up at most every 50 ms for all of
 * them together. Graphics thread only. */
static std::vector<obs_source_t *> g_output;
static uint64_t g_outputAt = 0;

static void AddClip(obs_source_t *, obs_source_t *s, void *)
{
	const char *id = obs_source_get_id(s);
	if (id && strcmp(id, MC_SOURCE_ID) == 0)
		g_output.push_back(s); /* only compared, never used */
}

static void FindOutput(uint64_t now)
{
	g_output.clear();
	g_outputAt = now;
	obs_enum_canvases(
		[](void *, obs_canvas_t *canvas) {
			if (!(obs_canvas_get_flags(canvas) & ACTIVATE))
				return true;
			for (uint32_t i = 0; i < MAX_CHANNELS; i++) {
				obs_source_t *s = obs_canvas_get_channel(canvas, i);
				if (!s)
					continue;
				AddClip(nullptr, s, nullptr);
				obs_source_enum_active_tree(s, AddClip, nullptr);
				obs_source_release(s);
			}
			return true;
		},
		nullptr);
}

static bool InOutput(obs_source_t *source)
{
	return std::find(g_output.begin(), g_output.end(), source) != g_output.end();
}

/* OBS loses count of the active sources when an item with a show or hide
 * transition changes while its scene is changing: a clip would play on unheard
 * after its scene is gone, or stop on air, or not start the next time. So the
 * activate / deactivate calls are checked against what is really put out. */
void ClipSource::CheckOnAir()
{
	const uint64_t now = os_gettime_ns();
	if (now - g_outputAt >= 50000000)
		FindOutput(now);
	if (checkedAt == g_outputAt)
		return;
	checkedAt = g_outputAt;
	if (InOutput(source)) {
		SetOnAir(true);
		seen = true;
		missing = 0;
	} else if (onAir && seen && ++missing >= 5) {
		/* never seen: kept active by a plugin with an output of its own */
		stale = true;
		SetOnAir(false);
	}
}

void ClipSource::SetOnAir(bool on)
{
	if (on)
		stale = false;
	if (on != onAir) {
		onAir = on;
		entering = true;
		softStop = false;
		if (backgroundFadeUs > 0)
			cover = 0.0f; /* even if drawn before the next tick */
		seen = false;
		missing = 0;
		if (restartOnActivate) {
			if (on)
				player->Restart();
			else
				player->Stop();
		}
	}
	UpdateReady();
}

void ClipSource::UpdateReady()
{
	player->SetReady(onAir || (shown && !stale));
}

void ClipSource::Activate()
{
	if (!editor)
		SetOnAir(true);
}

void ClipSource::Deactivate()
{
	if (editor)
		return;
	FindOutput(os_gettime_ns());
	if (!InOutput(source))
		SetOnAir(false);
}

void ClipSource::Show(bool on)
{
	if (editor) /* that one follows its window */
		return;
	shown = on;
	stale = false;
	UpdateReady();
}

void ClipSource::FadeOutAndStop()
{
	if (player->GetStatus().state != PlayState::Playing)
		softStop = true;
	const int64_t d = fadeOutUs;
	player->FadeOutAndStop(d > 0 ? d : 1000000);
}

/* ---- picture on the canvas ----------------------------------------------- */

void ClipSource::ReadCanvas()
{
	obs_video_info v;
	if (!obs_get_video_info(&v))
		return;
	canvasWidth = v.base_width;
	canvasHeight = v.base_height;
}

/* The source is as big as the canvas, whatever the size of the video. */
bool ClipSource::Framed() const
{
	return fit != Fit::Original && canvasWidth && canvasHeight;
}

void ClipSource::CheckCrop()
{
	const Crop c = crop;
	if (width && height && !CropFits(c, width, height))
		CLIP_LOG(LOG_WARNING, "the crop leaves nothing of the %dx%d video: not used", width.load(),
			 height.load());
}

Placement ClipSource::PlaceVideo(uint32_t w, uint32_t h) const
{
	return Place((int)w, (int)h, crop, Framed() ? fit.load() : Fit::Original, (int)canvasWidth, (int)canvasHeight);
}

uint32_t ClipSource::Width() const
{
	if (Framed() && (width || covering))
		return canvasWidth;
	const uint32_t w = obs_source_get_width(child), h = obs_source_get_height(child);
	return w && h ? PlaceVideo(w, h).width : PlaceVideo(width, height).width;
}

uint32_t ClipSource::Height() const
{
	if (Framed() && (height || covering))
		return canvasHeight;
	const uint32_t w = obs_source_get_width(child), h = obs_source_get_height(child);
	return w && h ? PlaceVideo(w, h).height : PlaceVideo(width, height).height;
}

gs_color_space ClipSource::ColorSpace(size_t count, const gs_color_space *preferred) const
{
	return obs_source_get_color_space(child, count, preferred);
}

void ClipSource::EnumActive(obs_source_enum_proc_t cb, void *param)
{
	cb(source, child, param);
}

void ClipSource::VideoTick()
{
	ReadCanvas();
	if (!editor) {
		CheckOnAir();
		if ((texrender || cropTarget) && !shown && !onAir) {
			obs_enter_graphics();
			gs_texrender_destroy(texrender);
			gs_texrender_destroy(cropTarget);
			texrender = cropTarget = nullptr;
			obs_leave_graphics();
		}
	}
	const ClipPlayer::Status s = player->GetStatus();
	/* the editor shows the real picture while looking for a point */
	gain = editor && s.state == PlayState::Paused ? 1.0f : (float)s.gain;
	TickCover(s);
}

/* With a fade of its own the background does not wait for the pictures, and
 * leaves after them. Its opacity always moves on from where it is: only going
 * on air starts it from zero, a restart, a seek or a loop do not. */
void ClipSource::TickCover(const ClipPlayer::Status &s)
{
	const uint64_t now = os_gettime_ns();
	const int64_t length = backgroundFadeUs;
	const bool enter = entering.exchange(false);
	const double step = length > 0 && !enter ? (double)(now - coverAt) / 1e3 / (double)length : 0.0;
	coverAt = now;
	if (length <= 0) {
		/* ready for when the fade is turned on */
		covering = false;
		cover = 1.0f;
		return;
	}
	const bool soundOnly = s.info.hasAudio && !s.info.hasVideo;
	const bool runs = s.state == PlayState::Playing || s.state == PlayState::Paused ||
			  (s.state == PlayState::Ended && !clearOnEnd);
	const bool on = !soundOnly && (s.starting || (runs && !s.stopping && !s.leaving));
	if (on)
		softStop = false;
	double a = enter ? 0.0 : cover.load();
	if (on)
		a = onAir ? std::min(1.0, a + step) : 1.0;
	else if (s.leaving || softStop)
		a = std::max(0.0, a - step);
	else
		a = 0.0;
	/* no picture yet, or no more: only the colour it fades from */
	if (s.starting || softStop)
		gain = softStop || fadeInUs > 0 ? 0.0f : 1.0f;
	cover = (float)a;
	covering = on || a > 0;
}

/* Starts a render target: linear light, premultiplied alpha, transparent (or
 * with the given opacity of black). EndTarget() only if it returns true. */
static bool BeginTarget(gs_texrender_t *&target, uint32_t cx, uint32_t cy, float black, bool &prevLinear)
{
	if (!target)
		target = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	gs_texrender_reset(target);
	if (!gs_texrender_begin_with_color_space(target, cx, cy, gs_get_color_space()))
		return false;
	prevLinear = gs_set_linear_srgb(true);
	vec4 background;
	vec4_set(&background, 0.0f, 0.0f, 0.0f, black);
	gs_clear(GS_CLEAR_COLOR, &background, 0.0f, 0);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_blend_state_push();
	gs_blend_function_separate(GS_BLEND_SRCALPHA, GS_BLEND_INVSRCALPHA, GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	return true;
}

static void EndTarget(gs_texrender_t *target, bool prevLinear)
{
	gs_blend_state_pop();
	gs_set_linear_srgb(prevLinear);
	gs_texrender_end(target);
}

/* The part of the video left by the crop, on a texture as big as that. No
 * scissor here or anywhere the child is drawn: OBS converts the new pictures
 * in that very call, and the scissor would cut the conversion too. */
gs_texture_t *ClipSource::CropPicture(uint32_t w, uint32_t h)
{
	const Placement p = Place((int)w, (int)h, crop, Fit::Original, 0, 0);
	bool prevLinear;
	if (!BeginTarget(cropTarget, p.width, p.height, 0.0f, prevLinear))
		return nullptr;
	gs_matrix_push();
	gs_matrix_translate3f((float)p.x, (float)p.y, 0.0f);
	obs_source_video_render(child);
	gs_matrix_pop();
	EndTarget(cropTarget, prevLinear);
	return gs_texrender_get_texture(cropTarget);
}

/* The video in its place, on a render target as big as the source. */
void ClipSource::DrawPicture(gs_texture_t *cropped)
{
	const Placement p = PlaceVideo(obs_source_get_width(child), obs_source_get_height(child));
	gs_matrix_push();
	if (cropped) {
		gs_matrix_translate3f((float)p.left, (float)p.top, 0.0f);
		gs_matrix_scale3f((float)p.scaleX, (float)p.scaleY, 1.0f);
		gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
		gs_effect_set_texture(gs_effect_get_param_by_name(effect, "image"), cropped);
		gs_blend_state_push();
		gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA); /* premultiplied */
		while (gs_effect_loop(effect, "Draw"))
			gs_draw_sprite(cropped, 0, 0, 0);
		gs_blend_state_pop();
	} else {
		gs_matrix_translate3f((float)p.x, (float)p.y, 0.0f);
		gs_matrix_scale3f((float)p.scaleX, (float)p.scaleY, 1.0f);
		obs_source_video_render(child);
	}
	gs_matrix_pop();
}

void ClipSource::VideoRender()
{
	uint32_t cx = obs_source_get_width(child), cy = obs_source_get_height(child);
	const bool picture = cx && cy;
	const bool framed = Framed() && g_effect;
	/* a background with its own fade is there also without a picture */
	const bool covers = framed && backgroundFadeUs > 0;
	const float alpha = covers ? cover.load() : 1.0f;
	if (covers ? alpha <= 0.0f : !picture)
		return;
	if (framed) {
		cx = canvasWidth;
		cy = canvasHeight;
	} else if (g_effect) {
		const Placement p = PlaceVideo(cx, cy);
		cx = p.width;
		cy = p.height;
	}
	const bool whole = !framed && !crop.load().Any();
	const float g = gain;
	if ((g >= 1.0f && whole) || !g_effect) {
		obs_source_video_render(child);
		return;
	}

	/* 1. the picture and its background, in the current colour space (OBS
	 * draws 8-bit formats premultiplied, others not) */
	const gs_color_space space = gs_get_color_space();
	gs_texture_t *cropped = nullptr;
	if (picture && framed && crop.load().Any()) {
		cropped = CropPicture(obs_source_get_width(child), obs_source_get_height(child));
		if (!cropped)
			return;
	}
	bool prevLinear;
	if (!BeginTarget(texrender, cx, cy, framed && blackBackground ? 1.0f : 0.0f, prevLinear))
		return;
	if (picture)
		DrawPicture(cropped);
	EndTarget(texrender, prevLinear);

	gs_texture_t *tex = gs_texrender_get_texture(texrender);
	if (!tex)
		return;

	/* 2. the fade */
	/* over a background that stays, transparent and black are the same */
	const bool transparent = toTransparent && !covers;
	vec4 color;
	vec4_from_rgba(&color, fadeColor);
	const float white = space == GS_CS_709_SCRGB ? obs_get_video_sdr_white_level() / 80.0f : 1.0f;
	gs_effect_set_texture(gs_effect_get_param_by_name(g_effect, "image"), tex);
	gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "gain"), transparent ? 1.0f : g);
	gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "fade_alpha"), transparent ? g : alpha);
	gs_effect_set_val(gs_effect_get_param_by_name(g_effect, "color"), &color, sizeof(float) * 3);
	gs_effect_set_float(gs_effect_get_param_by_name(g_effect, "white"), white);

	const bool linear = gs_get_linear_srgb() || space != GS_CS_SRGB;
	const bool prevFb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(linear);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	while (gs_effect_loop(g_effect, linear ? "DrawLinear" : "DrawEncoded"))
		gs_draw_sprite(tex, 0, cx, cy);
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(prevFb);
}

/* ---- registration -------------------------------------------------------- */

static void Defaults(obs_data_t *s)
{
	obs_data_set_default_string(s, S_FADE_TO, "black");
	obs_data_set_default_int(s, S_COLOR, 0xFF000000);
	obs_data_set_default_string(s, S_FIT, "original");
	obs_data_set_default_string(s, S_BACKGROUND, "transparent");
	obs_data_set_default_bool(s, S_RESTART, true);
	obs_data_set_default_bool(s, S_CLEAR, true);
}

static bool FadeToChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	obs_property_t *color = obs_properties_get(props, S_COLOR);
	const bool show = strcmp(obs_data_get_string(s, S_FADE_TO), "color") == 0;
	if (obs_property_visible(color) == show)
		return false;
	obs_property_set_visible(color, show);
	return true;
}

static bool FitChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	obs_property_t *background = obs_properties_get(props, S_BACKGROUND);
	const bool show = strcmp(obs_data_get_string(s, S_FIT), "original") != 0;
	obs_property_t *fade = obs_properties_get(props, S_BACKGROUND_FADE);
	const bool showFade = show && strcmp(obs_data_get_string(s, S_BACKGROUND), "black") == 0;
	if (obs_property_visible(background) == show && obs_property_visible(fade) == showFade)
		return false;
	obs_property_set_visible(background, show);
	obs_property_set_visible(fade, showFade);
	return true;
}

static bool ReplaceChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	obs_property_t *file = obs_properties_get(props, S_AUDIO_FILE);
	const bool show = obs_data_get_bool(s, S_REPLACE);
	if (obs_property_visible(file) == show)
		return false;
	obs_property_set_visible(file, show);
	return true;
}

static bool FileChanged(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	obs_property_t *edit = obs_properties_get(props, "edit");
	if (!edit)
		return false;
	const bool on = *obs_data_get_string(s, S_FILE) != 0;
	if (obs_property_enabled(edit) == on)
		return false;
	obs_property_set_enabled(edit, on);
	return true;
}

obs_properties_t *ClipSource::Properties()
{
	obs_properties_t *props = obs_properties_create();
	const std::string video = "*.mp4 *.m4v *.mov *.mkv *.webm *.avi *.ts *.mts *.m2ts *.mxf *.flv *.wmv *.mpg "
				  "*.mpeg *.gif";
	const std::string audio = "*.wav *.mp3 *.flac *.m4a *.aac *.ogg *.opus *.wma *.aif *.aiff *.mka *.ac3";
	const std::string all = std::string(";;") + T_("Filter.All") + " (*.*)";
	const std::string filter = std::string(T_("Filter.Media")) + " (" + video + " " + audio + ")" + all;
	/* the sound of another video is fine too */
	const std::string audioFilter = std::string(T_("Filter.Audio")) + " (" + audio + ");;" + filter;
	obs_property_t *p =
		obs_properties_add_path(props, S_FILE, T_("File"), OBS_PATH_FILE, filter.c_str(), nullptr);
	obs_property_set_modified_callback(p, FileChanged);
	p = obs_properties_add_bool(props, S_REPLACE, T_("AudioReplace"));
	obs_property_set_long_description(p, T_("AudioReplace.Tip"));
	obs_property_set_modified_callback(p, ReplaceChanged);
	obs_properties_add_path(props, S_AUDIO_FILE, T_("AudioFile"), OBS_PATH_FILE, audioFilter.c_str(), nullptr);

	/* Start, end and fades are edited on the timeline, which moves into the
	 * properties window as soon as that is on screen. The button is for
	 * other windows, and lets the editor find the right one. */
	if (!embedded) {
		obs_properties_add_button2(
			props, "edit", EditorButtonText(editorId).c_str(),
			[](obs_properties_t *, obs_property_t *, void *data) {
				if (data)
					RunClipEditor(((ClipSource *)data)->source);
				return false;
			},
			nullptr);
		EmbedClipEditor(source, editorId);
	}

	const ClipPlayer::Status st = player->GetStatus();
	if ((st.info.hasVideo || st.info.hasAudio) && st.info.durationUs <= 0) {
		auto seconds = [props](const char *key, const char *label, double max) {
			obs_property_t *f = obs_properties_add_float(props, key, label, 0.0, max, 0.1);
			obs_property_float_set_suffix(f, " s");
			return f;
		};
		seconds(S_START, T_("Start"), 360000.0);
		p = seconds(S_END, T_("End"), 360000.0);
		obs_property_set_long_description(p, T_("End.ToolTip"));
		seconds(S_FADE_IN, T_("FadeIn"), 3600.0);
		seconds(S_FADE_OUT, T_("FadeOut"), 3600.0);
		obs_properties_add_bool(props, S_AUDIO_FADES, T_("AudioFades"));
		seconds(S_AUDIO_IN, T_("AudioFadeIn"), 3600.0);
		seconds(S_AUDIO_OUT, T_("AudioFadeOut"), 3600.0);
		p = obs_properties_add_float(props, S_VOLUME, T_("Volume"), kMinVolumeDb, kMaxVolumeDb, 0.1);
		obs_property_float_set_suffix(p, " dB");
	}

	p = obs_properties_add_list(props, S_FIT, T_("Fit"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T_("Fit.Original"), "original");
	obs_property_list_add_string(p, T_("Fit.Width"), "width");
	obs_property_list_add_string(p, T_("Fit.Height"), "height");
	obs_property_set_long_description(p, T_("Fit.Tip"));
	obs_property_set_modified_callback(p, FitChanged);
	p = obs_properties_add_list(props, S_BACKGROUND, T_("Background"), OBS_COMBO_TYPE_LIST,
				    OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T_("Background.Transparent"), "transparent");
	obs_property_list_add_string(p, T_("Background.Black"), "black");
	obs_property_set_long_description(p, T_("Background.Tip"));
	obs_property_set_modified_callback(p, FitChanged);
	p = obs_properties_add_float(props, S_BACKGROUND_FADE, T_("BackgroundFade"), 0.0, 60.0, 0.1);
	obs_property_float_set_suffix(p, " s");
	obs_property_set_long_description(p, T_("BackgroundFade.Tip"));

	const std::pair<const char *, const char *> sides[] = {{S_CROP_TOP, "CropTop"},
							       {S_CROP_BOTTOM, "CropBottom"},
							       {S_CROP_LEFT, "CropLeft"},
							       {S_CROP_RIGHT, "CropRight"}};
	for (const auto &side : sides) {
		p = obs_properties_add_int(props, side.first, T_(side.second), 0, 16384, 1);
		obs_property_int_set_suffix(p, " px");
		obs_property_set_long_description(p, T_("Crop.Tip"));
	}

	p = obs_properties_add_list(props, S_FADE_TO, T_("FadeTo"), OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_property_list_add_string(p, T_("FadeTo.Black"), "black");
	obs_property_list_add_string(p, T_("FadeTo.Color"), "color");
	obs_property_list_add_string(p, T_("FadeTo.Transparent"), "transparent");
	obs_property_set_modified_callback(p, FadeToChanged);
	obs_properties_add_color(props, S_COLOR, T_("FadeColor"));

	obs_properties_add_bool(props, S_LOOP, T_("Loop"));
	obs_properties_add_bool(props, S_RESTART, T_("RestartOnActivate"));
	obs_properties_add_bool(props, S_CLEAR, T_("ClearOnEnd"));
	obs_properties_add_bool(props, S_HW, T_("HwDecode"));
	return props;
}

static obs_media_state MediaState(void *d)
{
	switch (((ClipSource *)d)->Player().GetStatus().state) {
	case PlayState::Playing: return OBS_MEDIA_STATE_PLAYING;
	case PlayState::Paused: return OBS_MEDIA_STATE_PAUSED;
	case PlayState::Stopped: return OBS_MEDIA_STATE_STOPPED;
	case PlayState::Ended: return OBS_MEDIA_STATE_ENDED;
	case PlayState::Error: return OBS_MEDIA_STATE_ERROR;
	default: return OBS_MEDIA_STATE_NONE;
	}
}

bool RegisterClipSource()
{
	char *path = obs_module_file("effects/fade.effect");
	char *error = nullptr;
	obs_enter_graphics();
	g_effect = path ? gs_effect_create_from_file(path, &error) : nullptr;
	obs_leave_graphics();
	if (!g_effect)
		blog(LOG_ERROR, "[media-clip] cannot load fade.effect, video fades are off: %s",
		     error ? error : "file not found");
	bfree(error);
	bfree(path);

	/* hidden source that holds the pictures */
	static obs_source_info video = {};
	video.id = CHILD_ID;
	video.type = OBS_SOURCE_TYPE_INPUT;
	video.output_flags = OBS_SOURCE_ASYNC_VIDEO | OBS_SOURCE_CAP_DISABLED | OBS_SOURCE_SRGB;
	video.get_name = [](void *) { return "Media Clip Video"; };
	video.create = [](obs_data_t *, obs_source_t *s) { return (void *)s; };
	video.destroy = [](void *) {};
	obs_register_source(&video);

	static obs_source_info clip = {};
	clip.id = MC_SOURCE_ID;
	clip.type = OBS_SOURCE_TYPE_INPUT;
	clip.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_AUDIO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_SRGB |
			    OBS_SOURCE_DO_NOT_DUPLICATE | OBS_SOURCE_CONTROLLABLE_MEDIA;
	clip.icon_type = OBS_ICON_TYPE_MEDIA;
	clip.get_name = [](void *) { return T_("SourceName"); };
	clip.create = [](obs_data_t *settings, obs_source_t *s) -> void * { return new ClipSource(settings, s); };
	clip.destroy = [](void *d) { delete (ClipSource *)d; };
	clip.update = [](void *d, obs_data_t *s) { ((ClipSource *)d)->Update(s); };
	clip.get_defaults = Defaults;
	clip.get_properties = [](void *d) { return d ? ((ClipSource *)d)->Properties() : obs_properties_create(); };
	clip.activate = [](void *d) { ((ClipSource *)d)->Activate(); };
	clip.deactivate = [](void *d) { ((ClipSource *)d)->Deactivate(); };
	clip.show = [](void *d) { ((ClipSource *)d)->Show(true); };
	clip.hide = [](void *d) { ((ClipSource *)d)->Show(false); };
	clip.video_tick = [](void *d, float) { ((ClipSource *)d)->VideoTick(); };
	clip.video_render = [](void *d, gs_effect_t *) { ((ClipSource *)d)->VideoRender(); };
	clip.get_width = [](void *d) { return ((ClipSource *)d)->Width(); };
	clip.get_height = [](void *d) { return ((ClipSource *)d)->Height(); };
	clip.video_get_color_space = [](void *d, size_t n, const gs_color_space *p) {
		return ((ClipSource *)d)->ColorSpace(n, p);
	};
	clip.enum_active_sources = [](void *d, obs_source_enum_proc_t cb, void *param) {
		((ClipSource *)d)->EnumActive(cb, param);
	};
	clip.media_play_pause = [](void *d, bool pause) { ((ClipSource *)d)->Player().SetPaused(pause); };
	clip.media_restart = [](void *d) { ((ClipSource *)d)->Player().Restart(); };
	clip.media_stop = [](void *d) { ((ClipSource *)d)->Player().Stop(); };
	/* The OBS media bar always shows the two playlist arrows, except for its
	 * own media source: back to the start, and on to the end with a fade. */
	clip.media_previous = [](void *d) {
		auto &p = ((ClipSource *)d)->Player();
		const auto s = p.GetStatus();
		if (s.state == PlayState::Paused)
			p.Seek(s.startUs);
		else
			p.Restart();
	};
	clip.media_next = [](void *d) { ((ClipSource *)d)->FadeOutAndStop(); };
	/* the media controls see the selected range only */
	clip.media_get_duration = [](void *d) -> int64_t {
		const auto s = ((ClipSource *)d)->Player().GetStatus();
		return s.endUs == kNoEnd ? 0 : (s.endUs - s.startUs) / 1000;
	};
	clip.media_get_time = [](void *d) -> int64_t {
		const auto s = ((ClipSource *)d)->Player().GetStatus();
		return std::max<int64_t>(0, s.positionUs - s.startUs) / 1000;
	};
	clip.media_set_time = [](void *d, int64_t ms) {
		auto &p = ((ClipSource *)d)->Player();
		p.Seek(p.GetStatus().startUs + std::max<int64_t>(0, ms) * 1000);
	};
	clip.media_get_state = MediaState;
	obs_register_source(&clip);
	return true;
}

void FreeClipSource()
{
	obs_enter_graphics();
	gs_effect_destroy(g_effect);
	g_effect = nullptr;
	obs_leave_graphics();
}
