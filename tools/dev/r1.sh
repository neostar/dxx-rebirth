#!/usr/bin/env bash
# R1, the GL picture stays bit-identical: play scenes S1-S4 with no window
# and compare every frame's hash with a baseline (framehash_diff.py).
#
#   r1.sh capture [--base REV]   build REV, play the scenes, keep their
#                                logs as the baseline
#   r1.sh check [--base REV]     build the working tree, play the scenes,
#                                compare them with REV's baseline
#   r1.sh replay SCRIPT LOG      build the working tree, play the input
#                                script SCRIPT (a recording, #99) and
#                                compare its frames with LOG, the frame
#                                hash log of the run it was recorded in
#   r1.sh demo BIN LOG           play S2's demo with BIN, a dbg_harness
#                                build, into the frame hash log LOG (an
#                                absolute path ending .log, its output
#                                beside it in .out) and have the game quit
#                                by itself, on TERM to the game alone; fail
#                                unless it then ends with status 0, so also
#                                on a fatal error, a kill, a crash report,
#                                focus taken, an audio driver that sounds
#                                or no quit within R1_QUIT_TIMEOUT seconds
#                                (default 30);
#                                builds and compares nothing (r2.sh)
#   r1.sh play SCENE BIN LOG     play the scripted scene SCENE
#                                (common/debug/scenes/SCENE.txt) with BIN
#                                into LOG, as demo does; fail unless the
#                                game ends by itself with status 0
#                                (scene-parity.sh)
#
# R1_GAME=d1x (default d2x) checks D1X: its one scene D1
# (common/debug/scenes/d1-level1.txt) on the data DXX_D1_DATA names
# (DESCENT.HOG), with R1_DIR defaulting to traces/local/r1-d1x.  R1_SDL3=1
# builds both sides with sdl3=1, in build/r1-sdl3 (default 0: the platform's
# default SDL, in build/r1);
# the full-data run needs it in the Linux reference container, whose
# default is SDL 1.2 (full-data.sh).  baseline/variant records both, and
# check fails, before it builds, on a baseline of another.  replay and
# demo are D2X only.
#
# REV defaults to the branch point, the merge-base of HEAD and
# sdl-gpu-port.  check fails, before it builds, on a baseline of another
# commit.  replay plays at one -maxfps, the recorded run's: R1_FPS holds
# one value (default 60), and SCRIPT and LOG are files.
#
# Prints one "NAME: N/N frames identical" line per scene and fps, or the
# first differing frame (section, frame index); exit 0 only when every
# frame of every scene matches.  DXX_D2_DATA names the game data
# (docs/agents/game-data.md); R1_FPS the -maxfps values (default "60 200");
# R1_DIR the directory of baseline, runs and builds (default
# traces/local/r1, kept out of git: the logs derive from licensed data);
# R1_TIMEOUT the seconds a run may take (default 900); R1_CFG settings
# for the game, as NAME=VALUE words separated by blanks (TexFilt=2
# TexAnisotropy=1), written one per line into each run's descent.cfg
# (default: none, and no descent.cfg), so R1 can play the texture filters
# too.  NAME is one R1 varies (TexFilt, TexAnisotropy, MovieTexFilt) and
# VALUE a whole number; any other word, or a newline in R1_CFG, is a usage
# error.  A run fails unless the game rewrote its descent.cfg keeping
# every word, so a value the game drops is never played unseen.
# baseline/commit records the commit a baseline was built from,
# baseline/cfg its R1_CFG, baseline/renderer its R1_RENDERER; check fails,
# before it builds, on a baseline of another R1_CFG or R1_RENDERER.
#
# R1_RENDERER=sdl_gpu plays with -renderer sdl_gpu (default gl): the build
# is then an SDL3 one, in build/r1-sdl3, and each run goes through
# gpu-validate.sh.  A run fails that fell back to GL or has a validation
# message.  Its frames compare with those of SDL_GPU alone: GL's differ.
#
# capture builds a `git archive` copy of REV in R1_DIR/src; the scene
# scripts always come from the working tree, so both sides play the same
# input.  REV needs the harness's input scripts (DXX_DBG_INPUT_SCRIPT).
# The build is build.sh's dev profile, hardened standard library included
# (ADR 5), with the hidden-run harness (game-data.md).
#
# S1, S3 and S4 are scripted scenes (common/debug/scenes) on the harness
# clock, which advances per timer_update call, not per frame: their logs
# compare only at the same -maxfps, so each fps has its own baseline.  S2
# stands in for the coverage demo with the installed demo (-autodemo): its
# first whole demo is compared with the baseline and across the fps
# values, as a demo plays the same frames at any frame rate.  Every run is
# hidden (DXX_DBG_HIDDEN) under run.sh, with a fresh D2X_REBIRTH_HOME.
set -u
dev_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dev_dir/../.." && pwd)
source "$dev_dir/env.sh"
# env.sh's sanitizer settings, or the caller's, with abort_on_error=0 last
# (CLAUDE.md): an abort leaves a crash report.
export ASAN_OPTIONS=$ASAN_OPTIONS:abort_on_error=0 UBSAN_OPTIONS=$UBSAN_OPTIONS:abort_on_error=0

