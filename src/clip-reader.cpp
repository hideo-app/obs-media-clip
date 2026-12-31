// SPDX-License-Identifier: MIT
// Media Clip - OBS Studio plugin
// Copyright (C) 2026 Gabriele C.

#include "clip-reader.hpp"

namespace mc {

bool ClipReader::Open(const std::string &path, bool hwDecode, const std::string &soundPath, std::string &error)
{
	Close();
	if (!media.Open(path, hwDecode, false, error))
		return false;
	SetSound(soundPath);
	return true;
}

void ClipReader::SetSound(const std::string &soundPath)
{
	mediaIn = Input();
	soundIn = Input();
	info = media.Info();
	useMedia = true;
	sound.Close();
	if (!soundPath.empty() && sound.Open(soundPath, false, true, info.soundError)) {
		useMedia = info.hasVideo;
		if (!useMedia)
			info = sound.Info();
		info.hasAudio = true;
	}
	media.SetAudioEnabled(!sound.IsOpen());
}

void ClipReader::Close()
{
	mediaIn = Input();
	soundIn = Input();
	media.Close();
	sound.Close();
	useMedia = false;
	info = MediaInfo();
}

bool ClipReader::SeekExact(int64_t us)
{
	mediaIn = Input();
	soundIn = Input();
	const bool s = sound.IsOpen() && sound.SeekExact(us);
	return useMedia ? media.SeekExact(us) : s;
}

bool ClipReader::Next(MediaItem &out)
{
	const bool m = useMedia && mediaIn.Peek(media);
	/* nothing else tells the end of a file of unknown length */
	if (useMedia && !m && info.durationUs <= 0)
		return false;
	const bool s = sound.IsOpen() && soundIn.Peek(sound);
	if (!m && !s)
		return false;
	Input &in = m && (!s || mediaIn.item.pts <= soundIn.item.pts) ? mediaIn : soundIn;
	out = std::move(in.item);
	in = Input();
	return true;
}

} // namespace mc
