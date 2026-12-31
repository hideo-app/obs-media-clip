// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-player.hpp"

#include <chrono>
#include <cmath>

#ifdef _WIN32
#include <windows.h>
#endif

namespace mc {

/* Pictures are handed over slightly early, with exact timestamps. */
static constexpr uint64_t kPictureLeadNs = 8000000;
/* The sound much earlier: OBS mixes blocks of 1024 samples and leaves out a
 * source that has less than that in its queue. 60 ms are needed, the rest is
 * for the timer of Windows, which can be 16 ms late. */
static constexpr uint64_t kSoundLeadNs = 80000000;
/* From the command to the first picture and sound. */
static constexpr uint64_t kStartLeadNs = 70000000;
/* Read in advance: always, and right after a picture. */
static constexpr int64_t kReadUs = 95000, kRefillUs = 125000;
/* Sound handed over can be changed from this long after now on. */
static constexpr uint64_t kCutNs = 12000000;
/* Length of the ramp where the sound is interrupted or resumed. */
static constexpr uint64_t kSoftNs = 5000000;
/* After the last sound: OBS does not play an incomplete block. */
static constexpr uint64_t kPadNs = 50000000;
/* Timestamps of the file: up to here they are taken as contiguous, then a
 * silence is added. OBS would close holes up to 70 ms, out of sync. */
static constexpr int64_t kJitterNs = 20000000, kMaxFillNs = 100000000;
static constexpr int64_t kForever = INT64_MAX;
/* Later than this (slow disk, heavy decoding): shift the clock, do not rush. */
static constexpr uint64_t kMaxLateNs = 150000000;

ClipPlayer::ClipPlayer(Callbacks callbacks) : cb(std::move(callbacks))
{
	thread = std::thread([this]() { Run(); });
}

ClipPlayer::~ClipPlayer()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		quit = true;
	}
	reader.Abort();
	cond.notify_all();
	thread.join(); /* and loopSeek with it */
}

/* ---- any thread ---------------------------------------------------------- */

void ClipPlayer::SetParams(const ClipParams &p)
{
	std::lock_guard<std::mutex> lock(mutex);
	const bool reopen = p.path != params.path || p.hwDecode != params.hwDecode;
	const bool newSound = p.soundPath != params.soundPath;
	const int64_t oldStart = start;
	params = p;
	if (reopen) {
		commands.open = true;
		starting = starting || state == PlayState::Playing;
		info = MediaInfo(); /* no longer valid */
	} else {
		ResolveRange(params, info.durationUs, start, end);
		if (start != oldStart && state != PlayState::Playing)
			commands.prime = true;
		if (newSound)
			commands.sound = true;
		commands.wake = true;
	}
	cond.notify_all();
}

ClipParams ClipPlayer::GetParams() const
{
	std::lock_guard<std::mutex> lock(mutex);
	return params;
}

void ClipPlayer::Restart()
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.stop = false;
	commands.pause.reset();
	commands.seek.reset();
	commands.restart = true;
	stopping = false;
	starting = !params.path.empty();
	cond.notify_all();
}

void ClipPlayer::SetPaused(bool paused)
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.pause = paused;
	if (!paused && state != PlayState::Playing && state != PlayState::Paused)
		starting = !params.path.empty();
	cond.notify_all();
}

void ClipPlayer::Stop()
{
	std::lock_guard<std::mutex> lock(mutex);
	StopLocked();
	cond.notify_all();
}

void ClipPlayer::StopLocked()
{
	commands.restart = false;
	commands.pause.reset();
	commands.seek.reset();
	commands.stop = true;
	starting = false;
	stopping = true;
}

void ClipPlayer::Seek(int64_t us)
{
	std::lock_guard<std::mutex> lock(mutex);
	commands.seek = std::max<int64_t>(0, us); /* only the latest one counts */
	cond.notify_all();
}

void ClipPlayer::FadeOutAndStop(int64_t durationUs)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (state != PlayState::Playing) {
		StopLocked();
	} else if (!manual && !tailStart) {
		manualAt = std::max<int64_t>(0, TimeLocked());
		manual = true;
		manualLen = std::max<int64_t>(1, durationUs);
		commands.fade = true;
	}
	cond.notify_all();
}

void ClipPlayer::SetReady(bool ready)
{
	std::lock_guard<std::mutex> lock(mutex);
	if (ready == keepReady)
		return;
	keepReady = ready;
	commands.ready = true;
	cond.notify_all();
}

