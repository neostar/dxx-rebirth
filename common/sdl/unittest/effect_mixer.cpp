/*
 * This file is part of the DXX-Rebirth project <https://github.com/dxx-rebirth/dxx-rebirth/>.
 * It is copyright by its individual contributors, as recorded in the
 * project's Git history.  See COPYING.txt at the top level for license
 * terms and a link to the Git history.
 */

#include "common/sdl/effect_mixer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#define BOOST_TEST_DYN_LINK
#define BOOST_TEST_MODULE Rebirth effect mixer
#include <boost/test/unit_test.hpp>

/* The seam: SDL3_mixer's own generated mixer (MIX_CreateMixer), pulled with
 * MIX_Generate, stands in for the device the game opens; no driver, pacing
 * or file (docs/agents/sdl-audio.md area 8).  The effects are synthetic: a
 * constant U8 level, which SDL turns into a constant float.
 */
namespace {

using ::dcx::sdl::effect_mixer;
using ::dcx::sdl::stereo_gains;

constexpr int mix_rate{22050};
/* U8 0xc0 is (0xc0 - 0x80) / 0x80 = 0.5 as float. */
constexpr uint8_t effect_level{0xc0};
constexpr float effect_value{0.5f};
constexpr stereo_gains unit{.left = 1.0f, .right = 1.0f};

struct mixer_init
{
	mixer_init()
	{
		if (!MIX_Init())
			throw std::runtime_error{std::string{"MIX_Init failed: "} + SDL_GetError()};
	}
	~mixer_init()
	{
		MIX_Quit();
	}
	mixer_init(const mixer_init &) = delete;
	mixer_init &operator=(const mixer_init &) = delete;
	mixer_init(mixer_init &&) = delete;
	mixer_init &operator=(mixer_init &&) = delete;
};

effect_mixer make_mixer(const int rate = mix_rate)
{
	const SDL_AudioSpec spec{.format = SDL_AUDIO_F32, .channels = 2, .freq = rate};
	return effect_mixer{::dcx::sdl::mix_mixer_ptr{MIX_CreateMixer(&spec)}};
}

/* frames of the effect level, U8 mono at rate. */
::dcx::sdl::mix_audio_ptr make_effect(MIX_Mixer *const m, const std::size_t frames,
                                      const int rate = mix_rate)
{
	const std::vector<uint8_t> data(frames, effect_level);
	const SDL_AudioSpec spec{.format = SDL_AUDIO_U8, .channels = 1, .freq = rate};
	return ::dcx::sdl::mix_audio_ptr{MIX_LoadRawAudio(m, data.data(), data.size(), &spec)};
}

struct side_means
{
	float left;
	float right;
};

/* Generates frames of stereo output, silence after the tracks end, and
 * returns them interleaved.
 */
std::vector<float> generate(MIX_Mixer *const m, const std::size_t frames)
{
	std::vector<float> out(frames * 2);
	const auto bytes{static_cast<int>(out.size() * sizeof(float))};
	BOOST_REQUIRE(MIX_Generate(m, out.data(), bytes) >= 0);
	return out;
}

side_means means(const std::span<const float> out)
{
	double left{0}, right{0};
	for (std::size_t i{0}; i + 1 < out.size(); i += 2)
	{
		left += out[i];
		right += out[i + 1];
	}
	const auto frames{static_cast<double>(out.size()) / 2.0};
	return {.left = static_cast<float>(left / frames), .right = static_cast<float>(right / frames)};
}

bool near(const float a, const float b)
{
	return std::fabs(a - b) < 1e-4f;
}

/* The movie's audio: S16 stereo at mix_rate, a different constant level on
 * each side.
 */
constexpr SDL_AudioSpec movie_spec{.format = SDL_AUDIO_S16, .channels = 2, .freq = mix_rate};
constexpr float movie_left{0.5f * ::dcx::sdl::movie_gain};
constexpr float movie_right{-0.25f * ::dcx::sdl::movie_gain};

std::vector<int16_t> movie_samples(const std::size_t frames, const int16_t left = 0x4000,
                                   const int16_t right = -0x2000)
{
	std::vector<int16_t> data(frames * 2);
	for (std::size_t i{0}; i < data.size(); i += 2)
	{
		data[i] = left;
		data[i + 1] = right;
	}
	return data;
}

::dcx::sdl::movie_audio_put put(effect_mixer &mixer, const std::vector<int16_t> &data)
{
	return mixer.put_movie(std::as_bytes(std::span{data}));
}

/* Starts audio as the game would on the first of the first max_tracks
 * tracks that available() offers; none when there is none.
 */
std::optional<effect_mixer::track_index> start_free(effect_mixer &mixer, MIX_Audio *const audio,
                                                    const stereo_gains gains, const bool looping,
                                                    const std::size_t max_tracks)
{
	for (std::size_t i{0}; i < std::min(max_tracks, ::dcx::sdl::effect_track_count); ++i)
		if (const auto t{static_cast<effect_mixer::track_index>(i)}; mixer.available(t))
		{
			mixer.start_on(t, audio, gains, looping);
			return t;
		}
	return std::nullopt;
}

}

