// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-editor.hpp"
#include "clip-source.hpp"
#include "loudness.hpp"
#include "timeline-widget.hpp"

#include <obs-frontend-api.h>

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPainter>
#include <QSplitter>
#include <QThread>
#include <QToolButton>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QShortcut>
#include <QTimer>
#include <QVBoxLayout>

#include <atomic>
#include <mutex>
#include <thread>

using namespace mc;

#define T_(x) QString::fromUtf8(obs_module_text(x))

namespace {

/* Draws a source, scaled to fit, on its own OBS display. */
class PreviewWidget : public QWidget {
public:
	PreviewWidget(obs_source_t *src, QWidget *parent) : QWidget(parent), source(src)
	{
		setAttribute(Qt::WA_PaintOnScreen);
		setAttribute(Qt::WA_NativeWindow);
		setAttribute(Qt::WA_NoSystemBackground);
		setAttribute(Qt::WA_OpaquePaintEvent);
		setAttribute(Qt::WA_DontCreateNativeAncestors);
		setMinimumSize(160, 100);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	}
	~PreviewWidget() override { DestroyDisplay(); }

	void DestroyDisplay()
	{
		if (!display)
			return;
		obs_display_remove_draw_callback(display, Draw, this);
		obs_display_destroy(display);
		display = nullptr;
	}

	QPaintEngine *paintEngine() const override { return nullptr; }

protected:
	void paintEvent(QPaintEvent *) override { CreateDisplay(); }
	void resizeEvent(QResizeEvent *) override
	{
		CreateDisplay();
		if (display)
			obs_display_resize(display, Pixels(width()), Pixels(height()));
	}

private:
	uint32_t Pixels(int v) const { return (uint32_t)std::max(1.0, std::round(v * devicePixelRatioF())); }

	void CreateDisplay()
	{
		if (display || !isVisible())
			return;
		gs_init_data init = {};
		init.cx = Pixels(width());
		init.cy = Pixels(height());
		init.format = GS_BGRA;
		init.zsformat = GS_ZS_NONE;
		init.window.hwnd = (void *)winId();
		display = obs_display_create(&init, 0xFF000000);
		if (display)
			obs_display_add_draw_callback(display, Draw, this);
	}

	static void Draw(void *data, uint32_t cx, uint32_t cy)
	{
		auto *w = (PreviewWidget *)data;
		const uint32_t sw = obs_source_get_width(w->source), sh = obs_source_get_height(w->source);
		if (!sw || !sh)
			return;
		const double scale = std::min((double)cx / sw, (double)cy / sh);
		const int dw = std::max(1, (int)(sw * scale)), dh = std::max(1, (int)(sh * scale));
		gs_viewport_push();
		gs_projection_push();
		const bool prev = gs_set_linear_srgb(true);
		gs_ortho(0.0f, (float)sw, 0.0f, (float)sh, -100.0f, 100.0f);
		gs_set_viewport(((int)cx - dw) / 2, ((int)cy - dh) / 2, dw, dh);
		obs_source_video_render(w->source);
		gs_set_linear_srgb(prev);
		gs_projection_pop();
		gs_viewport_pop();
	}

	obs_source_t *source;
	obs_display_t *display = nullptr;
};

/* Audio peaks of the whole file, read in the background. */
class PeakReader {
public:
	static constexpr int64_t kBinUs = 10000;

	/* the sound file if it can be opened, else the media file: as the player */
	PeakReader(const std::string &path, const std::string &soundPath)
	{
		thread = std::thread([this, path, soundPath]() {
			std::string error;
			if ((soundPath.empty() || !decoder.Open(soundPath, false, true, error)) &&
			    !decoder.Open(path, false, true, error))
				return;
			decoder.SeekExact(0);
			MediaItem item;
			while (!decoder.abort && decoder.Next(item)) {
				std::lock_guard<std::mutex> lock(mutex);
				for (size_t i = 0; i < item.Samples(); i++) {
					const int64_t t = item.pts + (int64_t)i * 1000000 / item.sampleRate;
					const size_t bin = (size_t)(std::max<int64_t>(0, t) / kBinUs);
					if (bin >= peaks.size())
						peaks.resize(bin + 1, 0.0f);
					for (const auto &p : item.planes)
						peaks[bin] = std::max(peaks[bin], std::fabs(p[i]));
				}
				dirty = true;
			}
		});
	}
	~PeakReader()
	{
		decoder.abort = true;
		thread.join();
	}
	bool Take(std::vector<float> &out)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!dirty)
			return false;
		dirty = false;
		out = peaks;
		return true;
	}