ClipPlayer::Status ClipPlayer::GetStatus() const
{
	std::lock_guard<std::mutex> lock(mutex);
	Status s;
	s.state = state;
	s.positionUs = PositionLocked();
	s.startUs = state == PlayState::Playing ? RoundLocked(TimeLocked()).start : start;
	s.endUs = end;
	s.gain = GainLocked(s.positionUs);
	s.starting = starting;
	s.stopping = stopping;
	s.leaving = tailStart != 0;
	s.info = info;
	return s;
}

/* Negative just before the start. */
int64_t ClipPlayer::TimeLocked() const
{
	if (state != PlayState::Playing)
		return heldTime;
	return std::min((int64_t)(cb.now() - anchorOs) / 1000, EndTimeLocked());
}

const ClipPlayer::Round &ClipPlayer::RoundLocked(int64_t t) const
{
	static const Round none;
	for (size_t i = rounds.size(); i-- > 1;)
		if (rounds[i].at <= t)
			return rounds[i];
	return rounds.empty() ? none : rounds.front();
}

int64_t ClipPlayer::PositionLocked() const
{
	if (state != PlayState::Playing)
		return anchorPos;
	const int64_t t = TimeLocked();
	const Round &r = RoundLocked(t);
	return std::min(r.from + std::max<int64_t>(0, t - r.at), std::max(end, r.from));
}

/* When the clip ends: with its range, or before with "fade out and stop". */
int64_t ClipPlayer::EndTimeLocked() const
{
	int64_t t = kForever;
	if (!params.loop && end != kNoEnd) {
		const Round &r = RoundLocked(state == PlayState::Playing ? (int64_t)(cb.now() - anchorOs) / 1000
									 : heldTime);
		t = r.at + std::max<int64_t>(0, end - r.from);
	}
	return manual ? std::min(t, manualAt + manualLen) : t;
}

double ClipPlayer::GainLocked(int64_t pos) const
{
	const int64_t t = TimeLocked();
	double g = FadeGain(pos, RoundLocked(t).start, end, params.fadeInUs, params.fadeOutUs);
	if (manual)
		g *= std::clamp(1.0 - (double)(t - manualAt) / (double)manualLen, 0.0, 1.0);
	return g;
}

/* ---- player thread ------------------------------------------------------- */

void ClipPlayer::Run()
{
#ifdef _WIN32
	/* It mostly waits, but has to wake up on time: with a busy processor a
	 * normal thread can be 100 ms late or more, and the sound has holes. The
	 * threads of the decoders keep their normal priority. */
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
#endif
	for (;;) {
		Commands c;
		bool playing;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cond.wait(lock, [this]() { return quit || commands.Any() || state == PlayState::Playing; });
			if (quit) {
				lock.unlock();
				JoinSeek();
				return;
			}
			c = commands;
			commands = Commands();
		}
		if (c.Any())
			Handle(c);
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (!commands.restart && !commands.open && !commands.pause)
				starting = false;
			if (!commands.stop)
				stopping = false;
			playing = state == PlayState::Playing;
		}
		if (playing)
			Step();
	}
}

