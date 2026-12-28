#!/usr/bin/env bash
# Behaviour of tools/dev/r2.sh: its verdicts with a fake scons whose "game"
# writes a synthetic frame hash log and trace, and whose "rtrace" replays
# that trace.  The real runs need the licensed data and are not part of the
# tests (docs/agents/game-data.md).
# Single quotes hold scripts expanded by the shells they are written for.
# shellcheck disable=SC2016
source "$(dirname "$0")/lib.sh"

# The stub game: 3 title frames, a demo of 5 frames (hashes 0x1000 on), one
# title frame; its trace holds every frame's line under its global index,
# and it quits on TERM with the recorder's exit note.  The second run of a
# setup presents R2_FAKE_SHIFT more title frames.  R2_FAKE_DROP_TERMS=N
# ignores the first N TERMs; R2_FAKE_NOTE replaces the note,
# R2_FAKE_NO_NOTE=1 writes none, R2_FAKE_NO_TRACE=1 no trace.
# R2_FAKE_EXIT=N quits with status N, R2_FAKE_HANG=1 shows no demo and
# waits.  R2_FAKE_RENDERER=NAME is the renderer it says it took for -renderer
# sdl_gpu.  Its environment goes to @BIN@/env.RUN, its arguments to args.RUN.
stub_game='#!/usr/bin/env bash
# The harness strings r2.sh looks for: DXX_DBG_HIDDEN DXX_DBG_TRACE DXX_DBG_RECORD_HASHES
echo $$ >> "@BIN@/pids"
n=$(($(cat "@BIN@/runs" 2>/dev/null || echo 0) + 1))
echo "$n" > "@BIN@/runs"
env | grep "^DXX_DBG" > "@BIN@/env.$n"
echo "$*" > "@BIN@/args.$n"
[[ " $* " != *" -renderer sdl_gpu "* ]] || echo "SDL3: renderer ${R2_FAKE_RENDERER:-SDL_GPU, driver fake}"
title=3
[[ $n -ge 2 ]] && title=$((title + ${R2_FAKE_SHIFT:-0}))
frames() # header, count, hash base
{
	echo "$1"
	for ((i = 0; i < $2; i++)); do printf "%d 640x480 %016x\n" "$i" $(($3 + i)); done
}
{
	frames "# no demo" "$title" 16
	frames "# demo playback demos/descent2.dem" 5 4096
	frames "# no demo" 1 32
} > "$DXX_DBG_FRAMEHASH.tmp"
awk "!/^#/ { print n++, \$2, \$3 }" "$DXX_DBG_FRAMEHASH.tmp" > "$DXX_DBG_TRACE"
total=$(($(wc -l < "$DXX_DBG_TRACE")))
if [[ -n ${DXX_DBG_RECORD_HASHES-} ]]; then
	first=${DXX_DBG_RECORD_HASH_FRAMES%-*} last=${DXX_DBG_RECORD_HASH_FRAMES#*-}
	awk -v a="$first" -v b="$last" "\$1 >= a && \$1 <= b {
		print \$1, 0, \"0000000000000000\", \"clear color\"
		print \$1, 1, \$3, \"draw slot=7\"
		print \$1, 2, \$3, \"present\" }" "$DXX_DBG_TRACE" > "$DXX_DBG_RECORD_HASHES"
fi
[[ -z ${R2_FAKE_NO_TRACE-} ]] || rm "$DXX_DBG_TRACE"
drop=${R2_FAKE_DROP_TERMS:-0}
quit()
{
	if ((drop-- > 0)); then return; fi
	[[ -n ${R2_FAKE_NO_NOTE-} ]] ||
		echo "${R2_FAKE_NOTE:-DXX_DBG_TRACE: recorded frames 0-$((total - 1)) of $DXX_DBG_TRACE_FRAMES}" >&2
	exit "${R2_FAKE_EXIT:-0}"
}
trap quit TERM
[[ -z ${R2_FAKE_HANG-} ]] || while :; do sleep 0.2; done
# Last, once TERM is handled: r1.sh sends it when this log shows a whole demo.
mv "$DXX_DBG_FRAMEHASH.tmp" "$DXX_DBG_FRAMEHASH"
while :; do sleep 0.2; done
'

# The stub rtrace: the game log of the trace it is given, the frames whose
# hash is R2_FAKE_DIFF drawn otherwise (record 1 on).  R2_FAKE_REPLAY_SHORT=1
# leaves the last frame out, R2_FAKE_REPLAY_SILENT=1 writes nothing,
# R2_FAKE_REPLAY_EXIT=N exits N, R2_FAKE_REPLAY_HANG=1 hangs, and
# R2_FAKE_SAME_RECORDS=1 gives the game's record hashes also for a frame it
# drew otherwise.  An RTRACE_SAMPLES in its environment, which would replay
# multisampled, makes it exit 9.
stub_rtrace='#!/usr/bin/env bash
[[ -z ${RTRACE_SAMPLES-} ]] || exit 9
if [[ -n ${R2_FAKE_REPLAY_HANG-} ]]; then
	echo $$ > "$RTRACE_GAME_LOG.pid"
	while :; do sleep 1; done
fi
[[ -z ${R2_FAKE_REPLAY_SILENT-} ]] || exit 0
awk -v bad="${R2_FAKE_DIFF-none}" "{ print \$1, \$2, (\$3 == bad ? \"ffffffffffffffff\" : \$3) }" "$1" > "$RTRACE_GAME_LOG"
if [[ -n ${R2_FAKE_REPLAY_SHORT-} ]]; then
	sed "\$d" "$RTRACE_GAME_LOG" > "$RTRACE_GAME_LOG.short" && mv "$RTRACE_GAME_LOG.short" "$RTRACE_GAME_LOG"
fi
if [[ -n ${RTRACE_RECORD_HASHES-} ]]; then
	first=${RTRACE_RECORD_HASH_FRAMES%-*} last=${RTRACE_RECORD_HASH_FRAMES#*-}
	awk -v a="$first" -v b="$last" -v bad="${R2_FAKE_DIFF-none}" -v same="${R2_FAKE_SAME_RECORDS-}" "\$1 >= a && \$1 <= b {
		h = \$3 == bad && !same ? \"ffffffffffffffff\" : \$3
		print \$1, 0, \"0000000000000000\", \"clear color\"
		print \$1, 1, h, \"draw slot=7\"
		print \$1, 2, h, \"present\" }" "$1" > "$RTRACE_RECORD_HASHES"
fi
exit "${R2_FAKE_REPLAY_EXIT:-0}"
'

# A throwaway repository holding a copy of tools/dev, beside it bin/ with a
# fake scons that builds the stub game and rtrace (it fails in a tree with
# fail-build), the fake sampler no-window.sh needs, and data/ with an empty
# DESCENT2.HOG.  A repository holding no-harness gets a game without the
# harness's strings, one holding no-rtrace no rtrace.  Print the directory holding repo/, bin/ and data/.
r2_setup()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	d=$(cd "$d" && pwd -P)
	mkdir -p "$d/repo/tools" "$d/bin" "$d/data" "$d/reports"
	cp -R "$DEV_DIR" "$d/repo/tools/dev"
	echo '# stand-in' > "$d/repo/SConstruct"
	printf '%s' "$stub_game" | sed "s|@BIN@|$d/bin|g" > "$d/bin/game.in"
	printf '%s' "$stub_rtrace" > "$d/bin/rtrace.in"
	cat > "$d/bin/scons" <<SCONS
#!/bin/sh
printf '%s\n' "\$*" >> "$d/bin/scons.args"
[ -e fail-build ] && { echo "fake scons: failing"; exit 1; }
case "\$*" in *sdl3=1*) out=build/r1-sdl3 replay=build/r1-sdl3/common/rtrace-gpu ;; *) out=build/r1 replay=build/dev/common/rtrace ;; esac
mkdir -p \$out/d2x-rebirth "\${replay%/*}" || exit 1
if [ -e no-harness ]; then
	sed 's/DXX_DBG_HIDDEN//g' "$d/bin/game.in" > \$out/d2x-rebirth/d2x-rebirth