BOOST_GLOBAL_FIXTURE(mixer_init);

/* Test that an effect plays at the stereo gains the game computed: the
 * centre at full level per side, hard left silent on the right.
 */
BOOST_AUTO_TEST_CASE(effect_plays_at_its_stereo_gains)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.usable());
	const auto effect{make_effect(mixer.mixer(), 4096)};
	BOOST_REQUIRE(effect);
	const auto centre{::dcx::sdl::effect_gains(0x10000, 0x7fff)};
	BOOST_REQUIRE(start_free(mixer, effect.get(), centre, false, 64).has_value());
	mixer.commit_frame();
	const auto m{means(generate(mixer.mixer(), 1024))};
	BOOST_TEST(near(m.left, effect_value * centre.left));
	BOOST_TEST(near(m.right, effect_value * centre.right));
	const auto left{
	    start_free(mixer, effect.get(), ::dcx::sdl::effect_gains(0x10000, 0), false, 64)};
	BOOST_REQUIRE(left.has_value());
	mixer.stop(0);
	mixer.commit_frame();
	const auto l{means(generate(mixer.mixer(), 1024))};
	BOOST_TEST(near(l.left, effect_value));
	BOOST_TEST(near(l.right, 0.0f));
}

/* Test that queued commands reach the mix only at the frame's commit. */
BOOST_AUTO_TEST_CASE(commands_take_effect_at_the_commit)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 4096)};
	BOOST_REQUIRE(start_free(mixer, effect.get(), unit, false, 64).has_value());
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
}

/* Test that a stopped effect is silent and no longer playing, and that a
 * new gain reaches a playing one.
 */
BOOST_AUTO_TEST_CASE(stop_silences_and_set_gains_changes_the_level)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 8192)};
	const auto t{start_free(mixer, effect.get(), unit, true, 64)};
	BOOST_REQUIRE(t.has_value());
	mixer.commit_frame();
	mixer.set_gains(t.value(), {.left = 0.25f, .right = 0.75f});
	mixer.commit_frame();
	const auto g{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(g.left, 0.25f * effect_value));
	BOOST_TEST(near(g.right, 0.75f * effect_value));
	mixer.stop(t.value());
	BOOST_TEST(!mixer.playing(t.value()));
	mixer.commit_frame();
	const auto s{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(s.left, 0.0f));
	BOOST_TEST(near(s.right, 0.0f));
}

/* Test that an effect started in the frame another one stops plays its own
 * samples, alone: the stopped track, still playing until the commit, is not
 * given the new audio (sdl-audio.md area 4), as after a kill-and-restart in
 * digi_sync_sounds().
 */
BOOST_AUTO_TEST_CASE(a_stopped_track_is_not_reused_in_its_frame)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 8192)};
	const auto old{start_free(mixer, effect.get(), {.left = 1.0f, .right = 0.0f}, true, 64)};
	BOOST_REQUIRE(old.has_value());
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	mixer.stop(old.value());
	const auto restarted{start_free(mixer, effect.get(), {.left = 0.0f, .right = 1.0f}, true, 64)};
	BOOST_REQUIRE(restarted.has_value());
	mixer.commit_frame();
	const auto m{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(m.left, 0.0f));
	BOOST_TEST(near(m.right, effect_value));
	BOOST_TEST(mixer.playing(restarted.value()));
}

/* Test that stop_all silences a looping effect at once, without waiting for
 * a commit that a blocking stretch (a level load) would hold back.
 */