void ClipPlayer::Handle(const Commands &c)
{
	PlayState was;
	int64_t clipStart;
	bool ready;
	{
		std::lock_guard<std::mutex> lock(mutex);
		was = state;
		ready = keepReady;
	}
	/* silent at once, before anything slow */
	if (c.open || c.sound || c.stop || c.restart || c.seek)
		CutAudio();
	if (c.open)
		Open();
	if (!reader.IsOpen()) {
		if (!released)
			return;
		if (ready || c.restart || c.sound || c.seek || (c.pause && !*c.pause)) {
			if (!Reopen(!c.seek && !c.sound))
				return;
		} else {
			if (c.stop) {
				std::unique_lock<std::mutex> lock(mutex);
				clipStart = start;
				lock.unlock();
				SetIdle(PlayState::Stopped, clipStart);
				cb.stopped();
			}
			return;
		}
	}
	if (c.sound && !c.open)
		ChangeSound();
	{
		std::lock_guard<std::mutex> lock(mutex);
		clipStart = start;
	}

	if (c.stop) {
		SetIdle(PlayState::Stopped, clipStart);
		cb.stopped();
		PrimeIdle(clipStart);
	} else if (c.restart || (c.open && was == PlayState::Playing)) {
		StartFrom(clipStart);
	} else if ((c.prime || c.open) && was != PlayState::Paused) {
		PrimeIdle(clipStart);
	}

	bool paused = false;
	if (c.pause && *c.pause) {
		std::lock_guard<std::mutex> lock(mutex);
		if (state == PlayState::Playing && !tailStart) { /* over: nothing to pause */
			const int64_t t = std::max<int64_t>(0, TimeLocked());
			anchorPos = PositionLocked();
			heldTime = t;
			state = PlayState::Paused;
			paused = true;
		}
	}
	if (paused) {
		const std::deque<Sent> all = sent;
		CutAudio();
		sent = all; /* what was not heard comes again when resuming */
		TakeBack(OsLocked(heldTime));
		sent.clear();
	}
	if (c.fade)
		RewriteAudio();
	CheckRounds();

	if (c.seek) {
		bool playing;
		{
			std::lock_guard<std::mutex> lock(mutex);
			playing = state == PlayState::Playing;
			manual = false;
		}
		if (playing) {
			StartFrom(*c.seek);
			soften = true;
		} else {
			ShowPicture(*c.seek);
		}
	}

	if (c.pause && !*c.pause) {
		std::unique_lock<std::mutex> lock(mutex);
		if (state == PlayState::Paused) {
			if (anchorPos >= start && heldTime < EndTimeLocked()) {
				if (rounds.size() == 1)
					rounds[0].start = start;
				anchorOs = cb.now() + kStartLeadNs - (uint64_t)(heldTime * 1000);
				state = PlayState::Playing;
				lock.unlock();
				soften = true;
				cb.started();
			} else {
				lock.unlock();
				StartFrom(clipStart);
			}
		} else if (state != PlayState::Playing) {
			lock.unlock();
			StartFrom(clipStart);
		}
	}
	Release();
}

/* Closes the file if the clip neither plays nor has to be ready. */
void ClipPlayer::Release()
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (keepReady || state == PlayState::Playing || !reader.IsOpen())
			return;
	}
	ClearQueues();
	reader.Close();
	released = true;
}

/* Opens a released file as if it had never been closed. */
bool ClipPlayer::Reopen(bool prime)
{
	std::string path, soundPath, error;
	bool hw;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.path;
		soundPath = params.soundPath;
		hw = params.hwDecode;
	}
	if (!reader.Open(path, hw, soundPath, error)) {
		/* still released: the next start tries again */
		SetIdle(PlayState::Error, 0);
		cb.error(error);
		return false;
	}
	released = false;
	bool failed, paused;
	int64_t pos;
	{
		std::lock_guard<std::mutex> lock(mutex);
		failed = state == PlayState::Error;
		paused = state == PlayState::Paused;
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		if (failed) {
			state = PlayState::Stopped;
			anchorPos = start;
		}
		pos = paused ? anchorPos : start;
	}
	if (failed)
		cb.opened(reader.Info());
	if (prime) {
		Prime(pos);
		if (paused) {
			primedAt = -1;
			std::lock_guard<std::mutex> lock(mutex);
			rounds.assign(1, feed);
			manualAt -= heldTime;
			heldTime = 0;
		}
	}
	return true;
}

void ClipPlayer::Open()
{
	std::string path, soundPath;
	bool hw;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.path;
		soundPath = params.soundPath;
		hw = params.hwDecode;
		info = MediaInfo();
	}
	ClearQueues();
	reader.Close();
	released = false;
	SetIdle(PlayState::None, 0);
	cb.stopped();
	if (path.empty())
		return;

	std::string error;
	if (!reader.Open(path, hw, soundPath, error)) {
		SetIdle(PlayState::Error, 0);
		cb.error(error);
		return;
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		anchorPos = start;
		state = PlayState::Stopped;
	}
	cb.opened(reader.Info());
}

/* The clip goes on from where it is, with the other sound. */
void ClipPlayer::ChangeSound()
{
	ClearQueues();
	std::string path;
	{
		std::lock_guard<std::mutex> lock(mutex);
		path = params.soundPath;
	}
	reader.SetSound(path);

	int64_t pos;
	{
		std::lock_guard<std::mutex> lock(mutex);
		info = reader.Info();
		ResolveRange(params, info.durationUs, start, end);
		pos = state == PlayState::Playing || state == PlayState::Paused ? PositionLocked() : start;
	}
	Prime(pos);
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state == PlayState::Playing || state == PlayState::Paused) {
			manualAt -= TimeLocked();
			feed.start = RoundLocked(TimeLocked()).start;
			rounds.assign(1, feed);
			heldTime = 0;
			anchorOs = cb.now() + kStartLeadNs;
			primedAt = -1;
			soften = true;
		} else if (state == PlayState::Stopped) {
			anchorPos = pos;
		}
	}
	cb.opened(reader.Info());
}

