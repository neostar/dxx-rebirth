/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#pragma once

#include <SDL_mixer.h>
#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "common/sdl/audio_gains.h"
#include "common/sdl/dxx-sdl.h"
#include "common/sdl/sdl_deleter.h"
#include "common/sdl/sdl_properties.h"

namespace dcx::sdl {

using mix_mixer_ptr = sdl_unique_ptr<MIX_Mixer, MIX_DestroyMixer>;
using mix_audio_ptr = sdl_unique_ptr<MIX_Audio, MIX_DestroyAudio>;
using mix_track_ptr = sdl_unique_ptr<MIX_Track, MIX_DestroyTrack>;
using audio_stream_ptr = sdl_unique_ptr<SDL_AudioStream, SDL_DestroyAudioStream>;

/* SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, whose definition is a C cast. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
inline constexpr SDL_AudioDeviceID default_playback_device{SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK};
#pragma GCC diagnostic pop

/* As many tracks as the SDL2 build has channels (digi_mixer.cpp). */
inline constexpr std::size_t effect_track_count{64};
inline constexpr const char *effect_tag{"sfx"};
inline constexpr const char *voice_tag{"voice"};
inline constexpr const char *music_tag{"music"};
/* The music's share of the player's music volume while a voice plays.  The
 * SDL2 build ducks differently (titles.cpp): it sets the music to an absolute
 * Mix_VolumeMusic(MIX_MAX_VOLUME / 2) whatever the player's volume, holds it
 * until briefing_audio_stop, and then restores MIX_MAX_VOLUME, not the
 * player's volume.  The SDL3 build halves the player's volume while the voice
 * track plays and restores it when the voice ends (docs/agents/sdl-audio.md
 * area 5).
 */
inline constexpr float music_duck_gain{0.5f};
/* How far the movie's audio may run ahead of the mix.  The video is paced by
 * the wall clock and the audio by the device, so a slow device lets the
 * queue grow; the SDL2 build drops what its ring of 64 buffers cannot hold
 * (d2x-rebirth/libmve/mvelib.h), some 4 s of D2's segments.
 */
inline constexpr unsigned movie_audio_lead_seconds{4};

/* The movie track's gain, -1 dB.  D2's movies peak just below full scale at
 * 22050 Hz, and SDL's conversion to the device's rate overshoots it by up to
 * 0.15 dB; the headroom keeps that from clipping.
 */
inline constexpr float movie_gain{0.891f};

/* What put_movie did with the audio: queued it, dropped it because the queue
 * holds movie_audio_lead_seconds, or failed (SDL_GetError; no movie open).
 */
enum class movie_audio_put : uint8_t
{
	queued,
	full,
	failed,
};

/* "name: F32 2 ch 48000 Hz", what the game logs of a device at open and on
 * each SDL_EVENT_AUDIO_DEVICE_* event (docs/agents/sdl-audio.md area 3).
 */
[[nodiscard]]
inline std::string audio_device_text(const char *const name, const SDL_AudioSpec &spec)
{
	std::string text{name != nullptr ? name : "(unnamed)"};
	text += ": ";
	text += SDL_GetAudioFormatName(spec.format);
	text += ' ';
	text += std::to_string(spec.channels);
	text += " ch ";
	text += std::to_string(spec.freq);
	text += " Hz";
	return text;
}

/* The sound effects, the briefing voice, the music and the movie audio of the
 * SDL3 build, on one SDL3_mixer mixer: 64 effect tracks tagged "sfx", two
 * voice tracks tagged "voice", one music track tagged "music" and one
 * untagged movie track (docs/agents/sdl-audio.md areas 4, 5, 6 and 7).  The
 * movie calls act at once, not at the commit: the movie player is their only
 * caller and its track has no other state to agree with.
 *
 * The game thread calls everything here; SDL_mixer's mixing thread reads
 * only SDL_mixer's own state.  A call queues a command, and commit_frame,
 * once per frame, hands the frame's commands to the mixer: first
 * MIX_SetTrackAudio for each start (and a new song), outside the mixer lock,
 * then one batch under MIX_LockMixer holding only track calls (play, stop,
 * stereo, gain, loops, playing), so the mix sees a frame's changes at one
 * sample frame.
 * MIX_SetTrackAudio goes only to a track that is not playing, which keeps
 * the track's decoder and input state out of the mix.  SDL_mixer's mix loop
 * holds each track's lock while it reads it (3.2.6, SDL_mixer.c:582-621,
 * upstream 4aab76ed760c), inside the mixer lock, so the lock order is mixer
 * then track: the order of this batch, and MIX_SetTrackAudio outside it
 * takes the track lock alone.  The one path in SDL_mixer from a track lock
 * to the mixer lock is a fire-and-forget track stopping (TrackStopped,
 * :222-240): no MIX_PlayAudio here.  A track whose stop is queued is not
 * reused until the commit has stopped it, a new voice goes to the voice
 * track that is not playing, and a start that would still find its track
 * playing is dropped.  Whether a track still plays is polled in that batch
 * (MIX_TrackPlaying), not reported by a callback on the mixing thread; so
 * is a song's end, which take_music_ended reports on the game thread.  The
 * music track's gain is the player's music volume, halved while a voice
 * plays (not the SDL2 build's absolute duck; see music_duck_gain).
 *
 * The mixer is a device's (MIX_CreateMixerDevice) in the game and a
 * generated one (MIX_CreateMixer, pulled by MIX_Generate) in the tests.
 */
class effect_mixer
{
  public:
	using track_index = uint8_t;
	/* Takes the mixer; with tracks it could not create, usable() is false
	 * and every call does nothing.
	 */
	explicit effect_mixer(mix_mixer_ptr m) : mixer_{std::move(m)}
	{
		usable_ = set_up();
	}
	[[nodiscard]]
	bool usable() const
	{
		return usable_;
	}
	/* The SDL call that left the mixer unusable, for the message beside
	 * SDL_GetError; nullptr while usable.
	 */
	[[nodiscard]]
	const char *failed_call() const
	{
		return failed_call_;
	}
	[[nodiscard]]
	MIX_Mixer *mixer() const
	{
		return mixer_.get();
	}
	/* Track i, when there is one. */
	[[nodiscard]]
	static constexpr std::optional<track_index> track_of(const std::size_t i)
	{
		if (i >= effect_track_count)
			return std::nullopt;
		return static_cast<track_index>(i);
	}
	/* Whether the next start may take t: neither playing nor stopped in
	 * this frame.
	 */
	[[nodiscard]]
	bool available(const track_index t) const
	{
		return t < effect_track_count && !playing_.test(t) && !stopping_.test(t);
	}
	/* Starts audio on track t at gains, looping forever or once, in place of
	 * what t plays (the sound a new one steals the track from).  A looping
	 * sound with a loop range (frames of audio, digi_loop_points) plays from
	 * its start, then within the range.
	 */
	void start_on(const track_index t, MIX_Audio *const audio, const stereo_gains gains,
	              const bool looping, const std::optional<digi_loop_range> loop = std::nullopt)
	{
		if (!usable_ || audio == nullptr || t >= effect_track_count)
			return;
		if (playing_.test(t) || stopping_.test(t))
			stealing_.set(t);
		playing_.set(t);
		queue_.push_back({.kind = command_kind::play,
		                  .track = t,
		                  .audio = audio,
		                  .gains = gains,
		                  .looping = looping,
		                  .loop = loop});
	}
	void set_gains(const track_index t, const stereo_gains gains)
	{
		if (usable_ && t < effect_track_count)
			queue_.push_back({.kind = command_kind::stereo, .track = t, .gains = gains});
	}
	void stop(const track_index t)
	{
		if (!usable_ || t >= effect_track_count || !playing_.test(t))
			return;
		playing_.reset(t);
		stopping_.set(t);
		queue_.push_back({.kind = command_kind::stop, .track = t});
	}
	/* Stops every track, the voice too, at once, as Mix_HaltChannel(-1)
	 * does: it commits, so a blocking stretch with no commit (a level load)
	 * does not keep a looping effect playing.
	 */
	void stop_all()
	{
		if (!usable_)
			return;
		for (std::size_t i{0}; i < effect_track_count; ++i)
			stop(static_cast<track_index>(i));
		stop_voice();
		commit_frame();
	}
	/* The gain of every track, effects and voice (the digi volume). */
	void set_volume(const float gain)
	{
		if (usable_)
			queue_.push_back({.kind = command_kind::volume, .gain = gain});
	}
	/* Whether the game started t and it has not ended, as of the last
	 * commit_frame.
	 */
	[[nodiscard]]
	bool playing(const track_index t) const
	{
		return t < effect_track_count && playing_.test(t);
	}
	/* Plays audio once, at unit stereo gains, on the voice track the
	 * playing voice is not on, and stops that one in the same batch; the
	 * mixer keeps the audio until another voice replaces it.
	 */
	void play_voice(mix_audio_ptr audio)
	{
		if (!usable_ || !audio)
			return;
		/* An earlier voice of this frame never plays: the new one takes
		 * its track, which the frame has not given audio yet.
		 */
		if (std::erase_if(queue_,
		                  [](const command &c) { return c.kind == command_kind::voice_play; }) == 0)
		{
			queue_.push_back({.kind = command_kind::voice_stop, .track = voice_});
			voice_ = static_cast<track_index>(voice_ ^ 1u);
		}
		voice_audio_[voice_] = std::move(audio);
		voice_playing_ = true;
		queue_.push_back({.kind = command_kind::voice_play,
		                  .track = voice_,
		                  .audio = voice_audio_[voice_].get()});
	}
	void stop_voice()
	{
		if (!usable_)
			return;
		voice_playing_ = false;
		queue_.push_back({.kind = command_kind::voice_stop, .track = voice_});
	}
	[[nodiscard]]
	bool voice_playing() const
	{
		return voice_playing_;
	}
	/* Plays audio as the song, looping forever or once, in place of the
	 * one playing; the mixer keeps the audio until the next song.
	 */
	void play_music(mix_audio_ptr audio, const bool looping)
	{
		if (!usable_ || !audio)
			return;
		music_audio_ = std::move(audio);
		music_looping_ = looping;
		music_start_ = true;
		music_paused_ = false;
		/* An end or failure stop_all's commit saw (a level load runs no
		 * frame) was the old song's.
		 */
		music_ended_ = false;
		music_failed_.reset();
	}
	void stop_music()
	{
		if (!usable_)
			return;
		music_start_ = false;
		music_playing_ = false;
		music_paused_ = false;
		music_ended_ = false;
		queue_.push_back({.kind = command_kind::music_stop});
	}
	void pause_music()
	{
		if (!usable_ || !(music_playing_ || music_start_))
			return;
		music_paused_ = true;
		queue_.push_back({.kind = command_kind::music_pause});
	}
	void resume_music()
	{
		if (!usable_ || !music_paused_)
			return;
		music_paused_ = false;
		queue_.push_back({.kind = command_kind::music_resume});
	}
	[[nodiscard]]
	bool music_paused() const
	{
		return music_paused_;
	}
	/* The music's gain before ducking (the music volume). */
	void set_music_volume(const float gain)
	{
		music_volume_ = gain;
	}
	/* Whether a song plays (or is paused), as of the last commit_frame. */
	[[nodiscard]]
	bool music_playing() const
	{
		return music_playing_ || music_start_;
	}
	/* True once after a one-shot song ended by itself, at the commit that
	 * saw it end.
	 */
	[[nodiscard]]
	bool take_music_ended()
	{
		return std::exchange(music_ended_, false);
	}
	/* SDL's error, once, when the last commit could not start the song:
	 * SDL3_mixer starts a decoder only then (FluidSynth parses the SoundFont
	 * in MIX_SetTrackAudio), after the load succeeded.
	 */
	[[nodiscard]]
	std::optional<std::string> take_music_failed()
	{
		return std::exchange(music_failed_, std::nullopt);
	}
	/* Opens the movie's audio, in place of an open one: a stream of source's
	 * format on the movie track, which plays whatever is put into it as it
	 * comes and waits, not stops, while there is nothing.  False, with
	 * SDL_GetError set, when SDL could not.
	 */
	[[nodiscard]]
	bool open_movie(const SDL_AudioSpec &source)
	{
		if (!usable_)
			return false;
		close_movie();
		movie_stream_.reset(SDL_CreateAudioStream(&source, &source));
		const sdl_properties options;
		SDL_SetBooleanProperty(options.get(), MIX_PROP_PLAY_HALT_WHEN_EXHAUSTED_BOOLEAN, false);
		if (!movie_stream_ || !MIX_SetTrackAudioStream(movie_.get(), movie_stream_.get()) ||
		    !MIX_PlayTrack(movie_.get(), options.get()))
		{
			close_movie();
			return false;
		}
		movie_queue_limit_ =
		    static_cast<std::size_t>(source.freq) *
		    static_cast<std::size_t>(SDL_AUDIO_BYTESIZE(static_cast<unsigned>(source.format))) *
		    static_cast<std::size_t>(source.channels) * movie_audio_lead_seconds;
		return true;
	}
	/* Appends whole frames of the open movie's format to what it plays. */
	[[nodiscard]]
	movie_audio_put put_movie(const std::span<const std::byte> audio)
	{
		if (!movie_stream_)
			return movie_audio_put::failed;
		const auto queued{SDL_GetAudioStreamQueued(movie_stream_.get())};
		if (queued < 0)
			return movie_audio_put::failed;
		if (static_cast<std::size_t>(queued) + audio.size() > movie_queue_limit_)
			return movie_audio_put::full;
		if (!SDL_PutAudioStreamData(movie_stream_.get(), audio.data(),
		                            static_cast<int>(audio.size())))
			return movie_audio_put::failed;
		return movie_audio_put::queued;
	}
	/* Stops the movie's audio at once and drops what is queued. */
	void close_movie()
	{
		if (!movie_stream_)
			return;
		/* The track lets go of the stream before it is destroyed. */
		MIX_StopTrack(movie_.get(), 0);
		MIX_SetTrackAudioStream(movie_.get(), nullptr);
		movie_stream_.reset();
	}
	/* Hands the queued commands to the mixer, as described above. */
	void commit_frame()
	{
		if (!usable_)
			return;
		MIX_Mixer *const m{mixer_.get()};
		MIX_Track *const music{music_.get()};
		if (music_start_)
		{
			/* A song replaces the playing one: stop it in its own short
			 * batch, so the new audio goes to a track that is not playing.
			 * No test shows this stop missing: MIX_Generate mixes on the
			 * caller's thread, so a test never runs a mix between here and
			 * MIX_SetTrackAudio, and on the device's mixing thread the
			 * difference is at most one device buffer of the old song
			 * mixed from the new song's decoder state.
			 */
			if (MIX_TrackPlaying(music) || MIX_TrackPaused(music))
			{
				MIX_LockMixer(m);
				MIX_StopTrack(music, 0);
				MIX_UnlockMixer(m);
			}
			if (!MIX_SetTrackAudio(music, music_audio_.get()))
			{
				music_start_ = false;
				music_playing_ = false;
				music_failed_ = SDL_GetError();
			}
		}
		if (stealing_.any())
		{
			/* A stolen track stops in its own short batch, as a song
			 * replacing another does, so that the new sound's audio goes to
			 * a track that is not playing.
			 */
			MIX_LockMixer(m);
			for (std::size_t i{0}; i < effect_track_count; ++i)
				if (stealing_.test(i))
					MIX_StopTrack(tracks_[i].get(), 0);
			MIX_UnlockMixer(m);
			stealing_.reset();
		}
		for (auto &c : queue_)
			if (c.kind == command_kind::play || c.kind == command_kind::voice_play)
			{
				MIX_Track *const t{c.kind == command_kind::play ? tracks_[c.track].get()
				                                                : voices_[c.track].get()};
				/* Only the game starts a track, so one not playing now stays
				 * so until the batch plays it.  Not playing keeps the decoder
				 * and input state out of the mix.
				 */
				if (MIX_TrackPlaying(t) || !MIX_SetTrackAudio(t, c.audio))
					c.audio = nullptr;
			}
		MIX_LockMixer(m);
		for (const auto &c : queue_)
			apply(m, c);
		if (std::exchange(music_start_, false))
		{
			MIX_PlayTrack(music, 0);
			MIX_SetTrackLoops(music, music_looping_ ? -1 : 0);
			music_playing_ = true;
			if (music_paused_)
				MIX_PauseTrack(music);
		}
		for (std::size_t i{0}; i < effect_track_count; ++i)
			if (playing_.test(i) && !MIX_TrackPlaying(tracks_[i].get()))
				playing_.reset(i);
		if (voice_playing_ && !MIX_TrackPlaying(voices_[voice_].get()))
			voice_playing_ = false;
		if (music_playing_ && !music_paused_ && !MIX_TrackPlaying(music))
		{
			music_playing_ = false;
			music_ended_ = true;
		}
		const float music_gain{voice_playing_ ? music_volume_ * music_duck_gain : music_volume_};
		if (music_gain != music_gain_)
		{
			MIX_SetTrackGain(music, music_gain);
			music_gain_ = music_gain;
		}
		MIX_UnlockMixer(m);
		queue_.clear();
		stopping_.reset();
	}