else
	cp "$d/bin/game.in" \$out/d2x-rebirth/d2x-rebirth
fi
chmod +x \$out/d2x-rebirth/d2x-rebirth
[ -e no-rtrace ] && exit 0
cp "$d/bin/rtrace.in" \$replay
chmod +x \$replay
SCONS
	chmod +x "$d/bin/scons"
	fake_sampler "$d/bin" "1 Terminal" >/dev/null
	: > "$d/data/DESCENT2.HOG"
	printf '%s\n' "$d"
}

# r2.sh plays the game on the Mac only.
r2_mac_only()
{
	[[ $dev_os == darwin ]] || skip "r2.sh runs the game on macOS only; the native leg covers it"
}

# Run the r2.sh of setup $1 with the remaining arguments, printing its
# output; fail the test and stop the run when it takes over 120 s.
r2_run()
{
	local d=$1 pid t
	shift
	set -m
	(cd "$d/repo" && PATH="$d/bin:$PATH" DXX_D2_DATA="$d/data" R2_DIR="$d/r2" \
		NO_WINDOW_FRONTMOST_CMD="$d/bin/sampler" NO_WINDOW_REPORTS_DIR="$d/reports" \
		tools/dev/r2.sh "$@") &
	pid=$!
	set +m
	for ((t = 0; t < 1200; t++)); do
		kill -0 "$pid" 2>/dev/null || break
		sleep 0.1
	done
	if kill -0 "$pid" 2>/dev/null; then
		kill -KILL -- -"$pid" 2>/dev/null
		# shellcheck disable=SC2046  # one pid per line
		kill -KILL $(cat "$d/bin/pids") 2>/dev/null
		fail "r2.sh $* still ran after 120 s"
	fi
	wait "$pid"
}