void ClipPlayer::ClearQueues()
{
	JoinSeek();
	pictures.clear();
	sounds.clear();
	held.reset();
	fileEnd = false;
	primedAt = -1;
}

/* Reads the clip from a position, as the beginning of a new run. */
void ClipPlayer::Load(int64_t us, int64_t aheadUs)
{
	ClearQueues();
	{
		std::lock_guard<std::mutex> lock(mutex);
		feed = {0, us, start};
	}
	readTo = 0;
	feedRound++;
	lastEnd = us;
	reader.SeekExact(us);
	while (readTo < aheadUs && !fileEnd && !held && Fetch(false))
		;
}

/* Gets the clip ready so that the next start is immediate. */
void ClipPlayer::Prime(int64_t us)
{
	if (primedAt == us)
		return;
	Load(us, kRefillUs);
	primedAt = us;
}

/* The same for a clip that is not about to start, if it is worth it. */
void ClipPlayer::PrimeIdle(int64_t us)
{
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!keepReady)
			return;
	}
	Prime(us);
}

void ClipPlayer::StartFrom(int64_t us)
{
	/* not ready: what the first blocks need, the rest is read while waiting */
	if (primedAt != us)
		Load(us, 80000);
	primedAt = -1;
	volume = -1;
	refill = true;
	soften = false;
	{
		std::lock_guard<std::mutex> lock(mutex);
		manual = false;
		tailStart = 0;
		feed.start = start;
		rounds.assign(1, feed);
		heldTime = 0;
		anchorPos = us;
		anchorOs = cb.now() + kStartLeadNs;
		state = PlayState::Playing;
	}
	cb.started();
}

void ClipPlayer::ShowPicture(int64_t us)
{
	SetIdle(PlayState::Paused, us);
	if (primedAt != us)
		Load(us, 0);
	primedAt = -1;
	{
		std::lock_guard<std::mutex> lock(mutex);
		rounds.assign(1, feed);
	}
	if (!reader.Info().hasVideo)
		return;
	/* the sound that comes before the picture stays queued */
	for (int i = 0; i < 64 && pictures.empty() && !fileEnd && !held; i++)
		Fetch(false);
	if (!pictures.empty()) {
		cb.video(pictures.front().item, cb.now(), true);
		pictures.pop_front();
	}
}

void ClipPlayer::SetIdle(PlayState s, int64_t pos)
{
	std::lock_guard<std::mutex> lock(mutex);
	state = s;
	anchorPos = pos;
	heldTime = 0;
	manual = false;
	tailStart = 0;
}

/* ---- reading ------------------------------------------------------------- */

void ClipPlayer::Push(MediaItem &&item)
{
	lastEnd = std::max(lastEnd, item.isVideo ? item.pts + reader.Info().frameUs : item.EndUs());
	Queued q;
	q.at = feed.at + item.pts - feed.from;
	q.round = feedRound;
	readTo = std::max(readTo, q.at);
	auto &queue = item.isVideo ? pictures : sounds;
	q.item = std::move(item);
	queue.push_back(std::move(q));
}

bool ClipPlayer::CanFetch() const
{
	if (loopSeek.valid())
		return false;
	std::lock_guard<std::mutex> lock(mutex);
	if (state == PlayState::Playing && params.loop)
		return true;
	return held ? held->pts < end : !fileEnd;
}

/* Reads one item, or starts the next round of a loop; false at the end. */
bool ClipPlayer::Fetch(bool mayLoop)
{
	MediaItem item;
	if (held) {
		item = std::move(*held);
		held.reset();
	} else if (fileEnd || !reader.Next(item)) {
		fileEnd = true;
	}
	bool loop;
	int64_t clipEnd;
	{
		std::lock_guard<std::mutex> lock(mutex);
		loop = mayLoop && params.loop;
		if (fileEnd && end == kNoEnd) /* file of unknown duration */
			end = std::max(lastEnd, start + 1);
		clipEnd = end;
	}
	if (!fileEnd && item.pts < clipEnd) {
		Push(std::move(item));
		return true;
	}
	if (loop) {
		NextRound();
		return true;
	}
	if (!fileEnd)
		held = std::move(item); /* the end can be moved on */
	return false;
}