private:
	MediaDecoder decoder;
	std::mutex mutex;
	std::vector<float> peaks;
	bool dirty = false;
	std::thread thread;
};

enum class Icon { Play, Pause, FromStart, Ending, Prev, Next };

/* drawn with the text colour, so that it fits every OBS theme */
QIcon MakeIcon(Icon icon, const QColor &color)
{
	QPixmap pm(64, 64);
	pm.fill(Qt::transparent);
	QPainter p(&pm);
	p.setRenderHint(QPainter::Antialiasing);
	p.setPen(Qt::NoPen);
	p.setBrush(color);
	auto tri = [&p](double x0, double x1) {
		const QPointF pts[] = {{x0, 12}, {x0, 52}, {x1, 32}};
		p.drawPolygon(pts, 3);
	};
	auto bar = [&p](double x, double w) { p.drawRect(QRectF(x, 12, w, 40)); };
	switch (icon) {
	case Icon::Play: tri(16, 52); break;
	case Icon::Pause: bar(16, 11); bar(37, 11); break;
	case Icon::FromStart: bar(10, 7); tri(24, 56); break;
	case Icon::Ending: tri(8, 40); bar(47, 7); break;
	case Icon::Prev: tri(44, 16); break;
	case Icon::Next: tri(20, 48); break;
	}
	if (icon == Icon::Prev)
		bar(48, 5);
	if (icon == Icon::Next)
		bar(11, 5);
	return QIcon(pm);
}

const char kPanelName[] = "mediaClipEditor";