# Run r2.sh in setup $1 and check that it fails with status 1, its output
# holding $2 and no verdict of identical frames.
assert_r2_fails()
{
	local out rc
	out=$(r2_run "$1" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "$2"
	assert_not_contains "$out" "r2.sh: passed"
}

# Test that r2.sh takes only --renderer with a renderer it knows, and needs
# DXX_D2_DATA.
test_usage_and_missing_data_exit_2()
{
	local d out rc
	out=$("$DEV_DIR/r2.sh" frob 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "usage:"
	out=$("$DEV_DIR/r2.sh" --renderer metal 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "usage:"
	d=$(make_scratch) || die "make_scratch failed"
	out=$(env -u DXX_D2_DATA R2_DIR="$d/r2" "$DEV_DIR/r2.sh" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "DXX_D2_DATA must name"
	: > "$d/DESCENT2.HOG"
	out=$(DXX_D2_DATA="$d" R2_DIR="$d/r2" R2_TIMEOUT=soon "$DEV_DIR/r2.sh" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "R2_TIMEOUT=soon is not a positive number"
}

# Test that one hidden demo run whose replay equals it passes, comparing
# every frame: the trace and the frame hash log come from the same run, no
# record hashes are asked for, and the trace is removed afterwards.
test_equal_replay_passes()
{
	local d out rc
	r2_mac_only
	d=$(r2_setup)
	# Settings of the caller's run do not reach this one.
	out=$(DXX_DBG_RECORD_HASHES=/x DXX_DBG_INPUT_SCRIPT=/x RTRACE_SAMPLES=4 r2_run "$d" 2>&1) &&
		rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_contains "$out" "R2: 9/9 frames identical (5 of the demo's)"
	assert_contains "$out" "r2.sh: passed"
	assert_eq "$(cat "$d/bin/runs")" 1
	for v in DXX_DBG_HIDDEN=1 "DXX_DBG_FRAMEHASH=$d/r2/run/frames.log" \
		"DXX_DBG_TRACE=$d/r2/run/s2.rtr" DXX_DBG_TRACE_FRAMES=0-9999; do
		assert_contains "$(cat "$d/bin/env.1")" "$v"
	done
	assert_not_contains "$(cat "$d/bin/env.1")" RECORD_HASH
	assert_not_contains "$(cat "$d/bin/env.1")" INPUT_SCRIPT
	[[ ! -e $d/r2/run/s2.rtr ]] || fail "the trace is left behind"
}

# Replace the gpu-validate.sh of setup $1 by one that runs its command, notes
# it in bin/validated and gives the verdict: R2_FAKE_INVALID=WORD fails a
# command holding WORD.
fake_validate()
{
	cat > "$1/repo/tools/dev/gpu-validate.sh" <<SH
#!/usr/bin/env bash
echo "\$*" >> "$1/bin/validated"
"\$@" || exit
if [[ -n \${R2_FAKE_INVALID-} && "\$*" == *"\$R2_FAKE_INVALID"* ]]; then
	echo "gpu-validate: a message" >&2
	exit 1
fi
echo "gpu-validate: fake: no validation messages"
SH
}

# Test that --renderer sdl_gpu plays an SDL3 build with -renderer sdl_gpu and
# replays with its rtrace-gpu, both under gpu-validate.sh.
test_sdl_gpu_plays_and_replays_on_sdl_gpu()
{
	local d out rc
	r2_mac_only
	d=$(r2_setup)
	fake_validate "$d"
	out=$(r2_run "$d" --renderer sdl_gpu 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_contains "$out" "R2: 9/9 frames identical"
	assert_contains "$(cat "$d/bin/args.1")" "-renderer sdl_gpu"
	assert_contains "$(cat "$d/bin/scons.args")" "sdl3=1"
	assert_contains "$(cat "$d/bin/validated")" "build/r1-sdl3/d2x-rebirth/d2x-rebirth"
	assert_contains "$(cat "$d/bin/validated")" "build/r1-sdl3/common/rtrace-gpu"
}

# Test that on sdl_gpu a game that fell back to GL fails, and so does a
# validation message of the game or of the replay.
test_sdl_gpu_fails_on_gl_and_on_messages()
{
	local d out rc case
	r2_mac_only
	d=$(r2_setup)
	fake_validate "$d"
	for case in "R2_FAKE_RENDERER=OpenGL|did not draw with SDL_GPU" \
		"R2_FAKE_INVALID=d2x-rebirth/d2x|the game run failed" \
		"R2_FAKE_INVALID=rtrace-gpu|the replay failed"; do
		out=$(export "${case%%|*}"; r2_run "$d" --renderer sdl_gpu 2>&1) && rc=0 || rc=$?
		assert_eq "$rc" 1 "$out"
		assert_contains "$out" "${case#*|}"
		assert_not_contains "$out" "r2.sh: passed"
	done
}

# Test that a game build without the hidden-run harness is refused before it
# is ever launched: it would open a window.
test_build_without_harness_is_never_launched()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	: > "$d/repo/no-harness"
	assert_r2_fails "$d" "it lacks DXX_DBG_HIDDEN"
	[[ ! -e $d/bin/runs ]] || fail "the game was launched"
}

# Test that a failing build fails and plays nothing.
test_failed_build_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	: > "$d/repo/fail-build"
	assert_r2_fails "$d" "build failed"
	[[ ! -e $d/bin/runs ]] || fail "the game was launched"
}

# Test that a frame the replay draws otherwise fails, and that a second run
# names the first record after which it differs, at that run's own frame
# index, which the title screens may have moved.
test_differing_frame_names_the_record()
{
	local d out rc
	r2_mac_only
	d=$(r2_setup)
	out=$(R2_FAKE_DIFF=0000000000001002 R2_FAKE_SHIFT=1 r2_run "$d" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "R2: 8/9 frames identical; first difference: frame 5"
	assert_contains "$out" "R2: first differing record: frame 6, record 1 (draw slot=7)"
	assert_not_contains "$out" "r2.sh: passed"
	assert_contains "$(cat "$d/bin/env.2")" DXX_DBG_RECORD_HASH_FRAMES=0-15
}

# Test that a difference the second run does not show again still fails,
# saying that no record is named.
test_difference_not_reproduced_still_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	printf '#!/usr/bin/env bash\n[[ -n ${RTRACE_RECORD_HASHES-} ]] && unset R2_FAKE_DIFF\n' > "$d/bin/rtrace.once"
	sed 1d "$d/bin/rtrace.in" >> "$d/bin/rtrace.once"
	mv "$d/bin/rtrace.once" "$d/bin/rtrace.in"
	R2_FAKE_DIFF=0000000000001002 assert_r2_fails "$d" "the second run shows no difference"
}

# Test that a difference whose record the second run cannot name, because it
# moved out of the recorded frames or no record differs, still fails.
test_difference_without_a_record_still_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_DIFF=0000000000001002 R2_FAKE_SHIFT=60 assert_r2_fails "$d" "outside 0-15"
	rm "$d/bin/runs"
	R2_FAKE_DIFF=0000000000001002 R2_FAKE_SAME_RECORDS=1 \
		assert_r2_fails "$d" "no record of frame 5 does"
}

# Test that a game that drops the first TERM, as during a demo's load, is
# sent TERM again and still ends by itself.
test_dropped_term_is_sent_again()
{
	local d out rc
	r2_mac_only
	d=$(r2_setup)
	out=$(R2_FAKE_DROP_TERMS=1 r2_run "$d" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
}

# Test that a run without the recorder's exit note, or whose note says the
# recording ended early or reached its bound, fails.
test_incomplete_trace_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_NO_NOTE=1 assert_r2_fails "$d" "no recorder exit note"
	# Unjudged is no difference: no second run looks for a record.
	R2_FAKE_NO_NOTE=1 assert_r2_fails "$d" "the run cannot be judged"
	R2_FAKE_NOTE='DXX_DBG_TRACE: recording ended: the render target changed' \
		assert_r2_fails "$d" "recording ended"
	R2_FAKE_NOTE='DXX_DBG_TRACE: recorded frames 0-9999 of 0-9999' \
		assert_r2_fails "$d" "reached its last frame"
}

# Test that a replay that fails, gives fewer frames, or writes no log fails,
# also over the logs a passing run left.
test_bad_replay_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	r2_run "$d" >/dev/null 2>&1 || fail "the clean run failed"
	R2_FAKE_REPLAY_SILENT=1 assert_r2_fails "$d" "replay.log"
	R2_FAKE_REPLAY_SHORT=1 assert_r2_fails "$d" "the replay gave 8"
	R2_FAKE_REPLAY_EXIT=1 assert_r2_fails "$d" "the replay failed"
	R2_FAKE_REPLAY_HANG=1 R2_TIMEOUT=2 assert_r2_fails "$d" "ran past 2 s and was killed"
}

# Test that a run that wrote no trace, and a build that left no rtrace,
# fail.
test_missing_trace_or_rtrace_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_NO_TRACE=1 assert_r2_fails "$d" "the run wrote no trace"
	d=$(r2_setup)
	: > "$d/repo/no-rtrace"
	assert_r2_fails "$d" "the build left no"
	[[ ! -e $d/bin/runs ]] || fail "the game was launched"
}

# Test that a game whose demo is whole but which then ends with a fatal
# error's status fails, though it left the recorder's exit note.
test_fatal_error_after_the_demo_fails()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_EXIT=1 assert_r2_fails "$d" "the game run failed"
}