void ClipPlayer::NextRound()
{
	held.reset();
	fileEnd = false;
	feedRound++;
	{
		std::lock_guard<std::mutex> lock(mutex);
		feed = {feed.at + std::max<int64_t>(0, end - feed.from), start, start};
		feedEnd = end;
		rounds.push_back(feed);
		seekDone = false;
	}
	readTo = std::max(readTo, feed.at);
	loopSeek = std::async(std::launch::async, [this, us = feed.from]() {
		MediaItem item;
		reader.SeekExact(us);
		if (reader.Next(item))
			loopFirst = std::move(item);
		std::lock_guard<std::mutex> lock(mutex);
		seekDone = true;
		cond.notify_all();
	});
}

/* The reader is free again; what the loop has read is lost. */
void ClipPlayer::JoinSeek()
{
	if (loopSeek.valid())
		loopSeek.get();
	loopFirst.reset();
	std::lock_guard<std::mutex> lock(mutex);
	seekDone = false;
}

void ClipPlayer::AdoptSeek()
{
	loopSeek.get();
	{
		std::lock_guard<std::mutex> lock(mutex);
		seekDone = false;
		/* too slow: the round starts later, but whole */
		const bool sound = reader.Info().hasAudio;
		const int64_t late = (int64_t)(cb.now() + (sound ? kSoundLeadNs / 2 : 0) - OsLocked(feed.at));
		if (late > 0) {
			feed.at += (late + (sound ? (int64_t)(kStartLeadNs - kSoundLeadNs / 2) : 0)) / 1000;
			rounds.back().at = feed.at;
		}
	}
	readTo = std::max(readTo, feed.at);
	refill = true;
	if (loopFirst)
		Push(std::move(*loopFirst));
	else
		fileEnd = true;
	loopFirst.reset();
}

/* The range or the loop has changed after a further round was prepared:
 * reads again from the current position. */
void ClipPlayer::CheckRounds()
{
	int64_t t, pos;
	Round r;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (state != PlayState::Playing && state != PlayState::Paused)
			return;
		t = state == PlayState::Playing ? (int64_t)(cb.now() - anchorOs) / 1000 : heldTime;
		if (rounds.size() < 2 || rounds.back().at <= t)
			return;
		if (params.loop && rounds.back().from == start && feedEnd == end)
			return;
		r = RoundLocked(t);
		t = std::max(t, r.at);
		pos = r.from + (t - r.at);
		rounds.assign(1, r);
	}
	CutAudio();
	ClearQueues();
	feed = r;
	feedRound++;
	readTo = t;
	reader.SeekExact(pos);
	refill = true;
	soften = true;
}

/* ---- sound --------------------------------------------------------------- */

static size_t SamplesIn(uint64_t ns, int rate)
{
	return (size_t)((ns * (uint64_t)rate + 500000000) / 1000000000);
}

/* Sound handed over between two times, as it was. */
MediaItem ClipPlayer::Heard(uint64_t fromOs, uint64_t toOs) const
{
	MediaItem m;
	for (const Sent &s : sent) {
		const uint64_t a = std::max(fromOs, s.ts), b = std::min(toOs, s.EndOs());
		if (a >= b || (m.sampleRate && (m.sampleRate != s.sampleRate || m.planes.size() != s.out.size())))
			continue;
		m.sampleRate = s.sampleRate;
		m.planes.resize(s.out.size());
		const size_t size = s.out[0].size();
		const size_t i = std::min(size, SamplesIn(a - s.ts, s.sampleRate));
		const size_t j = std::min(size, SamplesIn(b - s.ts, s.sampleRate));
		for (size_t c = 0; c < s.out.size(); c++)
			m.planes[c].insert(m.planes[c].end(), s.out[c].begin() + i, s.out[c].begin() + std::max(i, j));
	}
	return m;
}

/* After the last block. */
void ClipPlayer::EmitSilence(uint64_t ns)
{
	if (sent.empty())
		return;
	Sent s;
	s.sampleRate = sent.back().sampleRate;
	s.ts = audioNext;
	s.out.assign(sent.back().out.size(), std::vector<float>(SamplesIn(ns, s.sampleRate)));
	if (s.out[0].empty())
		return;
	MediaItem m;
	m.sampleRate = s.sampleRate;
	m.planes = s.out;
	cb.audio(m, s.ts, false, 0);
	audioNext = s.EndOs();
	sent.push_back(std::move(s));
}