BOOST_AUTO_TEST_CASE(stop_all_silences_at_once)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 8192)};
	const auto t{start_free(mixer, effect.get(), unit, true, 64)};
	BOOST_REQUIRE(t.has_value());
	mixer.commit_frame();
	mixer.stop_all();
	const auto m{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(m.left, 0.0f));
	BOOST_TEST(near(m.right, 0.0f));
	BOOST_TEST(!mixer.playing(t.value()));
}

/* Test that a one-shot effect ends after its length and the game sees it end
 * at the next commit, while a looping one plays on past its length.
 */
BOOST_AUTO_TEST_CASE(one_shot_ends_and_looping_plays_on)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 1000)};
	const auto once{start_free(mixer, effect.get(), {.left = 1.0f, .right = 0.0f}, false, 64)};
	const auto loop{start_free(mixer, effect.get(), {.left = 0.0f, .right = 1.0f}, true, 64)};
	BOOST_REQUIRE(once.has_value());
	BOOST_REQUIRE(loop.has_value());
	BOOST_TEST(once.value() != loop.value());
	mixer.commit_frame();
	const auto out{generate(mixer.mixer(), 4000)};
	const auto tail{means(std::span{out}.subspan(std::size_t{2} * 3000))};
	BOOST_TEST(near(tail.left, 0.0f));
	BOOST_TEST(near(tail.right, effect_value));
	mixer.commit_frame();
	BOOST_TEST(!mixer.playing(once.value()));
	BOOST_TEST(mixer.playing(loop.value()));
}

/* Test that the volume scales every effect track and the voice, the voice
 * also by the effects gain, which the effects carry in their samples.
 */
BOOST_AUTO_TEST_CASE(volume_scales_effects_and_voice)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 8192)};
	mixer.set_volume(::dcx::sdl::effect_volume_gain(0x8000));
	BOOST_REQUIRE(
	    start_free(mixer, effect.get(), {.left = 1.0f, .right = 0.0f}, true, 64).has_value());
	mixer.play_voice(make_effect(mixer.mixer(), 8192));
	mixer.commit_frame();
	BOOST_TEST(mixer.voice_playing());
	const auto m{means(generate(mixer.mixer(), 512))};
	/* Effect left alone at 0.5; the voice at 3/32 of that on both sides. */
	BOOST_TEST(near(m.left, 0.5f * effect_value + 0.5f * effect_value * 3 / 32));
	BOOST_TEST(near(m.right, 0.5f * effect_value * 3 / 32));
	mixer.stop_voice();
	mixer.commit_frame();
	BOOST_TEST(!mixer.voice_playing());
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).right, 0.0f));
}

/* Test that a voice started while another plays replaces it: the new
 * voice's samples alone, whether it comes on its own or after stop_voice in
 * the same frame, as each briefing page does (titles.cpp).
 */
BOOST_AUTO_TEST_CASE(a_new_voice_replaces_the_playing_one)
{
	auto mixer{make_mixer()};
	mixer.play_voice(make_effect(mixer.mixer(), 8192));
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	mixer.play_voice(make_effect(mixer.mixer(), 8192));
	mixer.commit_frame();
	const auto m{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(m.left, effect_value));
	BOOST_TEST(near(m.right, effect_value));
	mixer.stop_voice();
	mixer.play_voice(make_effect(mixer.mixer(), 8192));
	mixer.commit_frame();
	BOOST_TEST(mixer.voice_playing());
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
}

/* Test that an effect starts only on a track not playing, among the first
 * max_tracks of the 64, and none when all play.
 */
BOOST_AUTO_TEST_CASE(tracks_run_out_at_the_limit)
{
	auto mixer{make_mixer()};
	const auto effect{make_effect(mixer.mixer(), 64)};
	for (std::size_t i{0}; i < 8; ++i)
		BOOST_TEST(start_free(mixer, effect.get(), unit, true, 8).value() == i);
	BOOST_TEST(!start_free(mixer, effect.get(), unit, true, 8).has_value());
	mixer.stop(3);
	/* Its stop reaches the mixer only at the commit. */
	BOOST_TEST(!start_free(mixer, effect.get(), unit, true, 8).has_value());
	mixer.commit_frame();
	BOOST_TEST(start_free(mixer, effect.get(), unit, true, 8).value() == 3);
	for (std::size_t i{8}; i < ::dcx::sdl::effect_track_count; ++i)
		BOOST_TEST(start_free(mixer, effect.get(), unit, true, 1000).has_value());
	BOOST_TEST(!start_free(mixer, effect.get(), unit, true, 1000).has_value());
}

