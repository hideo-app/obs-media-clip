// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.
//
// Plays the selected range of a file in real time on its own thread. Does not
// depend on OBS: pictures and sound are handed over through callbacks.

#pragma once

#include "clip-params.hpp"
#include "clip-reader.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <thread>

namespace mc {

enum class PlayState { None, Playing, Paused, Stopped, Ended, Error };

class ClipPlayer {
public:
	/* All called from the player thread, without locks held. */
	struct Callbacks {
		std::function<uint64_t()> now; /* ns, same clock as the timestamps */
		/* still: picture to hold, the clip is not playing */
		std::function<void(const MediaItem &, uint64_t ts, bool still)> video;
		/* faded, with the volume. Handed over well in advance; with "jump"
		 * it replaces whatever was handed over from ts on, otherwise it
		 * follows the previous block. The first "before" samples come
		 * before ts and are not to be heard: they only prepare what
		 * processes the sound. */
		std::function<void(const MediaItem &, uint64_t ts, bool jump, size_t before)> audio;
		std::function<void(const MediaInfo &)> opened; /* also after a new sound file */
		std::function<void(const std::string &)> error;
		std::function<void()> started;
		std::function<void()> stopped;
		std::function<void()> ended;
	};

	explicit ClipPlayer(Callbacks callbacks);
	~ClipPlayer();
	ClipPlayer(const ClipPlayer &) = delete;
	ClipPlayer &operator=(const ClipPlayer &) = delete;

	/* Volume, fades, end and loop change on the fly, a new start point from the next
	 * start on; a new file restarts the clip if it is playing, a new sound
	 * file does not. */
	void SetParams(const ClipParams &p);
	ClipParams GetParams() const;
	void Restart();
	void SetPaused(bool paused);
	void Stop();
	/* Shows the picture at a file position; keeps playing if it was. */
	void Seek(int64_t us);
	void FadeOutAndStop(int64_t durationUs);
	/* Ready (default): the next start is immediate, at the cost of an open
	 * decoder. Otherwise the file is closed whenever the clip is not playing,
	 * and opened again when needed; state, position and info stay. */
	void SetReady(bool ready);

	struct Status {
		PlayState state = PlayState::None;
		int64_t positionUs = 0; /* in the file */
		int64_t startUs = 0;
		int64_t endUs = 0; /* kNoEnd if unknown */
		double gain = 1.0;
		bool starting = false; /* told to play, not playing yet: opening the file */
		bool stopping = false; /* told to stop, not done yet */
		bool leaving = false;  /* playing the tail */
		MediaInfo info;
	};
	Status GetStatus() const;

private:
	struct Commands {
		bool open = false;
		bool sound = false; /* other sound file */
		bool prime = false; /* start point changed while idle */
		bool restart = false;
		bool stop = false;
		bool wake = false;
		bool ready = false; /* SetReady() called */
		bool fade = false;  /* FadeOutAndStop() called */
		std::optional<bool> pause;
		std::optional<int64_t> seek;
		bool Any() const { return open || sound || prime || restart || stop || wake || ready || fade || pause || seek; }
	};

	/* Time "t": us played since the start or the last seek, without pauses.
	 * It goes on through the rounds of a loop. */
	struct Round {
		int64_t at = 0;    /* t of its beginning */
		int64_t from = 0;  /* file position there */
		int64_t start = 0; /* start point of the clip, for the fades */
	};
	struct Queued {
		MediaItem item;
		int64_t at = 0; /* t */
		unsigned round = 0;
	};
	struct Sent {
		std::vector<std::vector<float>> raw; /* as read; none: silence added here */
		int64_t pts = 0;
		std::vector<std::vector<float>> out;
		int sampleRate = 0;
		int64_t at = 0;
		unsigned round = 0;
		uint64_t ts = 0;
		double volume0 = 1, volume1 = 1;
		uint64_t EndOs() const { return ts + out[0].size() * 1000000000ull / sampleRate; }
	};

	void Run();
	void Handle(const Commands &c);
	void Step();
	void Open();
	void ChangeSound();
	bool Reopen(bool prime);
	void Release();
	void PrimeIdle(int64_t us);
	void Load(int64_t us, int64_t aheadUs);
	void Prime(int64_t us);
	void StartFrom(int64_t us);
	void ShowPicture(int64_t us);
	void Finish(uint64_t endOs);
	bool WaitUntil(uint64_t os);
	bool CanFetch() const;
	bool Fetch(bool mayLoop);
	void Push(MediaItem &&item);
	void NextRound();
	void JoinSeek();
	void AdoptSeek();
	void CheckRounds();
	void ClearQueues();
	void EmitVideo(uint64_t now);
	void EmitAudio(uint64_t now);
	void EmitSilence(uint64_t ns);
	void CloseAudio();
	void CutAudio();
	void TakeBack(uint64_t fromOs);
	void RewriteAudio();
	MediaItem Heard(uint64_t fromOs, uint64_t toOs) const;

	uint64_t OsLocked(int64_t t) const { return anchorOs + (uint64_t)(t * 1000); }
	int64_t TimeLocked() const;
	const Round &RoundLocked(int64_t t) const;
	int64_t EndTimeLocked() const;
	int64_t PositionLocked() const;
	void StopLocked();
	double GainLocked(int64_t pos) const;
	void SetIdle(PlayState s, int64_t pos);

	const Callbacks cb;

	mutable std::mutex mutex;
	std::condition_variable cond;
	Commands commands;
	ClipParams params;
	MediaInfo info;
	int64_t start = 0, end = kNoEnd;
	PlayState state = PlayState::None;
	uint64_t anchorOs = 0;    /* playing: when t is 0 */
	std::deque<Round> rounds; /* the one being played and those already prepared */
	int64_t heldTime = 0;     /* not playing: t */
	int64_t anchorPos = 0;    /* not playing: file position */
	bool manual = false;      /* fade out and stop */
	int64_t manualAt = 0, manualLen = 1;
	uint64_t tailStart = 0; /* playing the tail since then */
	bool starting = false, stopping = false;
	bool keepReady = true;
	bool seekDone = false; /* see loopSeek */
	bool quit = false;

	/* player thread only */
	ClipReader reader;
	std::deque<Queued> pictures, sounds;
	std::optional<MediaItem> held; /* read, but after the end */
	bool fileEnd = false;
	Round feed;             /* being read */
	unsigned feedRound = 0; /* its number */
	int64_t feedEnd = 0;    /* clip range when a further round was prepared */
	int64_t readTo = 0;     /* t up to which everything has been read */
	bool refill = false;    /* a picture has just gone: best moment to decode */
	int64_t primedAt = -1;  /* the queues hold the clip from this position */
	int64_t lastEnd = 0;

	/* A loop goes back to its start while its last moments are still being
	 * played. Nobody else uses the reader until JoinSeek(). */
	std::optional<MediaItem> loopFirst;
	std::future<void> loopSeek;

	/* sound handed over */
	std::deque<Sent> sent;   /* what is still to be heard */
	bool audioOpen = false;  /* the next block follows the previous one */
	uint64_t audioNext = 0;  /* its end */
	unsigned audioRound = 0;
	bool rewrite = false;    /* the next block replaces what follows audioNext */
	bool soften = false;     /* the next block starts in the middle of the sound */
	uint64_t softFrom = 0;
	int64_t soundFade = 0;   /* t from which "fade out and stop" lowers the sound */
	double volume = -1; /* in use; negative: none yet */
	bool released = false; /* closed by Release() */

	std::thread thread;
};

} // namespace mc