/* No more sound for now: lets OBS play the last block. */
void ClipPlayer::CloseAudio()
{
	if (audioOpen && audioNext > cb.now())
		EmitSilence(kPadNs);
	audioOpen = false;
	rewrite = false;
}

/* Silent from now on, whatever was handed over. */
void ClipPlayer::CutAudio()
{
	const uint64_t cut = cb.now() + kCutNs;
	if (audioNext > cut) {
		MediaItem m = Heard(cut - kSoftNs, cut);
		const size_t before = m.Samples();
		const MediaItem last = Heard(cut, cut + kSoftNs);
		if (last.Samples() && (!before || (last.sampleRate == m.sampleRate &&
						   last.planes.size() == m.planes.size()))) {
			m.sampleRate = last.sampleRate;
			m.planes.resize(last.planes.size());
			const size_t n = last.Samples();
			for (size_t c = 0; c < m.planes.size(); c++) {
				for (size_t i = 0; i < n; i++)
					m.planes[c].push_back(last.planes[c][i] * (float)(n - i) / (float)(n + 1));
				m.planes[c].resize(m.planes[c].size() + SamplesIn(kPadNs, m.sampleRate));
			}
			cb.audio(m, cut, true, before);
			audioNext = cut + (m.Samples() - before) * 1000000000ull / m.sampleRate;
		}
	} else {
		CloseAudio();
	}
	audioOpen = false;
	rewrite = false;
	sent.clear();
}

/* Puts the sound handed over from a time on back in the queue. */
void ClipPlayer::TakeBack(uint64_t fromOs)
{
	while (!sent.empty() && sent.back().EndOs() > fromOs) {
		Sent s = std::move(sent.back());
		sent.pop_back();
		const size_t size = s.raw.empty() ? 0 : s.raw[0].size();
		const size_t skip = fromOs > s.ts ? SamplesIn(fromOs - s.ts, s.sampleRate) : 0;
		if (!size)
			continue; /* silence added here */
		if (skip) {
			const double k = std::min(1.0, (double)skip / (double)s.out[0].size());
			volume = s.volume0 + (s.volume1 - s.volume0) * k;
		} else {
			volume = s.volume0;
		}
		if (skip < size) {
			for (auto &p : s.raw)
				p.erase(p.begin(), p.begin() + skip);
			const int64_t us = (int64_t)skip * 1000000 / s.sampleRate;
			Queued q;
			q.item.pts = s.pts + us;
			q.item.sampleRate = s.sampleRate;
			q.item.planes = std::move(s.raw);
			q.at = s.at + us;
			q.round = s.round;
			sounds.push_front(std::move(q));
		}
	}
}

/* Fade out and stop: hands over again, faded, what can still be replaced. The
 * fade starts from there, with no step, and ends together with the picture. */
void ClipPlayer::RewriteAudio()
{
	const uint64_t cut = cb.now() + kCutNs;
	{
		std::lock_guard<std::mutex> lock(mutex);
		soundFade = manualAt;
		if (audioOpen)
			soundFade = std::max(soundFade, (int64_t)(std::min(cut, audioNext) - anchorOs) / 1000);
	}
	if (!audioOpen || audioNext <= cut || sent.empty() || sent.front().ts > cut)
		return;
	const Sent *at = nullptr;
	for (const Sent &s : sent)
		if (s.ts <= cut && s.EndOs() > cut)
			at = &s;
	if (!at)
		return;
	/* on a sample: nothing is repeated or lost */
	const uint64_t from = at->ts + SamplesIn(cut - at->ts, at->sampleRate) * 1000000000ull / at->sampleRate;
	const Sent whole = *at; /* the part before the cut stays there to be heard */
	TakeBack(from);
	Sent s = whole;
	const size_t n = SamplesIn(from - s.ts, s.sampleRate);
	for (auto &p : s.out)
		p.resize(n);
	for (auto &p : s.raw)
		p.resize(std::min(p.size(), n));
	s.volume1 = volume;
	if (n)
		sent.push_back(std::move(s));
	audioNext = from;
	rewrite = true;
}