/* Edits the settings of a clip source in place, like the OBS properties do. */
class ClipEditorPanel : public QWidget {
public:
	ClipEditorPanel(QWidget *parent, obs_source_t *src)
		: QWidget(parent), source(obs_source_get_weak_source(src))
	{
		setObjectName(kPanelName);

		/* the preview is a private clip source: same playback, same fades,
		 * and what is on air is not touched while looking for a point */
		obs_data_t *settings = obs_source_get_settings(src);
		params = ClipSource::ReadParams(settings);
		lastJson = obs_data_get_json(settings);
		obs_data_t *s = PreviewSettings(settings);
		previewSource = obs_source_create_private(MC_SOURCE_ID, "media clip editor", s);
		obs_data_release(s);
		obs_data_release(settings);
		clip = (ClipSource *)obs_obj_get_data(previewSource);
		/* sound on the OBS monitoring device only, in no track */
		obs_source_set_audio_mixers(previewSource, 0);
		obs_source_set_monitoring_enabled(previewSource, true);
		obs_source_inc_active(previewSource);
		ReadPeaks();

		preview = new PreviewWidget(previewSource, this);
		timeline = new TimelineWidget(this);
		timeline->setEnabled(false);
		timeline->setToolTip(T_("Editor.TimelineHint"));

		auto button = [this](const char *text, const char *tip, auto fn) {
			auto *b = new QPushButton(T_(text), this);
			b->setToolTip(T_(tip));
			b->setAutoDefault(false);
			b->setFocusPolicy(Qt::NoFocus);
			connect(b, &QPushButton::clicked, this, fn);
			return b;
		};
		auto tool = [this](Icon icon, const char *tip, auto fn) {
			auto *b = new QToolButton(this);
			b->setIcon(MakeIcon(icon, palette().color(QPalette::WindowText)));
			b->setToolTip(T_(tip));
			b->setAccessibleName(T_(tip));
			b->setFocusPolicy(Qt::NoFocus);
			connect(b, &QToolButton::clicked, this, fn);
			return b;
		};
		play = tool(Icon::Play, "Editor.Play.Tip", [this]() { TogglePlay(); });
		auto *fromStart = tool(Icon::FromStart, "Editor.FromStart.Tip", [this]() { PlayFrom(Range().start); });
		auto *ending = tool(Icon::Ending, "Editor.Ending.Tip", [this]() {
			PlayFrom(std::max(Range().start, Range().end - Range().fadeOut - 2000000));
		});
		auto *prev = tool(Icon::Prev, "Editor.Prev.Tip", [this]() { StepFrame(-1); });
		auto *next = tool(Icon::Next, "Editor.Next.Tip", [this]() { StepFrame(1); });
		auto *setStart = button("Editor.SetStart", "Editor.SetStart.Tip", [this]() { StartHere(); });
		auto *setEnd = button("Editor.SetEnd", "Editor.SetEnd.Tip", [this]() { EndHere(); });

		auto key = [this](const QKeySequence &k, auto fn) {
			connect(new QShortcut(k, this), &QShortcut::activated, this, fn);
		};
		key(Qt::Key_Space, [this]() { TogglePlay(); });
		key(Qt::Key_I, [this]() { StartHere(); });
		key(Qt::Key_O, [this]() { EndHere(); });
		key(Qt::Key_Comma, [this]() { StepFrame(-1); });
		key(Qt::Key_Period, [this]() { StepFrame(1); });

		/* handy on air: the monitoring device may be captured by OBS */
		static bool soundOn = true;
		auto *sound = new QCheckBox(T_("Editor.Sound"), this);
		sound->setToolTip(T_("Editor.Sound.Tip"));
		sound->setFocusPolicy(Qt::NoFocus);
		sound->setChecked(soundOn);
		obs_source_set_muted(previewSource, !soundOn);
		connect(sound, &QCheckBox::toggled, this, [this](bool on) {
			soundOn = on;
			obs_source_set_muted(previewSource, !on);
		});

		time = new QLabel(this);
		length = new QLabel(this);

		auto *transport = new QHBoxLayout;
		for (QWidget *w : std::initializer_list<QWidget *>{play, fromStart, ending, prev, next})
			transport->addWidget(w);
		transport->addSpacing(6);
		transport->addWidget(setStart);
		transport->addWidget(setEnd);
		transport->addSpacing(6);
		transport->addWidget(sound);
		transport->addStretch();
		transport->addWidget(time);

		auto spin = [this](auto apply) {
			auto *s = new QDoubleSpinBox(this);
			s->setDecimals(3);
			s->setSingleStep(0.1);
			s->setSuffix(" s");
			s->setMaximum(0);
			s->setKeyboardTracking(false);
			s->setEnabled(false);
			connect(s, &QDoubleSpinBox::valueChanged, this, [this, apply](double v) {
				if (loading)
					return;
				apply((int64_t)std::llround(v * 1000.0) * 1000);
				Edited();
			});
			return s;
		};
		start = spin([this](int64_t t) {
			Range().SetStart(t);
			SeekTo(Range().start);
		});
		end = spin([this](int64_t t) {
			Range().SetEnd(t);
			SeekTo(LastPicture());
		});
		fadeIn = spin([this](int64_t t) { Range().SetFadeIn(t); });
		fadeOut = spin([this](int64_t t) { Range().SetFadeOut(t); });
		audioIn = spin([this](int64_t t) { Range().SetAudioIn(t); });
		audioOut = spin([this](int64_t t) { Range().SetAudioOut(t); });

		auto *values = new QHBoxLayout;
		auto field = [this](QHBoxLayout *values, const char *label, QWidget *w) {
			auto *l = new QLabel(T_(label), this);
			l->setBuddy(w);
			values->addWidget(l);
			values->addWidget(w, 1);
			values->addSpacing(4);
		};
		field(values, "Start", start);
		field(values, "End", end);
		field(values, "FadeIn", fadeIn);
		field(values, "FadeOut", fadeOut);
		values->addWidget(length);

		separate = new QCheckBox(T_("AudioFades"), this);
		separate->setToolTip(T_("AudioFades.Tip"));
		separate->setEnabled(false);
		connect(separate, &QCheckBox::toggled, this, [this](bool on) {
			if (loading)
				return;
			params.audioFades = on;
			/* begin from the fades of the picture */
			if (on && !Range().audioIn && !Range().audioOut) {
				Range().SetAudioIn(Range().fadeIn);
				Range().SetAudioOut(Range().fadeOut);
			}
			Edited();
			GrowWindow();
		});
		audioFields = new QWidget(this);
		auto *audioRow = new QHBoxLayout(audioFields);
		audioRow->setContentsMargins(0, 0, 0, 0);
		volume = new QDoubleSpinBox(this);
		volume->setDecimals(1);
		volume->setRange(kMinVolumeDb, kMaxVolumeDb);
		volume->setSingleStep(0.5);
		volume->setSuffix(" dB");
		volume->setKeyboardTracking(false);
		volume->setEnabled(false);
		volume->setToolTip(T_("Volume.Tip"));
		connect(volume, &QDoubleSpinBox::valueChanged, this, [this](double v) {
			if (loading)
				return;
			params.volumeDb = v;
			measured->clear();
			Edited();
		});
		normalize = button("Editor.Normalize", "Editor.Normalize.Tip", [this]() { Normalize(); });
		normalize->setEnabled(false);
		measured = new QLabel(this);
		measured->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		auto *volumeRow = new QHBoxLayout;
		auto *volumeLabel = new QLabel(T_("Volume"), this);
		volumeLabel->setBuddy(volume);
		volumeRow->addWidget(volumeLabel);
		volumeRow->addWidget(volume);
		volumeRow->addWidget(normalize);
		volumeRow->addSpacing(6);
		volumeRow->addWidget(measured, 1);

		field(audioRow, "AudioFadeIn", audioIn);
		field(audioRow, "AudioFadeOut", audioOut);
		audioRow->addStretch(1);
		audioFields->setVisible(false);
		volumeRow->addWidget(separate);

		soundWarning = new QLabel(T_("Editor.CannotOpenAudio"), this);
		soundWarning->setWordWrap(true);
		soundWarning->setVisible(false);

		auto *layout = new QVBoxLayout(this);
		layout->setContentsMargins(0, 0, 0, 6);
		layout->addWidget(preview, 1);
		layout->addWidget(timeline);
		layout->addLayout(transport);
		layout->addLayout(values);
		layout->addLayout(volumeRow);
		layout->addWidget(audioFields);
		layout->addWidget(soundWarning);

		timeline->onSeek = [this](int64_t t) { SeekTo(t); };
		timeline->onRangeChanged = [this](Handle h) {
			Edited();
			if (h == Handle::Start || h == Handle::End)
				clip->Player().SetPaused(true);
			if (h == Handle::Start)
				SeekTo(Range().start);
			else if (h == Handle::End)
				SeekTo(LastPicture());
		};

		/* the source follows shortly after the last change, not at every
		 * mouse move */
		applyTimer = new QTimer(this);
		applyTimer->setSingleShot(true);
		applyTimer->setInterval(250);
		connect(applyTimer, &QTimer::timeout, this, [this]() { UpdateSource(); });

		pollTimer = new QTimer(this);
		connect(pollTimer, &QTimer::timeout, this, [this]() { Refresh(); });
		Refresh();
	}

