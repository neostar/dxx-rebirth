#!/usr/bin/env bash
# R4 on recorded scenes, on Metal, local only: each scene's trace, recorded
# by the hidden GL game, is replayed on GL and on Metal, judged by
# compare-backends.sh, and held to the frames Metal drew of it before.
#
#   scene-parity.sh [--record] [S1|S2|S3|S4]...     (default: all four)
#
# S1, S3 and S4 are the scripted scenes and S2 the demo, as r1.sh plays
# them, at -maxfps 60.  A scene's trace is recorded once and kept, so that
# later runs launch no game and compare the backend's frames of the same
# trace bit for bit; --record records afresh and drops that scene's pins,
# which a change to what the game draws calls for.  Builds the working
# tree: the game in build/r1 when it records, rtrace and rtrace-gpu.
#
# Prints per scene the verdict, FLIP's p95 and worst frame means against
# GL, rtrace-gpu's viewport counts and the line naming the first clamped
# viewport, and the state of its own pins: new (first passing run),
# identical, N frames differ (a failure), or not pinned (the scene failed).
# Exit status 0 when every scene passes with no pin changed, 1 otherwise, 2
# on a usage or setup error.
#
# DXX_D2_DATA names the game data (docs/agents/game-data.md).
# SCENE_PARITY_DIR holds traces, pins and logs (default
# traces/local/scene-parity, kept out of git: all of it derives from
# licensed data).  S2's trace is about 200 MB.  COMPARE_BACKENDS_TIMEOUT is
# the seconds a replay may take (default 900), R1_TIMEOUT the game run's.
# TERM, INT or HUP ends what the script started.
set -u
dev_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dev_dir/../.." && pwd)
source "$dev_dir/env.sh"

usage() { echo "usage: $0 [--record] [S1|S2|S3|S4]..." >&2; exit 2; }
record=0
scenes=()
for a in "$@"; do
	case $a in
		--record) record=1 ;;
		S1|S2|S3|S4) scenes+=("$a") ;;
		*) usage ;;
	esac
done
[[ ${#scenes[@]} -gt 0 ]] || scenes=(S1 S2 S3 S4)
data=${DXX_D2_DATA-}
[[ -n $data && -f $data/DESCENT2.HOG ]] ||
	{ echo "scene-parity: DXX_D2_DATA must name the directory of DESCENT2.HOG" >&2; exit 2; }
dir=${SCENE_PARITY_DIR:-$root/traces/local/scene-parity}
mkdir -p "$dir/pins/metal" && dir=$(cd "$dir" && pwd) || exit 2
export COMPARE_BACKENDS_TIMEOUT=${COMPARE_BACKENDS_TIMEOUT:-900}
game=$root/build/r1/d2x-rebirth/d2x-rebirth
# The last frame a recording asks for, far past every scene's end.
last=9999

# The runs take their settings from here alone.
unset DXX_DBG_INPUT_SCRIPT DXX_DBG_RECORD_INPUT DXX_DBG_RECORD_INPUT_TICKS \
	DXX_DBG_TRACE DXX_DBG_TRACE_FRAMES DXX_DBG_RECORD_HASHES DXX_DBG_RECORD_HASH_FRAMES \
	RTRACE_FRAMES_DIR RTRACE_GAME_LOG RTRACE_RECORD_HASHES RTRACE_RECORD_HASH_FRAMES \
	RTRACE_SAMPLES R1_CFG

# Print process $1 and all its descendants, one pid a line.
# shellcheck disable=SC2329  # invoked by the traps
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
# shellcheck disable=SC2329  # invoked by the traps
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

# The child waited for, in the background so that a signal ends it.
running=''
# shellcheck disable=SC2329  # invoked by the traps
interrupted()
{
	trap '' TERM INT HUP
	[[ -z $running ]] || end_tree "$running"
	echo "scene-parity: failed: interrupted" >&2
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

# Run build.sh with "$@"; end the script when it fails.
build()
{
	run_child "$dev_dir/build.sh" "$@" >> "$dir/build.log" 2>&1 ||
		{ echo "scene-parity: failed: build failed, see $dir/build.log" >&2; exit 1; }
}

# Whether the game still has to be built, for a recording.
game_built=0
# Record scene $1's trace into $dir/$1.rtr; its pins go.  Fails on a run
# that failed or a recording that ended early.
record_scene()
{
	local scene=$1 log=$dir/record/$1.log trace=$dir/$1.rtr play
	rm -f "$trace" "$trace.new" "$dir/pins/metal/$scene.frames.log" || return 1
	mkdir -p "$dir/record" || return 1
	if [[ $game_built -eq 0 ]]; then
		build dev dbg_harness=1 builddir=build/r1 \
			compilation_database=build/r1/compile_commands.json
		# A game without the harness ignores DXX_DBG_HIDDEN and opens a window.
		local s
		for s in DXX_DBG_HIDDEN DXX_DBG_TRACE; do
			[[ -x $game && $(strings "$game" | grep -c "$s") -gt 0 ]] ||
				{ echo "scene-parity: failed: $game is not a dbg_harness build: it lacks $s" >&2; exit 1; }
		done
		game_built=1
	fi
	case $scene in
		S1) play=(play s1-title-menu) ;;
		S2) play=(demo) ;;
		S3) play=(play s3-briefing) ;;
		S4) play=(play s4-automap-cockpit) ;;
	esac
	echo "scene-parity: $scene: playing, recording its trace"
	if ! run_child env DXX_DBG_TRACE="$trace.new" DXX_DBG_TRACE_FRAMES="0-$last" \
		R1_DIR="$dir/record" R1_FPS=60 "$dev_dir/r1.sh" "${play[@]}" "$game" "$log"; then
		echo "scene-parity: $scene: the game run failed, see ${log%.log}.out" >&2
		return 1
	fi
	if grep -q '^DXX_DBG_TRACE: recording ended' "${log%.log}.out"; then
		echo "scene-parity: $scene: the recording ended early, see ${log%.log}.out" >&2
		rm -f "$trace.new"
		return 1
	fi
	[[ -s $trace.new ]] ||
		{ echo "scene-parity: $scene: the run wrote no trace" >&2; return 1; }
	mv "$trace.new" "$trace"
}