void ClipPlayer::EmitAudio(uint64_t now)
{
	Queued q = std::move(sounds.front());
	sounds.pop_front();
	MediaItem &item = q.item;
	const int rate = item.sampleRate;

	int64_t fadeIn, fadeOut, manEnd, clipStart, clipEnd;
	double newVolume;
	bool man;
	uint64_t due, limit;
	{
		std::lock_guard<std::mutex> lock(mutex);
		tailStart = 0; /* the end was moved on during the tail */
		if (now > OsLocked(q.at) + kMaxLateNs)
			anchorOs += now + kCutNs - OsLocked(q.at);
		fadeIn = params.SoundIn();
		fadeOut = params.SoundOut();
		man = manual;
		manEnd = manualAt + manualLen;
		clipStart = RoundLocked(q.at).start;
		clipEnd = end;
		newVolume = std::pow(10.0, params.volumeDb / 20);
		due = OsLocked(q.at);
		limit = clipEnd == kNoEnd ? UINT64_MAX : OsLocked(q.at + std::max<int64_t>(0, clipEnd - item.pts));
		if (man)
			limit = std::min(limit, OsLocked(manEnd));
	}

	uint64_t ts = due;
	bool jump = !audioOpen;
	if (audioOpen) {
		const int64_t gap = (int64_t)(due - audioNext);
		const int64_t most = q.round != audioRound ? 1500000000 / rate : kJitterNs;
		if (audioNext < now + 2000000 || gap < -kJitterNs || gap > kMaxFillNs)
			jump = true; /* OBS has run out of sound, or another place */
		else if (gap > most && !rewrite)
			EmitSilence((uint64_t)gap);
		if (!jump)
			ts = audioNext;
	}
	size_t skip = 0;
	if (jump) {
		rewrite = false;
		if (ts < now + kCutNs) { /* too late for the first part */
			skip = SamplesIn(now + kCutNs - ts, rate);
			soften = true;
			if (skip >= item.Samples())
				return;
			ts += skip * 1000000000ull / rate;
		}
	}
	audioRound = q.round;
	if (ts >= limit)
		return;
	const size_t keep = std::min(item.Samples() - skip, SamplesIn(limit - ts, rate));
	if (!keep)
		return;
	if (skip) {
		for (auto &p : item.planes)
			p.erase(p.begin(), p.begin() + skip);
		const int64_t us = (int64_t)skip * 1000000 / rate;
		item.pts += us;
		q.at += us;
	}
	if (soften)
		softFrom = ts;
	soften = false;

	Sent s;
	s.sampleRate = rate;
	s.ts = ts;
	s.at = q.at;
	s.round = q.round;
	/* a change is spread over the block: a step would click */
	s.volume0 = volume < 0 ? newVolume : volume;
	s.volume1 = volume = newVolume;
	s.out.assign(item.planes.size(), std::vector<float>(keep));
	for (size_t i = 0; i < keep; i++) {
		const int64_t us = (int64_t)i * 1000000 / rate;
		double g = FadeGain(item.pts + us, clipStart, clipEnd, fadeIn, fadeOut);
		if (man)
			g *= std::clamp((double)(manEnd - q.at - us) / (double)std::max<int64_t>(1, manEnd - soundFade),
					0.0, 1.0);
		g *= s.volume0 + (s.volume1 - s.volume0) * (double)(i + 1) / (double)keep;
		const uint64_t os = ts + i * 1000000000ull / rate;
		if (softFrom && os < softFrom + kSoftNs)
			g *= (double)(os - softFrom) / (double)kSoftNs;
		for (size_t c = 0; c < item.planes.size(); c++)
			s.out[c][i] = g == 1.0 ? item.planes[c][i] : item.planes[c][i] * (float)g;
	}
	if (s.EndOs() > softFrom + kSoftNs)
		softFrom = 0;
	s.pts = item.pts;
	s.raw = std::move(item.planes);

	MediaItem m;
	size_t before = 0;
	if (rewrite) {
		m = Heard(ts - kSoftNs, ts);
		if (m.sampleRate != rate || m.planes.size() != s.out.size())
			m = MediaItem();
		before = m.Samples();
	}
	m.sampleRate = rate;
	m.planes.resize(s.out.size());
	for (size_t c = 0; c < s.out.size(); c++)
		m.planes[c].insert(m.planes[c].end(), s.out[c].begin(), s.out[c].end());
	cb.audio(m, ts, jump || rewrite, before);
	rewrite = false;
	audioOpen = true;
	audioNext = s.EndOs();
	if (jump)
		sent.clear();
	while (!sent.empty() && sent.front().EndOs() + 2 * kSoftNs < now)
		sent.pop_front();
	sent.push_back(std::move(s));
}