	~ClipEditorPanel() override
	{
		if (applyTimer->isActive())
			UpdateSource();
		SetEmbedded(false);
		obs_weak_source_release(source);
		preview->DestroyDisplay();
		obs_source_dec_active(previewSource);
		obs_source_release(previewSource);
	}

	/* The source leaves the button out of its properties meanwhile. */
	void SetEmbedded(bool on)
	{
		obs_source_t *s = obs_weak_source_get_source(source);
		if (!s)
			return;
		auto &owner = ((ClipSource *)obs_obj_get_data(s))->embedded;
		const void *self = this;
		if (on)
			owner = self;
		else
			owner.compare_exchange_strong(self, nullptr);
		obs_source_release(s);
	}

protected:
	/* The window can be deleted long after it is closed. */
	void hideEvent(QHideEvent *e) override
	{
		if (!e->spontaneous()) {
			pollTimer->stop();
			clip->Player().SetPaused(true);
			clip->Player().SetReady(false);
			StopMeasuring();
			SetEmbedded(false);
		}
		QWidget::hideEvent(e);
	}
	void showEvent(QShowEvent *e) override
	{
		clip->Player().SetReady(true);
		pollTimer->start(33);
		GrowWindow();
		QWidget::showEvent(e);
	}

private:
	EditRange &Range() { return timeline->range; }