/* Test that an effect at the sounds' own 11025 Hz keeps its duration when
 * the mixer runs at a device rate: SDL resamples it once (area 2).
 */
BOOST_AUTO_TEST_CASE(effect_keeps_its_duration_at_the_device_rate)
{
	auto mixer{make_mixer(48000)};
	const auto effect{make_effect(mixer.mixer(), 11025 / 4, 11025)};
	BOOST_REQUIRE(
	    start_free(mixer, effect.get(), {.left = 1.0f, .right = 0.0f}, false, 64).has_value());
	mixer.commit_frame();
	const auto out{generate(mixer.mixer(), 24000)};
	std::size_t sounding{0};
	for (std::size_t i{0}; i < out.size(); i += 2)
		if (out[i] > effect_value / 2)
			++sounding;
	/* A quarter second: 12000 frames, give or take the resampler's edges. */
	BOOST_TEST(sounding > 11900u);
	BOOST_TEST(sounding < 12100u);
}

/* Test the game and the mix on two threads, as on a device: the game thread
 * starts, pans and stops effects and commits each frame while a second
 * thread pulls the mix.  ThreadSanitizer runs it in the nightly tier's tsan
 * step (nightly.sh); here it checks the mix ran and the game state is sane.
 */
BOOST_AUTO_TEST_CASE(game_and_mix_threads_share_only_the_batch)
{
	auto mixer{make_mixer(48000)};
	const auto effect{make_effect(mixer.mixer(), 2000, 11025)};
	std::atomic<bool> done{false};
	std::atomic<unsigned> pulls{0};
	MIX_Mixer *const m{mixer.mixer()};
	std::thread mix{[m, &done, &pulls] {
		std::vector<float> out(std::size_t{1024} * 2);
		const auto bytes{static_cast<int>(out.size() * sizeof(float))};
		while (!done.load())
			if (MIX_Generate(m, out.data(), bytes) >= 0)
				pulls.fetch_add(1);
	}};
	/* Start with the mix running: on a loaded machine every frame below could
	 * otherwise be over before its thread's first turn. */
	const auto deadline{std::chrono::steady_clock::now() + std::chrono::seconds{60}};
	while (pulls.load() == 0u && std::chrono::steady_clock::now() < deadline)
		std::this_thread::yield();
	const auto segment{movie_samples(256)};
	for (unsigned frame{0}; frame < 400; ++frame)
	{
		/* The movie calls act at once, beside the mixing thread. */
		if (frame % 20 == 0)
			BOOST_REQUIRE(mixer.open_movie(movie_spec));
		if (frame % 3 == 0 && frame % 20 < 15)
			BOOST_TEST((put(mixer, segment) == ::dcx::sdl::movie_audio_put::queued));
		if (frame % 40 == 15)
			mixer.close_movie();
		const auto t{start_free(mixer, effect.get(),
		                        ::dcx::sdl::effect_gains(0x8000, static_cast<int32_t>(frame * 160)),
		                        frame % 3 == 0, 64)};
		if (t.has_value() && frame % 5 == 0)
			mixer.set_gains(t.value(), unit);
		if (frame % 7 == 0)
			mixer.stop(static_cast<effect_mixer::track_index>(frame % 64));
		if (frame % 50 == 0)
			mixer.set_volume(frame % 100 == 0 ? 0.5f : 1.0f);
		mixer.commit_frame();
		std::this_thread::yield();
	}
	mixer.stop_all();
	mixer.commit_frame();
	done.store(true);
	mix.join();
	BOOST_TEST(pulls.load() > 0u);
	for (std::size_t i{0}; i < ::dcx::sdl::effect_track_count; ++i)
		BOOST_TEST(!mixer.playing(static_cast<effect_mixer::track_index>(i)));
}

/* Test that music plays at its volume and a looping song plays on past its
 * end, while a one-shot song ends and the game learns it once.
 */