/* ---- playing ------------------------------------------------------------- */

/* false when a command arrives first, or the loop has gone back */
bool ClipPlayer::WaitUntil(uint64_t os)
{
	std::unique_lock<std::mutex> lock(mutex);
	for (;;) {
		if (quit || commands.Any() || seekDone)
			return false;
		const uint64_t now = cb.now();
		if (now >= os)
			return true;
		cond.wait_for(lock, std::chrono::nanoseconds(std::min<uint64_t>(os - now, 1000000000)));
	}
}

void ClipPlayer::EmitVideo(uint64_t now)
{
	uint64_t ts;
	{
		std::lock_guard<std::mutex> lock(mutex);
		tailStart = 0; /* the end was moved on during the tail */
		ts = OsLocked(pictures.front().at);
		if (now > ts + kMaxLateNs) {
			anchorOs += now - ts;
			ts = now;
		}
	}
	cb.video(pictures.front().item, ts, false);
	pictures.pop_front();
	refill = true;
}

/* Does what is due, or reads something, or waits. */
void ClipPlayer::Step()
{
	bool adopt;
	{
		std::lock_guard<std::mutex> lock(mutex);
		adopt = seekDone;
	}
	if (adopt)
		AdoptSeek();
	const bool canFetch = CanFetch();

	const uint64_t now = cb.now();
	int64_t t, clipEnd;
	uint64_t os0;
	{
		std::lock_guard<std::mutex> lock(mutex);
		t = (int64_t)(now - anchorOs) / 1000;
		while (rounds.size() > 1 && rounds[1].at <= t)
			rounds.pop_front();
		clipEnd = EndTimeLocked();
		os0 = anchorOs;
	}
	auto os = [os0](int64_t at) { return os0 + (uint64_t)(at * 1000); };

	uint64_t next = UINT64_MAX;
	const bool sound = !sounds.empty() && sounds.front().at < clipEnd;
	const bool picture = !pictures.empty() && pictures.front().at < clipEnd;
	if (sound) {
		next = os(sounds.front().at) - kSoundLeadNs;
		if (now >= next)
			return EmitAudio(now);
	}
	if (picture) {
		const uint64_t due = os(pictures.front().at) - kPictureLeadNs;
		if (now >= due)
			return EmitVideo(now);
		next = std::min(next, due);
	}
	const bool more = canFetch && readTo < clipEnd;
	if (more) {
		if (readTo < t + (refill ? kRefillUs : kReadUs)) {
			Fetch(true);
			return;
		}
		next = std::min(next, os(readTo - kReadUs));
	}
	refill = false;
	/* the sound is over, or stops for a while */
	if (audioOpen && !sound && !loopSeek.valid() && (!more || os(readTo) > audioNext)) {
		const uint64_t due = audioNext - kPadNs * 4 / 5;
		if (now >= due)
			return CloseAudio();
		next = std::min(next, due);
	}
	if (!sound && !picture && !more && clipEnd != kForever) {
		if (now >= os(clipEnd))
			return Finish(os(clipEnd));
		next = std::min(next, os(clipEnd));
	}
	WaitUntil(next);
}

void ClipPlayer::Finish(uint64_t endOs)
{
	int64_t clipStart;
	uint64_t tailEnd = 0;
	/* the end was moved back, or a very short fade */
	if (audioOpen && audioNext > endOs + 2000000)
		CutAudio();
	else
		CloseAudio();
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (params.tailUs > 0 && info.hasVideo) {
			if (!tailStart)
				tailStart = cb.now();
			tailEnd = tailStart + (uint64_t)params.tailUs * 1000;
		} else {
			tailStart = 0;
		}
		clipStart = start;
	}
	if (tailEnd && !WaitUntil(tailEnd))
		return; /* a command: back here after it, if it changes nothing */
	{
		/* keep "manual": the faded picture must not come back */
		std::lock_guard<std::mutex> lock(mutex);
		anchorPos = PositionLocked();
		heldTime = TimeLocked();
		state = PlayState::Ended;
		tailStart = 0;
	}
	cb.ended();
	PrimeIdle(clipStart);
	Release();
}

} // namespace mc
