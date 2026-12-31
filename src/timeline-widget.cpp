// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "timeline-widget.hpp"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

using namespace mc;

static constexpr double kMargin = 14;
static constexpr double kRuler = 24;
static constexpr double kKnobRow = 18; /* height of the fade knob area */
static constexpr double kReach = 9;

static const QColor kAccent(64, 156, 255);
static const QColor kFade(255, 176, 48);
static const QColor kAudioFade(72, 208, 128);
static const QColor kPlayhead(255, 72, 72);

QString FormatTime(int64_t us, int decimals)
{
	const int64_t unit = decimals >= 3 ? 1 : decimals == 2 ? 10 : decimals == 1 ? 100 : 1000;
	const int64_t ms = (us + 500) / 1000 / unit * unit;
	const int64_t s = ms / 1000;
	QString out = s >= 3600 ? QString("%1:%2:%3")
					  .arg(s / 3600)
					  .arg(s / 60 % 60, 2, 10, QChar('0'))
					  .arg(s % 60, 2, 10, QChar('0'))
				: QString("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QChar('0'));
	if (decimals > 0)
		out += "." + QString("%1").arg(ms % 1000, 3, 10, QChar('0')).left(decimals);
	return out;
}

TimelineWidget::TimelineWidget(QWidget *parent) : QWidget(parent)
{
	setMouseTracking(true);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
}

QRectF TimelineWidget::Track() const
{
	return QRectF(kMargin, kRuler, std::max(1.0, width() - 2 * kMargin), height() - kRuler - 6);
}

void TimelineWidget::Reset()
{
	view.duration = (double)std::max<int64_t>(1, range.duration);
	view.left = Track().left();
	view.width = Track().width();
	view.ShowAll();
	update();
}

void TimelineWidget::SetPlayhead(int64_t us, bool playing)
{
	if (us == playhead)
		return;
	if (!Dragging() && !panning)
		view.Follow((double)playhead, (double)us, playing);
	playhead = us;
	update();
}

void TimelineWidget::SetPeaks(std::vector<float> p, int64_t binUs)
{
	peaks = std::move(p);
	peakBinUs = binUs;
	update();
}

void TimelineWidget::resizeEvent(QResizeEvent *)
{
	view.left = Track().left();
	view.width = Track().width();
}

void TimelineWidget::paintEvent(QPaintEvent *)
{
	QPainter p(this);
	const QPalette pal = palette();
	const QRectF t = Track();
	const bool on = isEnabled() && range.duration > 1;
	p.fillRect(t, pal.color(QPalette::Base));

	/* ruler */
	QColor text = pal.color(QPalette::WindowText);
	const double step = view.RulerStep(80);
	const int decimals = step < 1e5 ? 2 : step < 1e6 ? 1 : 0;
	if (on) {
		QColor grid = text;
		grid.setAlpha(40);
		for (double s = std::ceil(view.first / step) * step; s <= view.first + view.span; s += step) {
			const double x = view.X(s);
			p.setPen(grid);
			p.drawLine(QPointF(x, kRuler - 5), QPointF(x, t.bottom()));
			p.setPen(text);
			p.drawText(QRectF(x - 40, 0, 80, kRuler - 6), Qt::AlignCenter,
				   FormatTime((int64_t)std::llround(s), decimals));
		}
	}
	if (!on)
		return;

	p.setRenderHint(QPainter::Antialiasing);
	p.setClipRect(QRectF(0, 0, width(), height()));
	const double sx = view.X((double)range.start), ex = view.X((double)range.end);
	const double fi = view.X((double)(range.start + range.fadeIn));
	const double fo = view.X((double)(range.end - range.fadeOut));
	const double top = t.top() + kKnobRow / 2, bottom = t.bottom();

	p.save();
	p.setClipRect(t);

	/* clip, shaped by the fades */
	QPainterPath shape;
	shape.moveTo(sx, bottom);
	shape.lineTo(fi, top);
	shape.lineTo(fo, top);
	shape.lineTo(ex, bottom);
	shape.closeSubpath();
	QColor fill = kAccent;
	fill.setAlpha(60);
	p.fillPath(shape, fill);

	/* waveform */
	if (!peaks.empty()) {
		const double mid = (top + bottom) / 2, half = (bottom - top) / 2 - 2;
		QColor in = kAccent, out = text;
		out.setAlpha(70);
		p.setRenderHint(QPainter::Antialiasing, false);
		for (int x = (int)t.left(); x < (int)t.right(); x++) {
			const double t0 = view.T(x), t1 = view.T(x + 1);
			size_t a = (size_t)(t0 / (double)peakBinUs), b = (size_t)(t1 / (double)peakBinUs);
			float m = 0;
			for (size_t i = a; i <= b && i < peaks.size(); i++)
				m = std::max(m, peaks[i]);
			const double h = std::min(1.0, (double)(m * volume)) * half;
			p.setPen(x >= sx && x <= ex ? in : out);
			p.drawLine(QPointF(x, mid - h), QPointF(x, mid + h));
		}
		p.setRenderHint(QPainter::Antialiasing);
	}

	/* everything outside the clip is dimmed */
	QColor dim = pal.color(QPalette::Window);
	dim.setAlpha(150);
	p.fillRect(QRectF(QPointF(t.left(), t.top()), QPointF(std::max(t.left(), sx), bottom)), dim);
	p.fillRect(QRectF(QPointF(std::min(t.right(), ex), t.top()), QPointF(t.right(), bottom)), dim);

	p.setPen(QPen(kFade, 2));
	if (range.fadeIn > 0)
		p.drawLine(QPointF(sx, bottom), QPointF(fi, top));
	if (range.fadeOut > 0)
		p.drawLine(QPointF(fo, top), QPointF(ex, bottom));

	/* the sound opens like its waveform, from the middle line */
	const double ai = view.X((double)(range.start + range.audioIn));
	const double ao = view.X((double)(range.end - range.audioOut));
	const double low = bottom - kKnobRow / 2, middle = (top + bottom) / 2;
	if (audioFades) {
		p.setPen(QPen(kAudioFade, 2));
		if (range.audioIn > 0)
			p.drawLine(QPointF(sx, middle), QPointF(ai, low));
		if (range.audioOut > 0)
			p.drawLine(QPointF(ao, low), QPointF(ex, middle));
	}
	p.restore();

	auto visible = [&](double x) {
		return x >= t.left() - 1 && x <= t.right() + 1;
	};
	p.setPen(Qt::NoPen);
	p.setBrush(kAccent);
	if (visible(sx))
		p.drawRoundedRect(QRectF(sx - 6, t.top(), 6, t.height()), 2, 2);
	if (visible(ex))
		p.drawRoundedRect(QRectF(ex, t.top(), 6, t.height()), 2, 2);

	p.setPen(QPen(pal.color(QPalette::Base), 1.5));
	p.setBrush(kFade);
	if (visible(fi))
		p.drawEllipse(QPointF(fi, top), 6, 6);
	if (visible(fo))
		p.drawEllipse(QPointF(fo, top), 6, 6);
	if (audioFades) {
		p.setBrush(kAudioFade);
		if (visible(ai))
			p.drawEllipse(QPointF(ai, low), 6, 6);
		if (visible(ao))
			p.drawEllipse(QPointF(ao, low), 6, 6);
	}

	const double px = view.X((double)playhead);
	if (visible(px)) {
		p.setPen(QPen(kPlayhead, 1.5));
		p.drawLine(QPointF(px, kRuler - 4), QPointF(px, bottom));
		p.setPen(Qt::NoPen);
		p.setBrush(kPlayhead);
		const QPointF tri[] = {{px - 5, kRuler - 8}, {px + 5, kRuler - 8}, {px, kRuler}};
		p.drawPolygon(tri, 3);
	}
}

Handle TimelineWidget::HandleAt(const QPointF &p) const
{
	if (p.y() < kRuler)
		return Handle::Playhead;
	const Row row = p.y() < kRuler + kKnobRow                             ? Row::FadeKnobs
			: audioFades && p.y() >= Track().bottom() - kKnobRow ? Row::AudioKnobs
									     : Row::Middle;
	return HitTest(range, view, p.x(), row, kReach);
}

void TimelineWidget::UpdateCursor(const QPointF &p)
{
	const Handle h = HandleAt(p);
	setCursor(h == Handle::Playhead ? Qt::ArrowCursor
		  : h == Handle::Start || h == Handle::End ? Qt::SizeHorCursor
							   : Qt::PointingHandCursor);
}

void TimelineWidget::DragTo(double x)
{
	const int64_t t = (int64_t)std::llround(view.T(x) - dragOffset);
	switch (drag) {
	case Handle::Start: range.SetStart(t); break;
	case Handle::End: range.SetEnd(t); break;
	case Handle::FadeIn: range.SetFadeIn(t - range.start); break;
	case Handle::FadeOut: range.SetFadeOut(range.end - t); break;
	case Handle::AudioIn: range.SetAudioIn(t - range.start); break;
	case Handle::AudioOut: range.SetAudioOut(range.end - t); break;
	case Handle::Playhead:
		if (onSeek)
			onSeek(std::clamp<int64_t>(t, 0, range.duration));
		return;
	default: return;
	}
	update();
	if (onRangeChanged)
		onRangeChanged(drag);
}

void TimelineWidget::mousePressEvent(QMouseEvent *e)
{
	if (range.duration <= 1)
		return;
	if (e->button() == Qt::MiddleButton) {
		panning = true;
		panX = e->position().x();
		return;
	}
	if (e->button() != Qt::LeftButton)
		return;
	drag = HandleAt(e->position());
	const double at = view.T(e->position().x());
	switch (drag) {
	case Handle::Start: dragOffset = at - (double)range.start; break;
	case Handle::End: dragOffset = at - (double)range.end; break;
	case Handle::FadeIn: dragOffset = at - (double)(range.start + range.fadeIn); break;
	case Handle::FadeOut: dragOffset = at - (double)(range.end - range.fadeOut); break;
	case Handle::AudioIn: dragOffset = at - (double)(range.start + range.audioIn); break;
	case Handle::AudioOut: dragOffset = at - (double)(range.end - range.audioOut); break;
	default:
		dragOffset = 0;
		DragTo(e->position().x());
	}
}

void TimelineWidget::mouseMoveEvent(QMouseEvent *e)
{
	if (panning) {
		view.Pan(panX - e->position().x());
		panX = e->position().x();
		update();
	} else if (Dragging()) {
		DragTo(e->position().x());
	} else {
		UpdateCursor(e->position());
	}
}

void TimelineWidget::mouseReleaseEvent(QMouseEvent *e)
{
	if (e->button() == Qt::MiddleButton)
		panning = false;
	if (e->button() == Qt::LeftButton)
		drag = Handle::None;
}

/* double click on a fade knob removes the fade */
void TimelineWidget::mouseDoubleClickEvent(QMouseEvent *e)
{
	const Handle h = HandleAt(e->position());
	switch (h) {
	case Handle::FadeIn: range.SetFadeIn(0); break;
	case Handle::FadeOut: range.SetFadeOut(0); break;
	case Handle::AudioIn: range.SetAudioIn(0); break;
	case Handle::AudioOut: range.SetAudioOut(0); break;
	default: return;
	}
	update();
	if (onRangeChanged)
		onRangeChanged(h);
}

void TimelineWidget::wheelEvent(QWheelEvent *e)
{
	const QPoint d = e->angleDelta();
	if ((e->modifiers() & Qt::ShiftModifier) || std::abs(d.x()) > std::abs(d.y()))
		view.Pan(-(d.x() ? d.x() : d.y()) * 0.5);
	else
		view.Zoom(std::pow(0.8, d.y() / 120.0), e->position().x());
	update();
	e->accept();
}