	int64_t LastPicture() { return std::max(Range().start, Range().end - info.frameUs); }

	/* an untouched end follows the file */
	int64_t StoredEnd() { return Range().end >= Range().duration - 1000 ? 0 : Range().end; }

	static obs_data_t *PreviewSettings(obs_data_t *settings)
	{
		obs_data_t *s = obs_data_create();
		obs_data_apply(s, settings);
		obs_data_set_bool(s, MC_S_EDITOR, true);
		obs_data_set_bool(s, "loop", false);
		obs_data_set_bool(s, "clear_on_end", false);
		return s;
	}

	void ReadPeaks()
	{
		peaks.reset();
		if (!params.path.empty())
			peaks = std::make_unique<PeakReader>(params.path, params.soundPath);
	}

	/* The window may be too short for all the rows. */
	void GrowWindow()
	{
		QTimer::singleShot(0, this, [this]() {
			const int missing = layout()->totalMinimumSize().height() - height();
			QWidget *w = window();
			if (missing > 0 && !w->isMaximized())
				w->resize(w->width(),
					  std::max(w->height(), std::min(w->height() + missing,
									 w->screen()->availableGeometry().height() - 40)));
		});
	}

	/* Measures the selected part and sets the volume; again: stops. */
	void Normalize()
	{
		if (loudness) {
			StopMeasuring();
			return;
		}
		if (!ready || !info.hasAudio)
			return;
		loudness = std::make_unique<LoudnessReader>(params.path, params.soundPath, Range().start, Range().end);
		normalize->setText(T_("Editor.Normalize.Stop"));
		ShowMeasuring();
	}
	void StopMeasuring()
	{
		if (!loudness)
			return;
		loudness.reset();
		normalize->setText(T_("Editor.Normalize"));
		measured->clear();
	}
	void ShowMeasuring()
	{
		measured->setText(T_("Editor.Measuring").arg((int)(loudness->Progress() * 100)));
	}
	void CheckMeasuring()
	{
		if (!loudness)
			return;
		if (loudness->startUs != Range().start || loudness->endUs != Range().end) {
			StopMeasuring(); /* another part was selected */
			return;
		}
		if (!loudness->Done()) {
			ShowMeasuring();
			return;
		}
		const double lufs = loudness->Lufs(), peak = loudness->PeakDb();
		StopMeasuring();
		if (lufs == kSilence) {
			measured->setText(T_("Editor.Silence"));
			return;
		}
		bool limited;
		params.volumeDb = NormalizeVolume(lufs, peak, limited);
		Edited();
		measured->setText(T_(limited ? "Editor.Measured.Peaks" : "Editor.Measured")
					  .arg(locale().toString(lufs, 'f', 1))
					  .arg(locale().toString(lufs + params.volumeDb, 'f', 1)));
		measured->setToolTip(limited ? T_("Editor.Measured.Peaks.Tip") : QString());
	}

	void UpdateSource()
	{
		if (obs_source_t *s = obs_weak_source_get_source(source)) {
			obs_source_update(s, nullptr);
			obs_source_release(s);
		}
	}