usage() { echo "usage: $0 capture|check [--base REV] | replay SCRIPT LOG | demo BIN LOG | play SCENE BIN LOG" >&2; exit 2; }
mode=${1-}
shift || true
base='' replay_script='' replay_log='' demo_bin='' demo_log='' scene_name=''
case $mode in
capture|check) [[ $# -eq 0 ]] || { [[ $# -eq 2 && $1 == --base ]] && base=$2; } || usage ;;
replay)
	[[ $# -eq 2 ]] || usage
	for f in "$1" "$2"; do
		[[ -f $f ]] || { echo "r1.sh: $f is not a file" >&2; exit 2; }
	done
	replay_script=$(cd "$(dirname "$1")" && pwd)/$(basename "$1") || exit 2
	replay_log=$(cd "$(dirname "$2")" && pwd)/$(basename "$2") || exit 2
	;;
demo|play)
	if [[ $mode == play ]]; then
		[[ $# -eq 3 && -f $root/common/debug/scenes/$1.txt ]] || usage
		scene_name=$1
		shift
	fi
	[[ $# -eq 2 && $1 == /* && $2 == /*.log ]] || usage
	demo_bin=$1 demo_log=$2
	quit_limit=${R1_QUIT_TIMEOUT:-30}
	[[ $quit_limit =~ ^[1-9][0-9]*$ ]] ||
		{ echo "r1.sh: R1_QUIT_TIMEOUT=$quit_limit is not a positive number of seconds" >&2; exit 2; }
	# A game without the harness ignores DXX_DBG_HIDDEN and opens a window.
	[[ -x $demo_bin && $(strings "$demo_bin" | grep -c DXX_DBG_HIDDEN) -gt 0 ]] ||
		{ echo "r1.sh: $demo_bin is not a dbg_harness build" >&2; exit 2; }
	;;
*) usage ;;
esac
game=${R1_GAME:-d2x}
sdl3=${R1_SDL3:-0}
[[ $sdl3 == [01] ]] || { echo "r1.sh: R1_SDL3: '$sdl3' is not 0 or 1" >&2; exit 2; }
case $game in
d2x) data_var=DXX_D2_DATA hog=DESCENT2.HOG home_var=D2X_REBIRTH_HOME r1=${R1_DIR:-$root/traces/local/r1} ;;
d1x) data_var=DXX_D1_DATA hog=DESCENT.HOG home_var=D1X_REBIRTH_HOME r1=${R1_DIR:-$root/traces/local/r1-d1x} ;;
*) echo "r1.sh: R1_GAME: '$game' is not d1x or d2x" >&2; exit 2 ;;
esac
[[ $game == d2x || $mode == capture || $mode == check ]] ||
	{ echo "r1.sh: $mode is D2X only" >&2; exit 2; }
data=${!data_var-}
[[ -n $data && -f $data/$hog ]] || { echo "r1.sh: $data_var must name the directory of $hog" >&2; exit 2; }
renderer=${R1_RENDERER:-gl}
case $renderer in
gl) validate=() ;;
sdl_gpu) sdl3=1 validate=("$dev_dir/gpu-validate.sh") ;;
*) echo "r1.sh: R1_RENDERER=$renderer is neither gl nor sdl_gpu" >&2; exit 2 ;;
esac
# An SDL3 build has its own tree, never the default SDL's.
build_dir=build/r1 build_args=()
[[ $sdl3 == 0 ]] || build_dir=build/r1-sdl3 build_args=(sdl3=1)
[[ $game == d2x ]] || build_args+=(d1x=1)
variant="$game sdl3=$sdl3"
binary=$build_dir/$game-rebirth/$game-rebirth
mkdir -p "$r1" && r1=$(cd "$r1" && pwd)
if [[ $mode == replay || $mode == demo || $mode == play ]]; then
	read -r -a fps_list <<<"${R1_FPS:-60}"
	[[ ${#fps_list[@]} -eq 1 ]] ||
		{ echo "r1.sh: replay plays at the recorded run's one -maxfps; R1_FPS='${R1_FPS-}' holds ${#fps_list[@]}" >&2; exit 2; }
else
	read -r -a fps_list <<<"${R1_FPS:-60 200}"
fi
[[ ${R1_CFG-} != *$'\n'* ]] || { echo "r1.sh: R1_CFG holds a newline" >&2; exit 2; }
read -r -a cfg_list <<<"${R1_CFG-}"
for c in ${cfg_list[@]+"${cfg_list[@]}"}; do
	[[ $c =~ ^(TexFilt|TexAnisotropy|MovieTexFilt)=[0-9]+$ ]] ||
		{ echo "r1.sh: R1_CFG: '$c' is not NAME=VALUE with NAME TexFilt, TexAnisotropy or MovieTexFilt and VALUE a number" >&2; exit 2; }
done
cfg=${cfg_list[*]+"${cfg_list[*]}"}
scenes=(S1:s1-title-menu S2:demo S3:s3-briefing S4:s4-automap-cockpit)
[[ $game == d2x ]] || scenes=(D1:d1-level1)
demo_section='# demo playback'

# Build the harness build in source tree $1; its log goes to $r1/build.log.
build()
{
	echo "r1.sh: building $1"
	(cd "$1" && tools/dev/build.sh dev ${build_args[@]+"${build_args[@]}"} dbg_harness=1 builddir="$build_dir" \
		compilation_database="$build_dir/compile_commands.json") > "$r1/build.log" 2>&1 ||
		{ echo "r1.sh: build failed, see $r1/build.log" >&2; exit 1; }
}

# Succeed when log $1 holds a demo section that a later header closes.
demo_closed()
{
	awk -v p="$demo_section" 'index($0, p) == 1 { d = 1; next } d && /^# / { f = 1 } END { exit !f }' "$1" 2>/dev/null
}

# End the run $1, run.sh or the gpu-validate.sh around it, through run.sh,
# which kills the game; gpu-validate.sh then still judges the output.
stop_run()
{
	if [[ ${#validate[@]} -gt 0 ]]; then
		pkill -TERM -P "$1" -f /run.sh
	else
		kill -TERM "$1"
	fi
}

# Succeed when output $1 is of a run that drew with SDL_GPU to its end
# without a validation message, or none was asked to.
drew_with_renderer()
{
	[[ $renderer == sdl_gpu ]] || return 0
	grep -q '^SDL3: renderer SDL_GPU' "$1" || { echo "r1.sh: the run did not draw with SDL_GPU, see $1" >&2; return 1; }
	grep -q '^gpu-validate: .*: no validation messages$' "$1" || { echo "r1.sh: gpu-validate.sh did not pass the run, see $1" >&2; return 1; }
}

# Have the game of run.sh $1, whose pid is in file $2, quit by itself: TERM
# to the game, again each second, since a quit that arrives while a demo
# loads is dropped.  A game that still runs after quit_limit seconds is
# ended through run.sh, which kills it, as is a run without a pid: its
# status is then TERM's, which fails demo.
quit_game()
{
	local game i
	game=$(cat "$2" 2>/dev/null)
	if [[ ! $game =~ ^[1-9][0-9]*$ ]]; then
		echo "r1.sh: run.sh named no game pid; ending the run" >&2
		stop_run "$1"
		return
	fi
	for ((i = 0; i < quit_limit; i++)); do
		kill -TERM "$game" 2>/dev/null || return 0
		sleep 1
	done
	kill -0 "$game" 2>/dev/null || return 0
	echo "r1.sh: the game still runs $quit_limit s after TERM; ending the run" >&2
	stop_run "$1"
}

# Play scene $2 (a script name, an input script's absolute path, or demo)
# at -maxfps $3 with binary $1 into log $4.  A demo run ends by TERM once
# its first demo is whole.
play()
{
	local bin=$1 scene=$2 fps=$3 log=$4 home=${4%.log}.home pid rc
	local start=$SECONDS limit=${R1_TIMEOUT:-900}
	local env=(DXX_DBG_HIDDEN=1 DXX_DBG_FIXED_FRAMETIME=30 DXX_DBG_FRAMEHASH="$log"
		"$home_var=$home")
	local args=(-hogdir "$data" -window -pilot harness -nomovies -maxfps "$fps")
	# An SDL2 build has no such option.
	[[ $renderer == gl ]] || args+=(-renderer "$renderer")
	if [[ $scene == demo ]]; then
		# The demo goes on after TERM; its frames are written by then.
		args+=(-autodemo)
		env+=(RUN_KILL_AFTER=3)
	elif [[ $scene == /* ]]; then
		env+=(DXX_DBG_INPUT_SCRIPT="$scene")
	else
		env+=(DXX_DBG_INPUT_SCRIPT="$root/common/debug/scenes/$scene.txt")
	fi
	rm -rf "$home" "$log" && mkdir -p "$home" || return 1
	if [[ -n $cfg ]]; then
		printf '%s\n' "${cfg_list[@]}" > "$home/descent.cfg" || return 1
	fi
	[[ $mode != demo ]] || env+=(RUN_PID_FILE="$home.pid")
	env "${env[@]}" ${validate[@]+"${validate[@]}"} "$dev_dir/run.sh" "$bin" "${args[@]}" > "${log%.log}.out" 2>&1 &
	pid=$!
	while kill -0 "$pid" 2>/dev/null; do
		if [[ $scene == demo ]] && demo_closed "$log"; then
			if [[ $mode == demo ]]; then
				quit_game "$pid" "$home.pid"
			else
				stop_run "$pid"
			fi
			break
		fi
		if ((SECONDS - start >= limit)); then
			echo "r1.sh: $scene at $fps fps still runs after $limit s; ending it" >&2
			stop_run "$pid"
			wait "$pid"
			return 1
		fi
		sleep 0.2
	done
	wait "$pid"
	rc=$?
	if [[ $scene == demo ]]; then
		demo_closed "$log" || { echo "r1.sh: demo at $fps fps: no whole demo, see ${log%.log}.out" >&2; return 1; }
		# Mode demo's run.sh got no signal, so its status is the game's,
		# or 1 for what run.sh and no-window.sh found.
		if [[ $mode == demo && $rc -ne 0 ]]; then
			echo "r1.sh: demo: the game did not end with status 0 (run status $rc), see ${log%.log}.out" >&2
			return 1
		fi
	elif [[ $rc -ne 0 ]]; then
		echo "r1.sh: $scene at $fps fps exited $rc, see ${log%.log}.out" >&2
		return 1
	elif ! grep -q '^# scene ' "$log"; then
		echo "r1.sh: $scene at $fps fps: no scene section; does the build play input scripts?" >&2
		return 1
	fi
	drew_with_renderer "${log%.log}.out" || return 1
	cfg_kept "$home/descent.cfg" || { echo "r1.sh: $scene at $fps fps: the game did not keep R1_CFG in $home/descent.cfg" >&2; return 1; }
}

# Succeed when there is no R1_CFG, or when the game rewrote descent.cfg $1
# (it holds more lines than R1_CFG's words) and it holds every word.
cfg_kept()
{
	local c lines
	[[ -n $cfg ]] || return 0
	lines=$(grep -c . "$1") || return 1
	((lines > ${#cfg_list[@]})) || return 1
	for c in "${cfg_list[@]}"; do
		grep -qxF -- "$c" "$1" || return 1
	done
}

# Play every scene at every fps with binary $1 into directory $2.
play_all()
{
	local fps s
	for fps in "${fps_list[@]}"; do
		mkdir -p "$2/$fps"
		for s in "${scenes[@]}"; do
			echo "r1.sh: playing ${s%%:*} at $fps fps"
			play "$1" "${s#*:}" "$fps" "$2/$fps/${s#*:}.log" || exit 1
		done
	done
}

# Compare the logs in directory $2 with those in $1.  Fail when a frame
# differs.
compare()
{
	local fps s rc=0 sec
	for fps in "${fps_list[@]}"; do
		for s in "${scenes[@]}"; do
			sec=()
			[[ ${s#*:} == demo ]] && sec=(--section "$demo_section")
			python3 "$dev_dir/framehash_diff.py" "${sec[@]}" "${s%%:*} at $fps fps" \
				"$1/$fps/${s#*:}.log" "$2/$fps/${s#*:}.log" || rc=1
		done
	done
	return $rc
}

# Compare the demo in directory $1 across the fps values.
compare_fps()
{
	local fps rc=0
	[[ $game == d2x ]] || return 0
	for fps in "${fps_list[@]:1}"; do
		python3 "$dev_dir/framehash_diff.py" --section "$demo_section" \
			"S2 at $fps fps against ${fps_list[0]} fps" \
			"$1/${fps_list[0]}/demo.log" "$1/$fps/demo.log" || rc=1
	done
	return $rc
}

if [[ $mode == demo || $mode == play ]]; then
	play "$demo_bin" "${scene_name:-demo}" "${fps_list[0]}" "$demo_log"
	exit
fi
if [[ $mode == replay ]]; then
	build "$root"
	fps=${fps_list[0]}
	run=$r1/replay/$fps/$(basename "$replay_script").log
	mkdir -p "$r1/replay/$fps" || exit 1
	echo "r1.sh: replaying $replay_script at $fps fps"
	play "$root/$binary" "$replay_script" "$fps" "$run" || exit 1
	python3 "$dev_dir/framehash_diff.py" "$(basename "$replay_script") at $fps fps" \
		"$replay_log" "$run"
	exit
fi
if [[ $mode == check && ! -f $r1/baseline/commit ]]; then
	echo "r1.sh: no baseline in $r1; run r1.sh capture" >&2
	exit 2
fi
if [[ -n $base ]]; then
	rev=$(git -C "$root" rev-parse --verify "$base^{commit}") || exit 2
	again=" --base $base"
else
	rev=$(git -C "$root" merge-base HEAD sdl-gpu-port) ||
		{ echo "r1.sh: no merge-base of HEAD and sdl-gpu-port; pass --base" >&2; exit 2; }
	base='the branch point' again=
fi
if [[ $mode == capture ]]; then
	rm -rf "$r1/src" "$r1/baseline.new" && mkdir -p "$r1/src" || exit 1
	git -C "$root" archive "$rev" | tar -x -C "$r1/src" || exit 1
	# The archive's SConstruct has its $Format$ (export-subst) filled in,
	# which puts the commit in the version string the main menu shows;
	# the plain one versions the build as a checkout does.
	git -C "$root" show "$rev:SConstruct" > "$r1/src/SConstruct" || exit 1
	build "$r1/src"
	play_all "$r1/src/$binary" "$r1/baseline.new"
	compare_fps "$r1/baseline.new" || exit 1
	git -C "$root" log -1 --format="%H %s" "$rev" > "$r1/baseline.new/commit" || exit 1
	printf '%s\n' "$cfg" > "$r1/baseline.new/cfg" || exit 1
	printf '%s\n' "$renderer" > "$r1/baseline.new/renderer" || exit 1
	printf '%s\n' "$variant" > "$r1/baseline.new/variant" || exit 1
	rm -rf "$r1/baseline" && mv "$r1/baseline.new" "$r1/baseline" || exit 1
	echo "r1.sh: baseline of $(cut -c1-12 "$r1/baseline/commit") in $r1/baseline"
else
	read -r have _ < "$r1/baseline/commit"
	if [[ $have != "$rev" ]]; then
		echo "r1.sh: the baseline is of ${have:0:12}, not of $base (${rev:0:12}); run r1.sh capture$again" >&2
		exit 2
	fi
	# A baseline from before R1_CFG has no cfg file and was played without.
	had_cfg=
	[[ ! -e $r1/baseline/cfg ]] || had_cfg=$(cat "$r1/baseline/cfg") || exit 1
	if [[ $had_cfg != "$cfg" ]]; then
		echo "r1.sh: the baseline was played with R1_CFG='$had_cfg', not '$cfg'; run r1.sh capture$again with this R1_CFG" >&2
		exit 2
	fi
	# Before R1_RENDERER every baseline was GL's.
	had_renderer=gl
	[[ ! -e $r1/baseline/renderer ]] || had_renderer=$(cat "$r1/baseline/renderer") || exit 1
	if [[ $had_renderer != "$renderer" ]]; then
		echo "r1.sh: the baseline was played with R1_RENDERER=$had_renderer, not $renderer; run r1.sh capture$again with this R1_RENDERER" >&2
		exit 2
	fi
	# A baseline from before R1_GAME and R1_SDL3 has no variant file.
	had_variant='d2x sdl3=0'
	[[ ! -e $r1/baseline/variant ]] || had_variant=$(cat "$r1/baseline/variant") || exit 1
	if [[ $had_variant != "$variant" ]]; then
		echo "r1.sh: the baseline was built as '$had_variant', not '$variant'; run r1.sh capture$again with these settings" >&2
		exit 2
	fi
	build "$root"
	play_all "$root/$binary" "$r1/run"
	echo "r1.sh: baseline of $(cut -c1-12 "$r1/baseline/commit")"
	rc=0
	compare "$r1/baseline" "$r1/run" || rc=1
	compare_fps "$r1/run" || rc=1
	exit $rc
fi