# Start r2.sh of setup $1 in the background, send it signal $3 once file $2
# holds a pid, and check that it exits $4 within 30 s and that the process
# is gone.
assert_signal_ends()
{
	local d=$1 file=$2 r2_pid t rc pid
	(cd "$d/repo" && PATH="$d/bin:$PATH" DXX_D2_DATA="$d/data" R2_DIR="$d/r2" \
		NO_WINDOW_FRONTMOST_CMD="$d/bin/sampler" NO_WINDOW_REPORTS_DIR="$d/reports" \
		exec tools/dev/r2.sh > "$d/signal.out" 2>&1) &
	r2_pid=$!
	for ((t = 0; t < 600; t++)); do
		[[ -s $file ]] && break
		sleep 0.1
	done
	[[ -s $file ]] || { kill -KILL "$r2_pid"; die "no $file: $(cat "$d/signal.out")"; }
	pid=$(tail -n 1 "$file")
	kill -"$3" "$r2_pid"
	for ((t = 0; t < 300; t++)); do
		kill -0 "$r2_pid" 2>/dev/null || break
		sleep 0.1
	done
	if kill -0 "$r2_pid" 2>/dev/null; then
		kill -KILL "$r2_pid" "$pid" 2>/dev/null
		fail "r2.sh still runs 30 s after $3"
	fi
	wait "$r2_pid" && rc=0 || rc=$?
	assert_eq "$rc" "$4" "$(cat "$d/signal.out")"
	for ((t = 0; t < 50; t++)); do
		kill -0 "$pid" 2>/dev/null || return 0
		sleep 0.1
	done
	kill -KILL "$pid" 2>/dev/null
	fail "the process of $file outlived r2.sh"
}

# Test that TERM and HUP to r2.sh end the replay it started, and likewise
# the game.  INT, which a background command ignores, is not tested.
test_signal_ends_the_replay_and_the_game()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_REPLAY_HANG=1 assert_signal_ends "$d" "$d/r2/run/replay.log.pid" TERM 143
	d=$(r2_setup)
	R2_FAKE_HANG=1 assert_signal_ends "$d" "$d/bin/pids" HUP 129
}

# Test that the second run's trace of an earlier failing run does not stay.
test_earlier_record_run_is_removed()
{
	local d
	r2_mac_only
	d=$(r2_setup)
	R2_FAKE_DIFF=0000000000001002 assert_r2_fails "$d" "first differing record"
	[[ -s $d/r2/records/s2.rtr ]] || fail "the failing run kept no second trace"
	r2_run "$d" >/dev/null 2>&1 || fail "the clean run failed"
	[[ ! -e $d/r2/records ]] || fail "the earlier second run is left behind"
}

run_tests --parallel