BOOST_AUTO_TEST_CASE(music_plays_at_its_volume_and_loops)
{
	auto mixer{make_mixer()};
	mixer.set_music_volume(0.5f);
	mixer.play_music(make_effect(mixer.mixer(), 1000), true);
	mixer.commit_frame();
	BOOST_TEST(mixer.music_playing());
	const auto out{generate(mixer.mixer(), 4000)};
	BOOST_TEST(
	    near(means(std::span{out}.subspan(std::size_t{2} * 3000)).left, 0.5f * effect_value));
	mixer.commit_frame();
	BOOST_TEST(!mixer.take_music_ended());
	mixer.play_music(make_effect(mixer.mixer(), 1000), false);
	mixer.commit_frame();
	const auto once{generate(mixer.mixer(), 4000)};
	BOOST_TEST(near(means(std::span{once}.subspan(std::size_t{2} * 3000)).left, 0.0f));
	mixer.commit_frame();
	BOOST_TEST(!mixer.music_playing());
	BOOST_TEST(mixer.take_music_ended());
	BOOST_TEST(!mixer.take_music_ended());
}

/* Test that stop_music silences the song without reporting an end, and that
 * pause and resume hold and continue it; stop_all leaves the music alone,
 * as Mix_HaltChannel(-1) does.
 */
BOOST_AUTO_TEST_CASE(music_stops_pauses_and_resumes)
{
	auto mixer{make_mixer()};
	mixer.play_music(make_effect(mixer.mixer(), 1000), true);
	mixer.commit_frame();
	mixer.stop_all();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	mixer.pause_music();
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	mixer.commit_frame();
	BOOST_TEST(!mixer.take_music_ended());
	mixer.resume_music();
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	mixer.stop_music();
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	BOOST_TEST(!mixer.music_playing());
	BOOST_TEST(!mixer.take_music_ended());
}

/* Test that the music drops to half while the voice plays and comes back
 * when it ends, as the SDL2 build halves it during a briefing voice
 * (titles.cpp).
 */
BOOST_AUTO_TEST_CASE(music_ducks_while_the_voice_plays)
{
	auto mixer{make_mixer()};
	mixer.play_music(make_effect(mixer.mixer(), 1000), true);
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	/* A silent voice (U8 0x80), so only the music's level shows. */
	const std::vector<uint8_t> quiet(2000, 0x80);
	const SDL_AudioSpec spec{.format = SDL_AUDIO_U8, .channels = 1, .freq = mix_rate};
	mixer.play_voice(::dcx::sdl::mix_audio_ptr{
	    MIX_LoadRawAudio(mixer.mixer(), quiet.data(), quiet.size(), &spec)});
	mixer.commit_frame();
	BOOST_TEST(
	    near(means(generate(mixer.mixer(), 512)).left, ::dcx::sdl::music_duck_gain * effect_value));
	generate(mixer.mixer(), 2000);
	mixer.commit_frame();
	BOOST_TEST(!mixer.voice_playing());
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
}

/* Test that a song paused in the frame it starts in stays silent until
 * resumed, and that its end is not reported while it is held.
 */
BOOST_AUTO_TEST_CASE(music_paused_at_its_start_stays_paused)
{
	auto mixer{make_mixer()};
	mixer.play_music(make_effect(mixer.mixer(), 1000), false);
	mixer.pause_music();
	mixer.commit_frame();
	BOOST_TEST(mixer.music_paused());
	BOOST_TEST(near(means(generate(mixer.mixer(), 2000)).left, 0.0f));
	mixer.commit_frame();
	BOOST_TEST(!mixer.take_music_ended());
	mixer.resume_music();
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
}

/* Test that a mixer left unusable names the SDL call that failed: no mixer
 * is MIX_CreateMixer's.
 */
BOOST_AUTO_TEST_CASE(an_unusable_mixer_names_the_failed_call)
{
	const effect_mixer none{::dcx::sdl::mix_mixer_ptr{}};
	BOOST_TEST(std::string{none.failed_call()} == "MIX_CreateMixer");
	const auto fine{make_mixer()};
	BOOST_TEST(fine.failed_call() == nullptr);
}

/* Test that a song's end seen by stop_all's commit, with no frame to take
 * it (a level load), is not reported against the next song, nor after
 * stop_music.
 */
