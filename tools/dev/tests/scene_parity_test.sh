#!/usr/bin/env bash
# tools/dev/scene-parity.sh with stand-ins for what build.sh makes: a stub
# game that writes a frame hash log and a trace (the fill values of its
# frames), and stub rtrace and rtrace-gpu programs that draw those frames.
# r1.sh, run.sh, compare-backends.sh and FLIP are the real ones.  The real
# scenes need the licensed data and are not part of the tests.
# Single quotes hold scripts expanded by the shells they are written for.
# shellcheck disable=SC2016
source "$(dirname "$0")/lib.sh"

# The stub game.  The trace holds $SP_FILLS (default "100 100"), a fill
# value a frame, and the frame hash log a line a frame, $SP_LOG_FRAMES
# lines when set.  SP_STOPPED=1 says the recording ended early, SP_HANG=1
# waits after writing its pid.
stub_game='#!/usr/bin/env bash
# The harness strings the scripts look for: DXX_DBG_HIDDEN DXX_DBG_TRACE
echo "${DXX_DBG_INPUT_SCRIPT##*/} sound=${NO_WINDOW_SOUND-unset} renderer=${R1_RENDERER-unset}" >> "@BIN@/games"
echo "DXX_DBG_TRACE: frames $DXX_DBG_TRACE_FRAMES to $DXX_DBG_TRACE" >&2
[[ -z ${SP_STOPPED-} ]] || echo "DXX_DBG_TRACE: recording ended: a resize" >&2
echo "${SP_FILLS-100 100}" > "$DXX_DBG_TRACE"
if [[ -n ${SP_HANG-} ]]; then
	echo $$ > "@BIN@/pid"
	while :; do sleep 0.2; done