  private:
	bool set_up()
	{
		if (!mixer_)
			return fail("MIX_CreateMixer");
		for (auto &t : tracks_)
			if (!add_track(t, effect_tag))
				return false;
		for (auto &v : voices_)
			if (!add_track(v, voice_tag))
				return false;
		if (!add_track(music_, music_tag))
			return false;
		/* No tag: no volume of the game's reaches the movie, and stop_all
		 * leaves it.
		 */
		movie_.reset(MIX_CreateTrack(mixer_.get()));
		if (!movie_)
			return fail("MIX_CreateTrack");
		return MIX_SetTrackGain(movie_.get(), movie_gain) ? true : fail("MIX_SetTrackGain");
	}
	bool add_track(mix_track_ptr &t, const char *const tag)
	{
		t.reset(MIX_CreateTrack(mixer_.get()));
		if (!t)
			return fail("MIX_CreateTrack");
		if (!MIX_TagTrack(t.get(), tag))
			return fail("MIX_TagTrack");
		return true;
	}
	bool fail(const char *const call)
	{
		failed_call_ = call;
		return false;
	}
	enum class command_kind : uint8_t
	{
		play,
		stop,
		stereo,
		volume,
		voice_play,
		voice_stop,
		music_stop,
		music_pause,
		music_resume,
	};
	struct command
	{
		command_kind kind;
		track_index track{0};
		MIX_Audio *audio{nullptr};
		stereo_gains gains{};
		bool looping{false};
		float gain{0};
		std::optional<digi_loop_range> loop{};
	};
	static void set_stereo(MIX_Track *const t, const stereo_gains g)
	{
		const MIX_StereoGains gains{.left = g.left, .right = g.right};
		MIX_SetTrackStereo(t, &gains);
	}
	void apply(MIX_Mixer *const m, const command &c)
	{
		switch (c.kind)
		{
		case command_kind::play: {
			if (c.audio == nullptr)
				break;
			MIX_Track *const t{tracks_[c.track].get()};
			set_stereo(t, c.gains);
			if (c.looping && c.loop)
			{
				const sdl_properties options;
				SDL_SetNumberProperty(options.get(), MIX_PROP_PLAY_LOOPS_NUMBER, -1);
				SDL_SetNumberProperty(options.get(), MIX_PROP_PLAY_MAX_FRAME_NUMBER,
				                      static_cast<Sint64>(c.loop->end));
				SDL_SetNumberProperty(options.get(), MIX_PROP_PLAY_LOOP_START_FRAME_NUMBER,
				                      static_cast<Sint64>(c.loop->begin));
				MIX_PlayTrack(t, options.get());
			}
			else
				MIX_PlayTrack(t, 0);
			/* After the play, which sets the loop count from its options. */
			MIX_SetTrackLoops(t, c.looping ? -1 : 0);
			break;
		}
		case command_kind::stop:
			MIX_StopTrack(tracks_[c.track].get(), 0);
			break;
		case command_kind::stereo:
			set_stereo(tracks_[c.track].get(), c.gains);
			break;
		case command_kind::volume:
			MIX_SetTagGain(m, effect_tag, c.gain);
			MIX_SetTagGain(m, voice_tag, c.gain * voice_gain);
			break;
		case command_kind::voice_play:
			if (c.audio != nullptr)
				MIX_PlayTrack(voices_[c.track].get(), 0);
			break;
		case command_kind::voice_stop:
			MIX_StopTrack(voices_[c.track].get(), 0);
			break;
		case command_kind::music_stop:
			MIX_StopTrack(music_.get(), 0);
			break;
		case command_kind::music_pause:
			MIX_PauseTrack(music_.get());
			break;
		case command_kind::music_resume:
			MIX_ResumeTrack(music_.get());
			break;
		}
	}
	/* Declared first, destroyed last: the tracks go before their mixer. */
	mix_mixer_ptr mixer_;
	std::array<mix_audio_ptr, 2> voice_audio_{};
	mix_audio_ptr music_audio_;
	/* Before its track: destroyed after it. */
	audio_stream_ptr movie_stream_;
	std::array<mix_track_ptr, effect_track_count> tracks_{};
	std::array<mix_track_ptr, 2> voices_{};
	mix_track_ptr music_;
	mix_track_ptr movie_;
	std::size_t movie_queue_limit_{0};
	std::vector<command> queue_;
	std::bitset<effect_track_count> playing_;
	/* Tracks whose stop the next commit applies. */
	std::bitset<effect_track_count> stopping_;
	/* Tracks a new sound takes while they play, stopped first at commit. */
	std::bitset<effect_track_count> stealing_;
	/* The voice track of the last voice. */
	track_index voice_{0};
	bool voice_playing_{false};
	float music_volume_{1.0f};
	/* The music track's gain as last set; SDL_mixer starts a track at 1. */
	float music_gain_{1.0f};
	/* A song to start at the next commit. */
	bool music_start_{false};
	bool music_looping_{false};
	bool music_playing_{false};
	bool music_paused_{false};
	bool music_ended_{false};
	/* Why the last song could not start, until taken. */
	std::optional<std::string> music_failed_;
	const char *failed_call_{nullptr};
	bool usable_{false};
};

}
