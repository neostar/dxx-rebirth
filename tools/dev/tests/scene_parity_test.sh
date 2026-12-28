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
# value a frame.  SP_STOPPED=1 says the recording ended early, SP_HANG=1
# waits after writing its pid.
stub_game='#!/usr/bin/env bash
# The harness strings the scripts look for: DXX_DBG_HIDDEN DXX_DBG_TRACE
echo "${DXX_DBG_INPUT_SCRIPT##*/} trace=${DXX_DBG_TRACE-unset}" >> "@BIN@/games"
echo "DXX_DBG_TRACE: frames $DXX_DBG_TRACE_FRAMES to $DXX_DBG_TRACE" >&2
[[ -z ${SP_STOPPED-} ]] || echo "DXX_DBG_TRACE: recording ended: a resize" >&2
echo "${SP_FILLS-100 100}" > "$DXX_DBG_TRACE"
if [[ -n ${SP_HANG-} ]]; then
	echo $$ > "@BIN@/pid"
	while :; do sleep 0.2; done
fi
if [[ -n ${DXX_DBG_INPUT_SCRIPT-} ]]; then
	s=${DXX_DBG_INPUT_SCRIPT##*/}
	printf "# scene %s\n0 640x480 0000000000000001\n" "${s%.txt}" > "$DXX_DBG_FRAMEHASH"
	exit 0
fi
trap "exit 0" TERM
printf "# demo playback d\n0 640x480 0000000000000001\n# no demo\n" > "$DXX_DBG_FRAMEHASH"
while :; do sleep 0.2; done
'

# The stub replay programs: the frames and frame hash log of the trace's
# fill values.  As rtrace-gpu (by its name) it names the driver, reports
# viewports, and adds $SP_DRIFT to the first 3 pixels, or $SP_WRONG to
# every pixel, of each frame.  SP_LONG=1 logs 10000 frames more.
stub_replay='#!/usr/bin/env bash
i=0 drift=0 wrong=0
if [[ $0 == *rtrace-gpu ]]; then
	echo "INFO: SDL_GPU Driver: Metal"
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
if [[ -n ${SP_LONG-} ]]; then
	for ((; i < 10002; i++)); do printf "%d 64x48 %016x\n" "$i" 1; done >> "$2"
fi
'

# A throwaway repository holding tools/dev with a stand-in build.sh that
# installs the stubs, the scene scripts, and beside it bin/ and data/.
# Print the directory holding them.
sp_setup()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	d=$(cd "$d" && pwd -P)
	mkdir -p "$d/repo/tools" "$d/repo/common/debug" "$d/bin" "$d/data" "$d/reports"
	cp -R "$DEV_DIR" "$d/repo/tools/dev"
	cp -R "$REPO_ROOT/common/debug/scenes" "$d/repo/common/debug/scenes"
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
	fake_sampler "$d/bin" "1 Terminal" >/dev/null
	: > "$d/data/DESCENT2.HOG"
	printf '%s\n' "$d"
}

# Skip off macOS: the game and Metal run there only.
sp_mac_only()
{
	[[ $dev_os == darwin ]] || skip "scene-parity.sh runs the game and Metal on macOS only"
}

# Run the scene-parity.sh of setup $1 with the other arguments; print its
# output, then its exit status.
sp()
{
	local d=$1 out rc
	shift
	out=$(cd "$d/repo" && DXX_D2_DATA="$d/data" NO_WINDOW_FRONTMOST_CMD="$d/bin/sampler" \
		NO_WINDOW_REPORTS_DIR="$d/reports" tools/dev/scene-parity.sh "$@" 2>&1) && rc=0 || rc=$?
	printf '%s\nstatus %s\n' "$out" "$rc"
}

# Test that all four scenes are recorded hidden and judged, each with a line
# of FLIP p95 and worst, its viewport counts and its own pins, which the
# first run writes; a second run replays the kept traces, launching no game,
# and finds the pins identical.
test_scenes_are_recorded_once_and_pinned()
{
	sp_mac_only
	local d out s
	d=$(sp_setup)
	out=$(sp "$d")
	assert_contains "$out" "status 0"
	for s in S1 S2 S3 S4; do
		assert_contains "$out" "scene-parity: $s: PASS: FLIP p95 0.00000, worst 0.00000 (2 frames); viewports: 4 draws clamped, 0 dropped; own pins: new"
	done
	assert_eq "$(wc -l < "$d/bin/games" | tr -d ' ')" 4
	out=$(sp "$d")
	assert_contains "$out" "status 0"
	assert_contains "$out" "scene-parity: S4: PASS: FLIP p95 0.00000, worst 0.00000 (2 frames); viewports: 4 draws clamped, 0 dropped; own pins: identical"
	assert_eq "$(wc -l < "$d/bin/games" | tr -d ' ')" 4 "the second run played a game"
}

# Test that a backend that draws other frames than it pinned fails, though
# within the FLIP gate of GL, and that --record records afresh and repins.
test_changed_pins_fail()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(sp "$d" S1)
	assert_contains "$out" "status 0"
	out=$(SP_DRIFT=1 sp "$d" S1)
	assert_contains "$out" "scene-parity: S1: FAIL: FLIP p95 0.0000"
	assert_contains "$out" "own pins: 2 frames differ"
	assert_contains "$out" "status 1"
	out=$(SP_DRIFT=1 sp "$d" --record S1)
	assert_contains "$out" "own pins: new"
	assert_contains "$out" "status 0"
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

# Test that a recording that ended early, or that reaches the last frame
# asked for, fails and keeps no trace.
test_incomplete_recording_fails()
{
	sp_mac_only
	local d out
	d=$(sp_setup)
	out=$(SP_STOPPED=1 sp "$d" S1)
	assert_contains "$out" "the recording ended early"
	assert_contains "$out" "status 1"
	out=$(sp "$d" S1)
	assert_contains "$out" "status 0"
	assert_eq "$(wc -l < "$d/bin/games" | tr -d ' ')" 2 "the short trace was kept"
	out=$(SP_LONG=1 sp "$d" S1)
	assert_contains "$out" "the scene reaches frame 9999, the last recorded"
	assert_contains "$out" "status 1"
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