fi
fills=(${SP_FILLS-100 100})
frames()
{
	for ((i = 0; i < ${SP_LOG_FRAMES:-${#fills[@]}}; i++)); do
		printf "%d 640x480 0000000000000001\n" "$i"
	done
}
if [[ -n ${DXX_DBG_INPUT_SCRIPT-} ]]; then
	s=${DXX_DBG_INPUT_SCRIPT##*/}
	{ echo "# scene ${s%.txt}"; frames; } > "$DXX_DBG_FRAMEHASH"
	exit 0
fi
trap "exit 0" TERM
{ echo "# demo playback d"; frames; echo "# no demo"; } > "$DXX_DBG_FRAMEHASH"
while :; do sleep 0.2; done
'

# The stub replay programs: the frames and frame hash log of the trace's
# fill values.  As rtrace-gpu (by its name) it names the driver, reports
# viewports (not with SP_NO_VIEWPORTS=1), and adds $SP_DRIFT to the first 3
# pixels, or $SP_WRONG to every pixel, of each frame.
stub_replay='#!/usr/bin/env bash
i=0 drift=0 wrong=0
if [[ $0 == *rtrace-gpu ]]; then
	echo "INFO: SDL_GPU Driver: Metal"
	[[ -n ${SP_NO_VIEWPORTS-} ]] ||
		echo "rtrace-gpu: viewports: 4 draws clamped, 0 dropped" >&2
	drift=${SP_DRIFT-0} wrong=${SP_WRONG-0}
fi
oct() { printf "\\\\%03o" "$1"; }
: > "$2"
for fill in $(cat "$1"); do
	{
		head -c 9 /dev/zero | LC_ALL=C tr "\0" "$(oct $((fill + drift + wrong)))"
		head -c $((64 * 48 * 3 - 9)) /dev/zero | LC_ALL=C tr "\0" "$(oct $((fill + wrong)))"
	} > "${RTRACE_FRAMES_DIR:?}/$i.rgb"
	printf "%d 64x48 %016x\n" "$i" $((fill * 1000 + drift * 10 + wrong)) >> "$2"
	i=$((i + 1))
done
'

# A throwaway repository holding tools/dev with a stand-in build.sh that
# installs the stubs, the scene scripts and a stand-in source file per
# source folder, committed; beside it bin/ and data/.  Print the directory
# holding them.
sp_setup()
{
	local d f
	d=$(make_scratch) || die "make_scratch failed"
	d=$(cd "$d" && pwd -P)
	mkdir -p "$d/repo/tools" "$d/repo/common/debug" "$d/repo/common/render" \
		"$d/repo/similar" "$d/repo/d2x-rebirth" "$d/repo/docs" "$d/bin" "$d/data" "$d/reports"
	cp -R "$DEV_DIR" "$d/repo/tools/dev"
	cp -R "$REPO_ROOT/common/debug/scenes" "$d/repo/common/debug/scenes"
	for f in similar/a.cpp d2x-rebirth/a.cpp common/render/sdlgpu_device.cpp docs/a.md; do
		echo 1 > "$d/repo/$f"
	done
	printf '%s' "$stub_game" | sed "s|@BIN@|$d/bin|" > "$d/bin/game"
	printf '%s' "$stub_replay" > "$d/bin/replay"
	cat > "$d/repo/tools/dev/build.sh" <<SH
#!/usr/bin/env bash
cd "\$(dirname "\$0")/../.." || exit 1
echo "\$*" >> "$d/bin/builds"
[ -e "$d/bin/fail-build" ] && exit 1
case \$* in
*builddir=build/r1*) t=build/r1/d2x-rebirth/d2x-rebirth; s=$d/bin/game ;;
*rtrace-gpu) t=build/dev-sdl3/common/rtrace-gpu; s=$d/bin/replay ;;
*rtrace) t=build/dev/common/rtrace; s=$d/bin/replay ;;
*) exit 1 ;;
esac
mkdir -p "\${t%/*}" && cp "\$s" "\$t" && chmod +x "\$t"
SH
	{ tgit -C "$d/repo" init -q -b main && tgit -C "$d/repo" add . &&
		tgit -C "$d/repo" commit -q -m base; } || die "making the repository failed"
	fake_sampler "$d/bin" "1 Terminal" >/dev/null
	: > "$d/data/DESCENT2.HOG"
	printf '%s\n' "$d"
}

# Commit a change of file $2 in the repository of setup $1.
sp_change()
{
	echo 2 >> "$1/repo/$2"
	{ tgit -C "$1/repo" add "$2" && tgit -C "$1/repo" commit -q -m change; } ||
		die "committing $2 failed"
}

# The number of games played in setup $1.
games()
{
	grep -c . "$1/bin/games"
}

# Skip off macOS: the game and Metal run there only.
sp_mac_only()
{
	[[ $dev_os == darwin ]] || skip "scene-parity.sh runs the game and Metal on macOS only"
}

# Run the scene-parity.sh of setup $1, or of its worktree $SP_TREE, with the
# other arguments; print its output, then its exit status.
sp()
{
	local d=$1 out rc
	shift
	out=$(cd "${SP_TREE:-$d/repo}" && DXX_D2_DATA="$d/data" \
		NO_WINDOW_FRONTMOST_CMD="$d/bin/sampler" NO_WINDOW_REPORTS_DIR="$d/reports" \
		tools/dev/scene-parity.sh "$@" 2>&1) && rc=0 || rc=$?
	printf '%s\nstatus %s\n' "$out" "$rc"
}

# Test that all four scenes are recorded hidden and judged, each with a line
# of FLIP p95 and worst, the recording commit, the viewport counts and its
# own pins; that the first run, which writes the pins, does not say it
# passed and exits 3; and that a second run replays the kept traces,
# launching no game, finds the pins identical and passes.
test_scenes_are_recorded_once_and_pinned()
{
	sp_mac_only
	local d out s at line
	d=$(sp_setup)
	at=$(tgit -C "$d/repo" rev-parse --short=12 HEAD)
	out=$(sp "$d")
	line="PASS: FLIP p95 0.00000, worst 0.00000 (2 frames, recorded at $at);"
	line="$line viewports: 4 draws clamped, 0 dropped; own pins"
	for s in S1 S2 S3 S4; do
		assert_contains "$out" "scene-parity: $s: $line: new"
	done
	assert_contains "$out" "own pins not judged for S1 S2 S3 S4"
	assert_not_contains "$out" "scene-parity: passed"
	assert_contains "$out" "status 3"
	assert_eq "$(games "$d")" 4
	out=$(sp "$d")
	assert_contains "$out" "scene-parity: S4: $line: identical"
	assert_contains "$out" "scene-parity: passed"
	assert_contains "$out" "status 0"
	assert_eq "$(games "$d")" 4 "the second run played a game"
}

# Test that another worktree of the clone finds the traces and pins of the
# first.
test_worktrees_share_traces_and_pins()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(sp "$d" S1)
	assert_contains "$out" "status 3"
	tgit -C "$d/repo" worktree add -q "$d/wt" -b other || die "worktree add failed"
	out=$(SP_TREE=$d/wt sp "$d" S1)
	assert_contains "$out" "own pins: identical"
	assert_contains "$out" "status 0"
	assert_eq "$(games "$d")" 1
}

# Test that a backend that draws other frames than it pinned fails, though
# within the FLIP gate of GL, and that --record records afresh and repins.
test_changed_pins_fail()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(sp "$d" S1)
	assert_contains "$out" "status 3"
	out=$(SP_DRIFT=1 sp "$d" S1)
	assert_contains "$out" "scene-parity: S1: FAIL: FLIP p95 0.0000"
	assert_contains "$out" "own pins: 2 frames differ"
	assert_contains "$out" "status 1"
	out=$(SP_DRIFT=1 sp "$d" --record S1)
	assert_contains "$out" "own pins: new"
	assert_contains "$out" "status 3"
}

# Test that a scene outside the FLIP gate fails with its p95 and worst, and
# that its frames are not pinned.
test_scene_past_the_gate_fails_unpinned()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(SP_WRONG=100 sp "$d" S3)
	assert_contains "$out" "scene-parity: S3: FAIL: FLIP p95 0."
	assert_contains "$out" "own pins: not pinned"
	assert_contains "$out" "status 1"
	out=$(sp "$d" S3)
	assert_contains "$out" "own pins: new"
}