BOOST_AUTO_TEST_CASE(an_end_seen_by_stop_all_is_not_reported_later)
{
	auto mixer{make_mixer()};
	mixer.play_music(make_effect(mixer.mixer(), 1000), false);
	mixer.commit_frame();
	generate(mixer.mixer(), 2000);
	mixer.stop_all();
	mixer.play_music(make_effect(mixer.mixer(), 1000), false);
	mixer.commit_frame();
	BOOST_TEST(mixer.music_playing());
	BOOST_TEST(!mixer.take_music_ended());
	generate(mixer.mixer(), 2000);
	mixer.stop_all();
	mixer.stop_music();
	mixer.commit_frame();
	BOOST_TEST(!mixer.take_music_ended());
}

namespace {

/* Mono U8 audio at mix_rate holding data. */
::dcx::sdl::mix_audio_ptr make_audio(MIX_Mixer *const m, const std::vector<uint8_t> &data)
{
	const SDL_AudioSpec spec{.format = SDL_AUDIO_U8, .channels = 1, .freq = mix_rate};
	return ::dcx::sdl::mix_audio_ptr{MIX_LoadRawAudio(m, data.data(), data.size(), &spec)};
}

}

/* Test that a sound started on a playing track takes it over at that
 * frame's commit: the stolen sound stops and the new one plays alone.
 */
BOOST_AUTO_TEST_CASE(start_on_a_playing_track_replaces_its_sound)
{
	auto mixer{make_mixer()};
	const auto old_sound{make_effect(mixer.mixer(), 8192)};
	/* U8 0xa0 is 0.25 as float. */
	const auto new_sound{make_audio(mixer.mixer(), std::vector<uint8_t>(8192, 0xa0))};
	mixer.start_on(5, old_sound.get(), unit, false);
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, effect_value));
	BOOST_REQUIRE(!mixer.available(5));
	mixer.start_on(5, new_sound.get(), unit, false);
	mixer.commit_frame();
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.25f));
	BOOST_TEST(mixer.playing(5));
}

/* Test that a looping sound with loop points plays from its start, then
 * only between its loop points.
 */
BOOST_AUTO_TEST_CASE(loop_points_replay_only_the_loop)
{
	auto mixer{make_mixer()};
	constexpr std::size_t part{1024};
	/* The head at 0.5, the loop at 0.25, a tail at 0.75 never played. */
	std::vector<uint8_t> data(part, effect_level);
	data.resize(2 * part, 0xa0);
	data.resize(3 * part, 0xe0);
	const auto sound{make_audio(mixer.mixer(), data)};
	mixer.start_on(0, sound.get(), unit, true, ::dcx::digi_loop_range{part, 2 * part});
	mixer.commit_frame();
	const auto first{generate(mixer.mixer(), 2 * part)};
	BOOST_TEST(near(means(std::span{first}.first(part * 2)).left, effect_value));
	BOOST_TEST(near(means(std::span{first}.subspan(part * 2)).left, 0.25f));
	for (int pass{0}; pass < 3; ++pass)
		BOOST_TEST(near(means(generate(mixer.mixer(), part)).left, 0.25f));
}

/* Test that a loop range's end is exclusive, as the other backends play it:
 * on a ramp of distinct frames, after the head the output repeats exactly
 * frames begin..end-1, so MIX_PROP_PLAY_MAX_FRAME_NUMBER is the first frame
 * not played.
 */
BOOST_AUTO_TEST_CASE(loop_range_end_is_exclusive)
{
	auto mixer{make_mixer()};
	constexpr std::size_t begin{8}, end{40}, length{64};
	std::vector<uint8_t> ramp(length);
	for (std::size_t i{0}; i < length; ++i)
		ramp[i] = static_cast<uint8_t>(0x80 + 2 * i);
	const auto sound{make_audio(mixer.mixer(), ramp)};
	mixer.start_on(0, sound.get(), unit, true, ::dcx::digi_loop_range{begin, end});
	mixer.commit_frame();
	constexpr std::size_t frames{end + 3 * (end - begin)};
	const auto out{generate(mixer.mixer(), frames)};
	const auto expected{[&ramp](const std::size_t f) {
		const std::size_t i{f < end ? f : begin + (f - end) % (end - begin)};
		return (static_cast<float>(ramp[i]) - 128.0f) / 128.0f;
	}};
	std::size_t mismatches{0};
	for (std::size_t f{0}; f < frames; ++f)
		if (!near(out[2 * f], expected(f)))
			++mismatches;
	BOOST_TEST(mismatches == 0u);
}