	/* Changes made elsewhere: the other properties, defaults, undo. */
	void ReadSettings()
	{
		obs_source_t *src = obs_weak_source_get_source(source);
		if (!src)
			return;
		obs_data_t *settings = obs_source_get_settings(src);
		const char *json = obs_data_get_json(settings);
		if (json && lastJson != json) {
			ClipParams p = ClipSource::ReadParams(settings);
			const bool newFile = p.path != params.path;
			if (newFile && !params.path.empty() && p.startUs == params.startUs && p.endUs == params.endUs &&
			    (p.startUs || p.endUs)) {
				/* another file was picked: the old points mean nothing */
				p.startUs = p.endUs = 0;
				obs_data_set_double(settings, "start", 0);
				obs_data_set_double(settings, "end", 0);
				applyTimer->start();
			}
			if (newFile && !params.path.empty() && p.volumeDb != 0 && p.volumeDb == params.volumeDb) {
				/* nor does the volume: the new file could be much louder */
				p.volumeDb = 0;
				obs_data_set_double(settings, "volume", 0);
				applyTimer->start();
			}
			const bool dropSound = newFile && !params.path.empty() && !p.soundPath.empty() &&
					       p.soundPath == params.soundPath;
			if (dropSound) {
				/* so does the sound made for the old one */
				p.soundPath.clear();
				obs_data_set_bool(settings, "audio_replace", false);
				applyTimer->start();
			}
			const bool newSound = p.soundPath != params.soundPath;
			const bool reopen = newFile || p.hwDecode != params.hwDecode;
			params = p;
			obs_data_t *s = PreviewSettings(settings);
			clip->Update(s);
			obs_data_release(s);
			if (newFile || newSound) {
				StopMeasuring();
				measured->clear();
			}
			if (reopen) {
				ready = false;
				SetControlsEnabled(false);
				time->clear();
				length->clear();
				clip->Player().Seek(p.startUs);
			} else if (ready) {
				auto differs = [](int64_t a, int64_t b) { return std::llabs(a - b) > 1000; };
				if (differs(p.startUs, Range().start) || differs(p.endUs, StoredEnd()) ||
				    differs(p.fadeInUs, Range().fadeIn) || differs(p.fadeOutUs, Range().fadeOut) ||
				    differs(p.audioInUs, Range().audioIn) ||
				    differs(p.audioOutUs, Range().audioOut) || p.volumeDb != volume->value() || p.audioFades != timeline->audioFades)
					LoadRange();
			}
			if (newFile || newSound) {
				timeline->SetPeaks({}, PeakReader::kBinUs);
				ReadPeaks();
			}
			lastJson = obs_data_get_json(settings);
			if (dropSound)
				obs_source_update_properties(src);
		}
		obs_data_release(settings);
		obs_source_release(src);
	}

	void SetControlsEnabled(bool on)
	{
		timeline->setEnabled(on);
		for (QWidget *w : {start, end, fadeIn, fadeOut, audioIn, audioOut})
			w->setEnabled(on);
		for (QWidget *w : std::initializer_list<QWidget *>{separate, volume, normalize})
			w->setEnabled(on && info.hasAudio);
	}

	void LoadRange()
	{
		Range().Init(info.durationUs, params.startUs, params.endUs, params.fadeInUs, params.fadeOutUs,
			     params.audioInUs, params.audioOutUs);
		ShowRange();
	}

	void Refresh()
	{
		ticks++;
		if (ticks % 4 == 0 && !timeline->Dragging())
			ReadSettings();

		const ClipPlayer::Status s = clip->Player().GetStatus();
		/* another sound file: the length changes if there is no video */
		if (ready && s.info.durationUs > 0 && s.info.durationUs != info.durationUs)
			ready = false;
		if (ready && s.info.durationUs > 0 && s.info.hasAudio != info.hasAudio) {
			info = s.info;
			SetControlsEnabled(true);
		}
		if (soundWarning->isHidden() != s.info.soundError.empty()) {
			soundWarning->setVisible(!s.info.soundError.empty());
			GrowWindow();
		}
		if (!ready) {
			if (s.state == PlayState::Error)
				time->setText(T_("Editor.CannotOpen"));
			else if (params.path.empty())
				time->setText(T_("Editor.NoFile"));
			if (s.info.durationUs <= 0) {
				if (s.info.hasVideo || s.info.hasAudio)
					time->setText(T_("Editor.NoDuration"));
				return;
			}
			ready = true;
			info = s.info;
			SetControlsEnabled(true);
			LoadRange();
			timeline->Reset();
		}

		CheckMeasuring();
		const bool playing = s.state == PlayState::Playing;
		if (playing != showsPause) {
			showsPause = playing;
			play->setIcon(MakeIcon(playing ? Icon::Pause : Icon::Play, palette().color(QPalette::WindowText)));
		}
		timeline->SetPlayhead(s.positionUs, playing);
		time->setText(FormatTime(s.positionUs) + " / " + FormatTime(info.durationUs));

		std::vector<float> p;
		if (ticks % 10 == 0 && peaks && peaks->Take(p))
			timeline->SetPeaks(std::move(p), PeakReader::kBinUs);
	}