# Test that a replay that reports no viewport count fails the scene.
test_missing_viewport_count_fails()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(SP_NO_VIEWPORTS=1 sp "$d" S1)
	assert_contains "$out" "scene-parity: S1: FAIL:"
	assert_contains "$out" "viewports: not reported"
	assert_contains "$out" "status 1"
}

# Test that a recording that ended early, or whose replay has another number
# of frames than the run's frame hash log, fails and keeps no trace.
test_incomplete_recording_fails()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(SP_STOPPED=1 sp "$d" S1)
	assert_contains "$out" "the recording ended early"
	assert_contains "$out" "status 1"
	out=$(SP_LOG_FRAMES=3 sp "$d" S1)
	assert_contains "$out" "the replay has 2 frames, the recording run's frame hash log 3"
	assert_contains "$out" "status 1"
	out=$(sp "$d" S1)
	assert_contains "$out" "status 3"
	assert_eq "$(games "$d")" 3 "an incomplete trace was kept"
}

# Test that a --record that fails keeps the earlier trace and pins.
test_failed_record_keeps_the_earlier_trace_and_pins()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(sp "$d" S1)
	assert_contains "$out" "status 3"
	out=$(SP_STOPPED=1 sp "$d" --record S1)
	assert_contains "$out" "status 1"
	out=$(SP_LOG_FRAMES=3 sp "$d" --record S1)
	assert_contains "$out" "status 1"
	out=$(sp "$d" S1)
	assert_contains "$out" "own pins: identical"
	assert_contains "$out" "status 0"
	assert_eq "$(games "$d")" 3 "the kept trace was recorded again"
}

# Test that a kept trace is refused, with the way out, once the game's
# sources changed since it was recorded, or when its commit is unknown; a
# change of the SDL_GPU adapter or of the docs keeps it, or the pins could
# never judge the adapter.
test_stale_trace_is_refused()
{
	sp_mac_only
	local d out f
	d=$(sp_setup)
	out=$(sp "$d" S1)
	sp_change "$d" common/render/sdlgpu_device.cpp
	sp_change "$d" docs/a.md
	out=$(sp "$d" S1)
	assert_contains "$out" "status 0"
	for f in similar/a.cpp d2x-rebirth/a.cpp common/debug/scenes/s1-title-menu.txt; do
		sp_change "$d" "$f"
		out=$(sp "$d" S1)
		assert_contains "$out" "the game's sources changed since" "$f"
		assert_contains "$out" "--record" "$f"
		assert_contains "$out" "status 1" "$f"
		out=$(sp "$d" --record S1)
		assert_contains "$out" "status 3" "$f"
	done
	rm "$d/repo/.git/dxx-scene-parity/S1.commit"
	out=$(sp "$d" S1)
	assert_contains "$out" "--record"
	assert_contains "$out" "status 1"
}

# Test that a NO_WINDOW_SOUND or R1_RENDERER left in the shell does not reach
# the game.
test_settings_of_the_shell_are_not_passed_on()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(NO_WINDOW_SOUND=1 R1_RENDERER=sdl_gpu sp "$d" S1)
	assert_contains "$out" "status 3"
	assert_contains "$(cat "$d/bin/games")" "sound=unset renderer=unset"
}

# Test that TERM to the script ends the game it started and exits 143.
test_term_ends_the_game()
{
	sp_mac_only
	local d pid i rc
	d=$(sp_setup)
	(cd "$d/repo" && DXX_D2_DATA="$d/data" NO_WINDOW_FRONTMOST_CMD="$d/bin/sampler" \
		NO_WINDOW_REPORTS_DIR="$d/reports" SP_HANG=1 exec tools/dev/scene-parity.sh S1) \
		> "$d/out" 2>&1 &
	pid=$!
	for ((i = 0; i < 300; i++)); do
		[[ -s $d/bin/pid ]] && break
		sleep 0.1
	done
	[[ -s $d/bin/pid ]] || fail "the game never started: $(cat "$d/out")"
	kill -TERM "$pid"
	wait "$pid" && rc=0 || rc=$?
	assert_eq "$rc" 143 "$(cat "$d/out")"
	kill -0 "$(cat "$d/bin/pid")" 2>/dev/null && fail "the game lives on"
	return 0
}

# Test that a failed build fails, and that no scene, another scene name or
# no game data is a usage error.
test_errors()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	: > "$d/bin/fail-build"
	out=$(sp "$d" S1)
	assert_contains "$out" "build failed"
	assert_contains "$out" "status 1"
	out=$(sp "$d" S9)
	assert_contains "$out" "status 2"
	rm "$d/data/DESCENT2.HOG"
	out=$(sp "$d" S1)
	assert_contains "$out" "DXX_D2_DATA"
	assert_contains "$out" "status 2"
}

run_tests --parallel
