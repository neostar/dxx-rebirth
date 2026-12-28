#!/usr/bin/env bash
# R2, trace fidelity: the replay of a recorded trace equals the game's
# frames on the same renderer.  One hidden run of scene S2, the demo, writes
# the game's frame hash log and the trace together; rtrace, or rtrace-gpu,
# replays the trace; every frame is compared by its global index, size and
# hash (r2_compare.py).  Not part of the merge gate, whose time budget is
# full.
#
#   r2.sh [--renderer gl|sdl_gpu]
#
# Builds the working tree.  gl (the default): the game in build/r1
# (dbg_harness=1, as r1.sh) and rtrace in build/dev.  sdl_gpu: an SDL3 game
# and rtrace-gpu in build/r1-sdl3; the game then draws with -renderer
# sdl_gpu, and both run under gpu-validate.sh, whose messages fail them.  Exit 0 and "r2.sh: passed" only when every
# presented frame of the whole run is equal; 1 when one differs or the run
# cannot be judged (no whole demo, the game not ending by itself, a trace
# that ended early, a failed or short replay, frame counts that differ); 2
# on a usage or setup error.
#
# On a difference a second run finds the record: it asks game and rtrace
# for record hashes (common/render/record_hashes.h) of the frames around
# the first differing one, compares its own logs as the first run did, and
# names the first clear, draw or present of its own first differing frame
# after which the two pictures differ.
#
# DXX_D2_DATA names the game data (docs/agents/game-data.md).  R2_DIR holds
# the runs (default traces/local/r2, kept out of git: they derive from
# licensed data).  The first run's trace, run/s2.rtr, about 200 MB, is
# removed when it passes; a failing run keeps it, and the second run's
# records/s2.rtr beside it, until the next r2.sh.  R2_TIMEOUT is the seconds
# the replay may take (default 900), R1_TIMEOUT the game run's (r1.sh).
# TERM, INT or HUP ends what r2.sh started, the game and the replay.
set -u
dev_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dev_dir/../.." && pwd)
source "$dev_dir/env.sh"

# The last frame a recording asks for, far past S2's end: a run that gets
# there fails, so the trace's size stays bounded.
last=9999
# Frames recorded to each side of the differing one in the second run.  Its
# title screens may last a few frames longer or shorter (3 between runs seen
# on this Mac); a readback and hash per draw, about 130 a second here, makes
# the second run take some five minutes.
window=10