	/* The user changed the range: into the settings at once (the OBS window
	 * reads them for OK, Cancel and undo), into the source a bit later. */
	void Edited()
	{
		ShowRange();
		obs_source_t *src = obs_weak_source_get_source(source);
		if (!src)
			return;
		const EditRange &r = Range();
		if (params.startUs != r.start || params.endUs != StoredEnd())
			measured->clear(); /* it was about another part */
		params.startUs = r.start;
		params.endUs = StoredEnd();
		params.fadeInUs = r.fadeIn;
		params.fadeOutUs = r.fadeOut;
		params.audioInUs = r.audioIn;
		params.audioOutUs = r.audioOut;
		obs_data_t *s = obs_source_get_settings(src);
		auto set = [s](const char *key, int64_t us) {
			obs_data_set_double(s, key, (double)std::llround(us / 1e3) / 1e3);
		};
		set("start", params.startUs);
		set("end", params.endUs);
		set("fade_in", params.fadeInUs);
		set("fade_out", params.fadeOutUs);
		/* sources that never used them keep their settings as they are */
		if (params.audioFades || obs_data_has_user_value(s, "audio_fades")) {
			obs_data_set_bool(s, "audio_fades", params.audioFades);
			set("audio_fade_in", params.audioInUs);
			set("audio_fade_out", params.audioOutUs);
		}
		if (params.volumeDb != 0 || obs_data_has_user_value(s, "volume"))
			obs_data_set_double(s, "volume", params.volumeDb);
		lastJson = obs_data_get_json(s);
		obs_data_release(s);
		obs_source_release(src);
		applyTimer->start();
	}

	void ShowRange()
	{
		const EditRange &r = Range();
		loading = true;
		start->setMaximum(r.duration / 1e6);
		end->setMaximum(r.duration / 1e6);
		fadeIn->setMaximum(r.Length() / 1e6);
		fadeOut->setMaximum(r.Length() / 1e6);
		audioIn->setMaximum(r.Length() / 1e6);
		audioOut->setMaximum(r.Length() / 1e6);
		start->setValue(r.start / 1e6);
		end->setValue(r.end / 1e6);
		fadeIn->setValue(r.fadeIn / 1e6);
		fadeOut->setValue(r.fadeOut / 1e6);
		audioIn->setValue(r.audioIn / 1e6);
		audioOut->setValue(r.audioOut / 1e6);
		volume->setValue(params.volumeDb);
		separate->setChecked(params.audioFades);
		audioFields->setVisible(params.audioFades);
		timeline->audioFades = params.audioFades;
		timeline->volume = (float)std::pow(10.0, params.volumeDb / 20);
		loading = false;
		length->setText(T_("Editor.Length").arg(FormatTime(r.Length())));
		timeline->update();

		ClipParams p = params;
		p.loop = false;
		p.tailUs = 0;
		p.startUs = r.start;
		p.endUs = r.end;
		p.fadeInUs = r.fadeIn;
		p.fadeOutUs = r.fadeOut;
		p.audioInUs = r.audioIn;
		p.audioOutUs = r.audioOut;
		clip->Player().SetParams(p);
	}

	void SeekTo(int64_t t)
	{
		if (ready)
			clip->Player().Seek(std::min(t, info.durationUs));
	}
	void PlayFrom(int64_t t)
	{
		if (!ready)
			return;
		clip->Player().SetPaused(true);
		clip->Player().Seek(t);
		clip->Player().SetPaused(false);
	}
	void TogglePlay()
	{
		if (!ready)
			return;
		const ClipPlayer::Status s = clip->Player().GetStatus();
		if (s.state == PlayState::Playing)
			clip->Player().SetPaused(true);
		else if (s.state == PlayState::Paused && s.positionUs >= Range().start && s.positionUs < LastPicture())
			clip->Player().SetPaused(false);
		else
			PlayFrom(Range().start);
	}
	void StepFrame(int n)
	{
		if (!ready)
			return;
		const ClipPlayer::Status s = clip->Player().GetStatus();
		clip->Player().SetPaused(true);
		clip->Player().Seek(std::max<int64_t>(0, s.positionUs + n * info.frameUs));
	}
	void StartHere()
	{
		if (!ready)
			return;
		const int64_t t = clip->Player().GetStatus().positionUs;
		if (t >= Range().end) /* past the old end: that one is obsolete */
			Range().SetEnd(Range().duration);
		Range().SetStart(t);
		Edited();
	}
	void EndHere()
	{
		if (!ready)
			return;
		const int64_t t = clip->Player().GetStatus().positionUs;
		if (t <= Range().start)
			Range().SetStart(0);
		Range().SetEnd(t);
		Edited();
	}