/* Test that only the 64 tracks convert to a track index. */
BOOST_AUTO_TEST_CASE(only_the_tracks_have_an_index)
{
	BOOST_TEST(effect_mixer::track_of(63).value() == 63);
	BOOST_TEST(!effect_mixer::track_of(::dcx::sdl::effect_track_count).has_value());
}

/* Test that the movie plays its stream as given: neither the digi volume,
 * which the effects' and voice's tags carry, nor stop_all, which stops them,
 * reaches its track.
 */
BOOST_AUTO_TEST_CASE(movie_audio_is_outside_the_effects_volume_and_stop_all)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	BOOST_REQUIRE((put(mixer, movie_samples(4096)) == ::dcx::sdl::movie_audio_put::queued));
	mixer.set_volume(0.25f);
	mixer.commit_frame();
	mixer.stop_all();
	const auto m{means(generate(mixer.mixer(), 1024))};
	BOOST_TEST(near(m.left, movie_left));
	BOOST_TEST(near(m.right, movie_right));
}

/* Test that a full-scale movie at D2's 22050 Hz stays below full scale once
 * it is converted to the mixer's rate.
 */
BOOST_AUTO_TEST_CASE(a_full_scale_movie_does_not_clip)
{
	constexpr int rate{22050};
	constexpr std::size_t frames{4096};
	std::vector<int16_t> data(frames * 2);
	for (std::size_t i{0}; i < frames; ++i)
	{
		const auto phase{2 * std::numbers::pi * 3000 * static_cast<double>(i) / rate};
		data[2 * i] = data[2 * i + 1] = static_cast<int16_t>(std::lround(32767 * std::sin(phase)));
	}
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie({.format = SDL_AUDIO_S16, .channels = 2, .freq = rate}));
	BOOST_REQUIRE((put(mixer, data) == ::dcx::sdl::movie_audio_put::queued));
	float peak{0};
	for (const auto v : generate(mixer.mixer(), frames))
		peak = std::max(peak, std::fabs(v));
	BOOST_TEST(peak > 0.8f);
	BOOST_TEST(peak < 0.95f);
}

/* Test that a movie whose stream runs dry, before the first put too, plays
 * what is put afterwards.
 */
BOOST_AUTO_TEST_CASE(movie_audio_survives_an_underrun)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	put(mixer, movie_samples(512));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, movie_left));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	put(mixer, movie_samples(512));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, movie_left));
}

/* Test that closing the movie drops what was queued at once, and that the
 * next movie plays only its own audio.
 */
BOOST_AUTO_TEST_CASE(closing_the_movie_silences_it_at_once)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	put(mixer, movie_samples(4096));
	BOOST_TEST(near(means(generate(mixer.mixer(), 256)).left, movie_left));
	mixer.close_movie();
	const auto closed{means(generate(mixer.mixer(), 512))};
	BOOST_TEST(near(closed.left, 0.0f));
	BOOST_TEST(near(closed.right, 0.0f));
	BOOST_TEST((put(mixer, movie_samples(512)) == ::dcx::sdl::movie_audio_put::failed));
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
	put(mixer, movie_samples(512, 0x2000));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.25f * ::dcx::sdl::movie_gain));
}

/* Test that opening a movie over an open one drops the old one's queue and
 * plays the new one.
 */
BOOST_AUTO_TEST_CASE(opening_over_an_open_movie_replaces_it)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	put(mixer, movie_samples(4096));
	BOOST_TEST(near(means(generate(mixer.mixer(), 256)).left, movie_left));
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	put(mixer, movie_samples(512, 0x2000));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.25f * ::dcx::sdl::movie_gain));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
}

/* Test that a movie whose format SDL rejects does not open, takes no audio,
 * and leaves nothing of the movie before it playing.
 */
BOOST_AUTO_TEST_CASE(a_movie_sdl_rejects_does_not_open)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	put(mixer, movie_samples(4096));
	BOOST_TEST(!mixer.open_movie({.format = SDL_AUDIO_S16, .channels = 2, .freq = 0}));
	BOOST_TEST((put(mixer, movie_samples(512)) == ::dcx::sdl::movie_audio_put::failed));
	BOOST_TEST(near(means(generate(mixer.mixer(), 512)).left, 0.0f));
}

