#!/usr/bin/env bash
# The checks that need the full game data, on this machine and in the Linux
# reference container (#81): what only the full version of Descent 1 and 2
# shows.  Run it when a change calls for it and before a release; it is
# neither in the merge gate nor in a tier that runs every day.
#
#   full-data.sh [--base REV]
#   full-data.sh --leg container [--base REV]
#
# DXX_D1_DATA names the directory of DESCENT.HOG and DXX_D2_DATA that of
# DESCENT2.HOG (docs/agents/game-data.md); without either the run fails
# before it starts anything.  REV, the commit the frames are compared with,
# defaults to the branch point, the merge-base of HEAD and sdl-gpu-port.
# A REV that is HEAD with nothing changed has nothing to compare (status
# 2): pass another.  TERM, INT or HUP ends the running step, its container
# or game with it, and then the run, with status 128 + the signal's number.
# Both legs test the working tree.  Every run is windowless and silent.
# Each step prints what it runs and its time; a failed step is named at the
# end, the others still run, and the exit status is then 1 (2: usage).
#
# Without --leg:
#   d1          the D1 scene here (r1.sh, R1_GAME=d1x, SDL 3): REV against
#               the working tree
#   container   `container.sh run --data` with the container leg, the data
#               mounted read-only and no network
# --leg container, inside the container, each on SDL 3 with software GL,
# playing from copies of the data on the container's own file system, which
# tells file names' case apart as Linux disks do (a mount of the Mac's does
# not):
#   games       D1X and D2X themselves, sdl3=1
#   scenes_d2   R1's scenes S1-S4 on the D2 data: REV against the tree
#   scenes_d1   the D1 scene on the D1 data: REV against the tree
# Frames are compared only between builds on the same machine, never
# between the Mac and the container.
#
# Everything a run writes is derived from the licensed data and stays in
# traces/local/: here r1-d1x/, and the container leg's logs, copied to
# /out (DXX_FULL_DATA_OUT), which container.sh mounts from
# traces/local/container/.  The container leg runs DXX_JOBS jobs and
# llvmpipe threads, 4 unless set.
set -u
dev_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dev_dir/../.." && pwd)
export DXX_JOBS=${DXX_JOBS:-4}
source "$dev_dir/env.sh"