	obs_weak_source_t *source;
	obs_source_t *previewSource = nullptr;
	ClipSource *clip = nullptr;
	ClipParams params;
	std::string lastJson;
	std::unique_ptr<PeakReader> peaks;
	std::unique_ptr<LoudnessReader> loudness;
	MediaInfo info;
	bool ready = false;
	bool loading = false;
	bool showsPause = false;
	unsigned ticks = 0;

	PreviewWidget *preview;
	TimelineWidget *timeline;
	QToolButton *play;
	QLabel *time, *length, *soundWarning, *measured;
	QPushButton *normalize;
	QDoubleSpinBox *volume, *start, *end, *fadeIn, *fadeOut, *audioIn, *audioOut;
	QCheckBox *separate;
	QWidget *audioFields;
	QTimer *applyTimer, *pollTimer;
};

/* false if this is not the window of the source, or not the expected layout */
bool EmbedInto(QWidget *window, obs_source_t *source, const QString &mark)
{
	if (strcmp(window->metaObject()->className(), "OBSBasicProperties") != 0)
		return false;
	bool found = false;
	for (QPushButton *b : window->findChildren<QPushButton *>())
		found = found || b->text() == mark;
	auto *frame = window->findChild<QWidget *>("previewFrame");
	auto *plain = window->findChild<QWidget *>("preview");
	if (!found || !frame || !frame->layout() || !plain || frame->findChild<QWidget *>(kPanelName))
		return false;

	plain->hide();
	frame->setMinimumSize(0, 0); /* follow the needs of the editor instead */
	auto *panel = new ClipEditorPanel(frame, source);
	frame->layout()->addWidget(panel);
	panel->SetEmbedded(true);
	if (auto *splitter = qobject_cast<QSplitter *>(frame->parentWidget())) {
		const int h = splitter->height();
		splitter->setSizes({h * 7 / 10, h * 3 / 10});
	}
	return true;
}

} // namespace

std::string EditorButtonText(unsigned id)
{
	/* zero width space / non-joiner as binary digits */
	std::string s = obs_module_text("EditClip");
	for (int i = 0; i < 20; i++)
		s += (id >> i) & 1 ? "\xE2\x80\x8B" : "\xE2\x80\x8C";
	return s;
}

void EmbedClipEditor(obs_source_t *source, unsigned id)
{
	/* the properties can also be listed by other threads (obs-websocket) */
	if (!qApp || QThread::currentThread() != qApp->thread())
		return;
	obs_weak_source_t *weak = obs_source_get_weak_source(source);
	/* after OBS has built the widgets */
	QTimer::singleShot(0, qApp, [weak, id]() {
		obs_source_t *src = obs_weak_source_get_source(weak);
		obs_weak_source_release(weak);
		if (!src)
			return;
		const QString mark = QString::fromStdString(EditorButtonText(id));
		for (QWidget *w : QApplication::topLevelWidgets()) {
			if (!EmbedInto(w, src, mark))
				continue;
			obs_source_update_properties(src); /* rebuilt without the button */
			break;
		}
		obs_source_release(src);
	});
}

void RunClipEditor(obs_source_t *source)
{
	QWidget *parent = QApplication::activeWindow();
	if (!parent)
		parent = (QWidget *)obs_frontend_get_main_window();
	QDialog dialog(parent);
	dialog.setWindowTitle(T_("Editor.Title"));
	dialog.setWindowFlag(Qt::WindowMaximizeButtonHint);
	auto *box = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
	QObject::connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	auto *layout = new QVBoxLayout(&dialog);
	layout->addWidget(new ClipEditorPanel(&dialog, source), 1);
	layout->addWidget(box);
	dialog.resize(900, 640);
	dialog.exec();
}