# Record scene $1 if asked or needed, judge it and check its pins.
run_scene()
{
	local scene=$1 trace=$dir/$1.rtr out=$dir/run/$1 report=$dir/run/$1.txt
	local pins=$dir/pins/metal/$1.frames.log verdict=PASS flip pin frames views rc differing
	if [[ $record -eq 1 || ! -s $trace ]]; then
		record_scene "$scene" || return 1
	fi
	rm -rf "$out" && mkdir -p "$dir/run" || return 1
	run_child "$dev_dir/compare-backends.sh" --require-verdict --out "$out" "$trace" metal \
		> "$report" 2>&1
	rc=$?
	[[ $rc -eq 0 ]] || verdict=FAIL
	if [[ ! -s $out/gpu/frames.log || ! -s $out/gl/frames.log ]]; then
		cat "$report" >&2
		echo "scene-parity: $scene: FAIL: no frames to judge" >&2
		return 1
	fi
	frames=$(grep -c . "$out/gl/frames.log")
	if [[ $frames -gt $last ]]; then
		echo "scene-parity: $scene: FAIL: the scene reaches frame $last, the last recorded" >&2
		rm -f "$trace"
		return 1
	fi
	flip=$(sed -n "s/^compare-backends: $scene: .*p95 frame FLIP mean \\([0-9.]*\\)[^,]*, worst \\([0-9.]*\\).*/FLIP p95 \\1, worst \\2/p" "$report")
	views=$(sed -n 's/^rtrace-gpu: \(viewports: .*\)/\1/p' "$report")
	if [[ -s $pins ]]; then
		if cmp -s "$pins" "$out/gpu/frames.log"; then
			pin=identical
		else
			differing=$(diff "$pins" "$out/gpu/frames.log" | grep -c '^[<>]')
			# Each changed frame is a line on either side.
			pin="$(((differing + 1) / 2)) frames differ"
			verdict=FAIL
		fi
	elif [[ $verdict == PASS ]]; then
		cp "$out/gpu/frames.log" "$pins" || return 1
		pin=new
	else
		pin="not pinned"
	fi
	echo "scene-parity: $scene: $verdict: ${flip:-FLIP not judged} ($frames frames);" \
		"${views:-viewports: not reported}; own pins: $pin"
	grep 'sdlgpu: viewport ' "$report"
	if [[ $verdict == PASS ]]; then
		rm -rf "$out"
		return 0
	fi
	echo "scene-parity: $scene: the verdict per frame is in $report, the frames in $out"
	return 1
}

: > "$dir/build.log" || exit 2
build dev build/dev/common/rtrace
build dev sdl3=1 build/dev-sdl3/common/rtrace-gpu
rc=0
for scene in "${scenes[@]}"; do
	run_scene "$scene" || rc=1
done
[[ $rc -eq 0 ]] && echo "scene-parity: passed"
exit "$rc"