usage() { echo "usage: $0 [--leg container] [--base REV]" >&2; exit 2; }
leg='' base=''
while [[ $# -gt 0 ]]; do
	case $1 in
	--leg) [[ $# -ge 2 && $2 == container ]] || usage; leg=$2; shift ;;
	--base) [[ $# -ge 2 && -n $2 ]] || usage; base=$2; shift ;;
	*) usage ;;
	esac
	shift
done

for need in DXX_D1_DATA:DESCENT.HOG DXX_D2_DATA:DESCENT2.HOG; do
	var=${need%:*} hog=${need#*:}
	[[ -n ${!var-} && -f ${!var}/$hog ]] ||
		{ echo "full-data.sh: $var must name the directory of $hog" >&2; exit 1; }
done
if [[ -n $base ]]; then
	rev=$(git -C "$root" rev-parse --verify -q "$base^{commit}") ||
		{ echo "full-data.sh: $base is no commit" >&2; exit 2; }
else
	rev=$(git -C "$root" merge-base HEAD sdl-gpu-port) ||
		{ echo "full-data.sh: no merge-base of HEAD and sdl-gpu-port; pass --base" >&2; exit 2; }
fi
cd "$root" || exit 1
if [[ $rev == $(git rev-parse HEAD) ]]; then
	changed=$(git status --porcelain) || { echo "full-data.sh: git status failed" >&2; exit 1; }
	[[ -n $changed ]] ||
		{ echo "full-data.sh: $rev is this clean tree's commit: nothing to compare; pass --base REV" >&2; exit 2; }
fi

# The D1 or D2 scenes of game $1: the baseline of $rev, then the tree
# against it.
scenes()
{
	R1_GAME=$1 R1_SDL3=1 "$dev_dir/r1.sh" capture --base "$rev" &&
		R1_GAME=$1 R1_SDL3=1 "$dev_dir/r1.sh" check --base "$rev"
}
step_d1() { scenes d1x; }
step_container()
{
	"$dev_dir/container.sh" run --data env "DXX_JOBS=$dev_jobs" \
		tools/dev/full-data.sh --leg container --base "$rev"
}
step_games()
{
	"$dev_dir/build.sh" dev sdl3=1 d1x=1 d2x=1 build/dev-sdl3/d1x-rebirth/d1x-rebirth \
		build/dev-sdl3/d2x-rebirth/d2x-rebirth
}
step_scenes_d2() { scenes d2x; }
step_scenes_d1() { scenes d1x; }

# Copy the container leg's logs and runs, not its build trees, to the
# mounted output directory, if there is one.
keep_outputs()
{
	local out=${DXX_FULL_DATA_OUT:-/out} d sub
	[[ -d $out ]] || return 0
	for d in r1 r1-d1x; do
		# baseline.new holds the reason of a failed capture.
		for sub in baseline baseline.new run build.log; do
			[[ -e traces/local/$d/$sub ]] || continue
			{ mkdir -p "$out/$d" && rm -rf "${out:?}/$d/$sub" &&
				cp -R "traces/local/$d/$sub" "$out/$d/$sub"; } ||
				{ echo "full-data.sh: cannot keep traces/local/$d/$sub in $out" >&2; return 1; }
		done
	done
}

# The job of the step that runs, its own process group.
step=''
# End the running step on a signal, then the run with status $1: TERM to the
# step's group, and wait for all of it, which container.sh and run.sh need
# to remove the container and end the game; kill what runs after 60 s.
end_run()
{
	trap '' INT TERM HUP
	if [[ -n $step ]]; then
		kill -TERM -- -"$step" 2>/dev/null
		for _ in $(seq 600); do
			kill -0 -- -"$step" 2>/dev/null || break
			sleep 0.1
		done
		kill -KILL -- -"$step" 2>/dev/null
		wait "$step" 2>/dev/null
	fi
	exit "$1"
}
trap 'end_run 143' TERM
trap 'end_run 130' INT
trap 'end_run 129' HUP

if [[ $leg == container ]]; then
	# An earlier run's outputs must not lie beside this one's.
	out=${DXX_FULL_DATA_OUT:-/out}
	[[ ! -d $out ]] || rm -rf "${out:?}/r1" "${out:?}/r1-d1x" ||
		{ echo "full-data.sh: cannot clear the earlier outputs in $out" >&2; exit 1; }
	echo "SKIP rtrace tests: no Linux pins yet (#81)"
	export LP_NUM_THREADS=$DXX_JOBS
	copies=$(mktemp -d "${TMPDIR:-/tmp}/full-data.XXXXXX") ||
		{ echo "full-data.sh: mktemp failed" >&2; exit 1; }
	trap 'rm -rf "${copies:?}"' EXIT
	{ cp -R "$DXX_D1_DATA/." "$copies/d1" && cp -R "$DXX_D2_DATA/." "$copies/d2"; } ||
		{ echo "full-data.sh: cannot copy the game data to $copies" >&2; exit 1; }
	export DXX_D1_DATA=$copies/d1 DXX_D2_DATA=$copies/d2
	steps=(games scenes_d2 scenes_d1)
else
	steps=(d1 container)
fi
echo "full-data.sh: comparing with $rev"
failed=()
for s in "${steps[@]}"; do
	echo "== $s"
	start=$SECONDS
	set -m
	"step_$s" < /dev/null &
	step=$!
	set +m
	wait "$step" || failed+=("$s")
	step=''
	echo "-- $s: $((SECONDS - start)) s"
done
[[ $leg != container ]] || keep_outputs || failed+=(keep_outputs)
if [[ ${#failed[@]} -ne 0 ]]; then
	echo "full-data.sh: failed: ${failed[*]}"
	exit 1
fi
echo "full-data.sh: passed"