renderer=gl
if [[ $# -eq 2 && $1 == --renderer && ( $2 == gl || $2 == sdl_gpu ) ]]; then
	renderer=$2
elif [[ $# -ne 0 ]]; then
	echo "usage: $0 [--renderer gl|sdl_gpu]" >&2
	exit 2
fi
data=${DXX_D2_DATA-}
[[ -n $data && -f $data/DESCENT2.HOG ]] || { echo "r2.sh: DXX_D2_DATA must name the directory of DESCENT2.HOG" >&2; exit 2; }
limit=${R2_TIMEOUT:-900}
[[ $limit =~ ^[1-9][0-9]*$ ]] || { echo "r2.sh: R2_TIMEOUT=$limit is not a positive number of seconds" >&2; exit 2; }
r2=${R2_DIR:-$root/traces/local/r2}
mkdir -p "$r2" && r2=$(cd "$r2" && pwd) || exit 2
if [[ $renderer == sdl_gpu ]]; then
	build_dir=build/r1-sdl3 build_args=(sdl3=1)
	rtrace=$root/$build_dir/common/rtrace-gpu
	validate=("$dev_dir/gpu-validate.sh")
else
	build_dir=build/r1 build_args=()
	rtrace=$root/build/dev/common/rtrace
	validate=()
fi
game=$root/$build_dir/d2x-rebirth/d2x-rebirth

# The run takes its settings from here alone.
unset DXX_DBG_INPUT_SCRIPT DXX_DBG_RECORD_INPUT DXX_DBG_RECORD_INPUT_TICKS \
	DXX_DBG_TRACE DXX_DBG_TRACE_FRAMES DXX_DBG_RECORD_HASHES DXX_DBG_RECORD_HASH_FRAMES \
	RTRACE_FRAMES_DIR RTRACE_GAME_LOG RTRACE_RECORD_HASHES RTRACE_RECORD_HASH_FRAMES \
	RTRACE_SAMPLES R1_CFG

fail() { echo "r2.sh: failed: $*" >&2; exit 1; }

# Print process $1 and all its descendants, one pid a line.
tree_pids()
{
	local child
	echo "$1"
	for child in $(pgrep -P "$1"); do
		tree_pids "$child"
	done
}

# Kill process $1 and what it started: TERM, which run.sh passes on to the
# game, then KILL for what still runs after 15 s.
end_tree()
{
	local pids p i left
	mapfile -t pids < <(tree_pids "$1")
	kill -TERM "${pids[@]}" 2>/dev/null
	for ((i = 0; i < 150; i++)); do
		left=''
		for p in "${pids[@]}"; do
			kill -0 "$p" 2>/dev/null && left=1
		done
		[[ -n $left ]] || return 0
		sleep 0.1
	done
	kill -KILL "${pids[@]}" 2>/dev/null
}

# The child r2.sh waits for, in the background so that a signal ends it.
running=''
# On a signal, end the child and exit with status $1.
# shellcheck disable=SC2329  # invoked by the traps
interrupted()
{
	trap '' TERM INT HUP
	[[ -z $running ]] || end_tree "$running"
	echo "r2.sh: failed: interrupted" >&2
	exit "$1"
}
trap 'interrupted 143' TERM
trap 'interrupted 130' INT
trap 'interrupted 129' HUP

# Run "$@" and give its status.
run_child()
{
	local rc
	"$@" &
	running=$!
	wait "$running"
	rc=$?
	running=''
	return "$rc"
}

# An earlier failing run's second trace is not this run's.
rm -rf "$r2/records" || fail "cannot remove $r2/records"

echo "r2.sh: building"
run_child "$dev_dir/build.sh" dev ${build_args[@]+"${build_args[@]}"} dbg_harness=1 builddir="$build_dir" \
	compilation_database="$build_dir/compile_commands.json" > "$r2/build.log" 2>&1 ||
	fail "build failed, see $r2/build.log"
if [[ $renderer == gl ]]; then
	run_child "$dev_dir/build.sh" dev build/dev/common/rtrace >> "$r2/build.log" 2>&1 ||
		fail "build failed, see $r2/build.log"
fi
[[ -x $game && -x $rtrace ]] || fail "the build left no $game or no $rtrace"
# A game without the harness ignores DXX_DBG_HIDDEN and opens a window.
for s in DXX_DBG_HIDDEN DXX_DBG_TRACE DXX_DBG_RECORD_HASHES; do
	n=$(strings "$game" | grep -c "$s")
	[[ $n -gt 0 ]] || fail "$game is not a dbg_harness build: it lacks $s"
done

# Run "$@", killing it and what it started after $limit seconds: status
# 124 then.
bounded()
{
	local i rc
	"$@" &
	running=$!
	for ((i = 0; i < limit * 10; i++)); do
		if ! kill -0 "$running" 2>/dev/null; then
			wait "$running"
			rc=$?
			running=''
			return "$rc"
		fi
		sleep 0.1
	done
	end_tree "$running"
	wait "$running"
	running=''
	echo "r2.sh: the replay ran past $limit s and was killed" >&2
	return 124
}

# Play the demo, replay its trace and compare, all in directory $r2/$1,
# emptied first, with record hashes of the frames $2 when given.  0 when
# every frame is equal, 1 when one differs (its index in $r2/$1/first);
# ends r2.sh when the run cannot be judged.
record_and_replay()
{
	local d=$r2/$1 record=() replay=() rc
	{ rm -rf "$d" && mkdir -p "$d"; } || fail "cannot empty $d"
	if [[ -n ${2-} ]]; then
		record=(DXX_DBG_RECORD_HASHES="$d/game.records" DXX_DBG_RECORD_HASH_FRAMES="$2")
		replay=(RTRACE_RECORD_HASHES="$d/replay.records" RTRACE_RECORD_HASH_FRAMES="$2")
	fi
	echo "r2.sh: playing the demo"
	run_child env DXX_DBG_TRACE="$d/s2.rtr" DXX_DBG_TRACE_FRAMES="0-$last" ${record[@]+"${record[@]}"} \
		R1_DIR="$r2" R1_FPS=60 R1_RENDERER="$renderer" "$dev_dir/r1.sh" demo "$game" "$d/frames.log" ||
		fail "the game run failed"
	[[ -s $d/s2.rtr ]] || fail "the run wrote no trace, see $d/frames.out"
	echo "r2.sh: replaying the trace"
	bounded env RTRACE_GAME_LOG="$d/replay.log" ${replay[@]+"${replay[@]}"} \
		${validate[@]+"${validate[@]}"} "$dev_dir/no-window.sh" "$rtrace" "$d/s2.rtr" "$d/replay-top.log" ||
		fail "the replay failed"
	python3 "$dev_dir/r2_compare.py" frames --run-output "$d/frames.out" --last "$last" \
		--first-file "$d/first" "$d/frames.log" "$d/replay.log"
	rc=$?
	[[ $rc -le 1 ]] || fail "the run cannot be judged, see $d"
	return "$rc"
}

if record_and_replay run; then
	rm -f "$r2/run/s2.rtr" || exit 1
	echo "r2.sh: passed"
	exit 0
fi
first=$(cat "$r2/run/first") || fail "frames differ; no first differing frame was written"
from=$((first > window ? first - window : 0))
to=$((first + window))
echo "r2.sh: second run, with record hashes of frames $from-$to"
if record_and_replay records "$from-$to"; then
	fail "frames differ, but the second run shows no difference: no record is named; see $r2/run"
fi
again=$(cat "$r2/records/first") || fail "frames differ; no first differing frame was written"
[[ $again -ge $from && $again -le $to ]] ||
	fail "frames differ, but the second run differs first at frame $again, outside $from-$to; see $r2"
python3 "$dev_dir/r2_compare.py" records "$r2/records/game.records" "$r2/records/replay.records" "$again"
[[ $? -eq 1 ]] || fail "frames differ, but no record of frame $again does; see $r2/records"
fail "frames differ; see $r2"