/* Test that the movie's audio cannot run further ahead than
 * movie_audio_lead_seconds, and may again once the mix has read some of it.
 */
BOOST_AUTO_TEST_CASE(movie_audio_lead_is_bounded)
{
	auto mixer{make_mixer()};
	BOOST_REQUIRE(mixer.open_movie(movie_spec));
	const auto second{movie_samples(mix_rate)};
	for (unsigned i{0}; i < ::dcx::sdl::movie_audio_lead_seconds; ++i)
		BOOST_TEST((put(mixer, second) == ::dcx::sdl::movie_audio_put::queued));
	BOOST_TEST((put(mixer, second) == ::dcx::sdl::movie_audio_put::full));
	generate(mixer.mixer(), mix_rate + 1024);
	BOOST_TEST((put(mixer, second) == ::dcx::sdl::movie_audio_put::queued));
}

/* Test that a U8 mono movie at its own rate plays on both sides and keeps
 * its duration on a mixer at another rate.
 */
BOOST_AUTO_TEST_CASE(movie_audio_is_converted_to_the_device_format)
{
	auto mixer{make_mixer(mix_rate * 2)};
	BOOST_REQUIRE(mixer.open_movie({.format = SDL_AUDIO_U8, .channels = 1, .freq = mix_rate}));
	const std::vector<uint8_t> data(2000, effect_level);
	BOOST_REQUIRE(
	    (mixer.put_movie(std::as_bytes(std::span{data})) == ::dcx::sdl::movie_audio_put::queued));
	const auto out{generate(mixer.mixer(), 8000)};
	constexpr float level{effect_value * ::dcx::sdl::movie_gain};
	std::size_t left{0}, right{0};
	for (std::size_t i{0}; i < out.size(); i += 2)
	{
		left += std::fabs(out[i] - level) < 0.01f;
		right += std::fabs(out[i + 1] - level) < 0.01f;
	}
	/* 4000 frames, less what the resampler holds back and rings on at the
	 * edges.
	 */
	BOOST_TEST(left > 3800u);
	BOOST_TEST(left <= 4000u);
	BOOST_TEST(left == right);
}

/* Test that the mix of a movie does not depend on how its audio is split into
 * puts: the track resamples it to the device rate, and the resampler's state
 * has to carry across the MVE segments, which arrive as the mix reads.
 */
BOOST_AUTO_TEST_CASE(movie_audio_is_resampled_across_segments)
{
	constexpr int device_rate{48000};
	constexpr std::size_t pulls{80}, pull_frames{512};
	/* How many source frames the puts stay ahead of the mix. */
	constexpr std::size_t ahead{2048};
	std::vector<int16_t> input(std::size_t{mix_rate} * 2);
	for (std::size_t i{0}; i < input.size(); ++i)
		input[i] = static_cast<int16_t>(((i * 977u) % 60001u) - 30000);

	const auto mix{[&input](const bool split) {
		auto mixer{make_mixer(device_rate)};
		BOOST_REQUIRE(mixer.open_movie(movie_spec));
		const auto frames{input.size() / 2};
		std::size_t put_frames{0}, segment{1};
		std::vector<float> out;
		for (std::size_t i{0}; i < pulls; ++i)
		{
			const auto wanted{split ? (i + 1) * pull_frames * mix_rate / device_rate + ahead
			                        : frames};
			while (put_frames < std::min(wanted, frames))
			{
				const auto count{std::min(split ? segment : frames, frames - put_frames)};
				BOOST_REQUIRE((mixer.put_movie(std::as_bytes(
				                   std::span{input}.subspan(put_frames * 2, count * 2))) ==
				               ::dcx::sdl::movie_audio_put::queued));
				put_frames += count;
				segment = (segment * 17 + 31) % 1471 + 1;
			}
			const auto pulled{generate(mixer.mixer(), pull_frames)};
			out.insert(out.end(), pulled.begin(), pulled.end());
		}
		return out;
	}};
	const auto whole{mix(false)};
	BOOST_TEST(means(whole).left != 0.0f);
	BOOST_TEST(whole == mix(true), boost::test_tools::per_element());
}
