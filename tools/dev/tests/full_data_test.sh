#!/usr/bin/env bash
# Behaviour of tools/dev/full-data.sh, with fake r1.sh, container.sh and
# build.sh that record their calls: which checks each
# leg runs, on which settings, and that a missing input or a failed step
# fails the run.  The real runs need the licensed data and Docker.
# Single quotes hold scripts expanded by the shells they are written for.
# shellcheck disable=SC2016
source "$(dirname "$0")/lib.sh"

# Make a throwaway repository with full-data.sh and env.sh, two commits
# with sdl-gpu-port at the first, fakes that append "NAME ARGS [settings]"
# to calls and exit 1 when NAME ARGS holds $FAKE_FAIL, and data
# directories d1/ and d2/.  Print the directory.
make_full_data_repo()
{
	local r f
	r=$(make_repo) || die "make_repo failed"
	r=$(cd "$r" && pwd -P)
	mkdir -p "$r/tools/dev" "$r/d1" "$r/d2"
	: > "$r/d1/DESCENT.HOG"
	: > "$r/d2/DESCENT2.HOG"
	cp "$DEV_DIR"/{full-data,env}.sh "$r/tools/dev/"
	for f in r1 container build; do
		cat > "$r/tools/dev/$f.sh" <<EOF_FAKE
#!/usr/bin/env bash
call="$f \$*"
echo "\$call [game=\${R1_GAME-} sdl3=\${R1_SDL3-}]" >> "$r/calls"
echo "\${DXX_D1_DATA-} \${DXX_D2_DATA-}" > "$r/data_dirs"
[[ $f != r1 ]] || [[ -f \$DXX_D1_DATA/DESCENT.HOG && -f \$DXX_D2_DATA/DESCENT2.HOG ]] || exit 1
[[ -z \${FAKE_FAIL-} || \$call != *\$FAKE_FAIL* ]]
EOF_FAKE
		chmod +x "$r/tools/dev/$f.sh"
	done
	{ tgit -C "$r" add tools && tgit -C "$r" commit -q -m base &&
		tgit -C "$r" branch sdl-gpu-port &&
		tgit -C "$r" commit -q --allow-empty -m change &&
		printf '%s\n' /d1 /d2 /calls /data_dirs /traces /keep /stopped /pids \
			>> "$r/.git/info/exclude"; } || die "making the repository failed"
	printf '%s\n' "$r"
}

# Run full-data.sh of repository $1 with the remaining arguments, on its
# data.
full_data()
{
	local r=$1
	shift
	DXX_D1_DATA=$r/d1 DXX_D2_DATA=$r/d2 "$r/tools/dev/full-data.sh" "$@"
}

# Test that the run checks D1 here and then everything in the container,
# with the data mounted, against the branch point's full hash.
test_runs_d1_here_and_the_rest_in_the_container()
{
	local r out rc base
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	base=$(tgit -C "$r" rev-parse sdl-gpu-port)
	out=$(DXX_JOBS=3 full_data "$r" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_eq "$(cat "$r/calls")" "r1 capture --base $base [game=d1x sdl3=1]
r1 check --base $base [game=d1x sdl3=1]
container run --data env DXX_JOBS=3 tools/dev/full-data.sh --leg container --base $base [game= sdl3=]"
	assert_contains "$out" "full-data.sh: passed"
}

# Test that the container leg builds both games with sdl3=1, checks the D2
# scenes and the D1 scene against the base, and that --base names another
# commit.
test_container_leg_checks_both_games()
{
	local r out rc head
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	head=$(tgit -C "$r" rev-parse HEAD~1)
	out=$(full_data "$r" --leg container --base HEAD~1 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_eq "$(cat "$r/calls")" "build dev sdl3=1 d1x=1 d2x=1 build/dev-sdl3/d1x-rebirth/d1x-rebirth build/dev-sdl3/d2x-rebirth/d2x-rebirth [game= sdl3=]
r1 capture --base $head [game=d2x sdl3=1]
r1 check --base $head [game=d2x sdl3=1]
r1 capture --base $head [game=d1x sdl3=1]
r1 check --base $head [game=d1x sdl3=1]"
	assert_contains "$out" "SKIP rtrace tests: no Linux pins yet (#81)"
}

# Test that a failed step fails the run and is named, that the other steps
# still run, and that a check is not run against a baseline whose capture
# failed.
test_failed_step_fails_the_run()
{
	local r out rc
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	out=$(FAKE_FAIL='r1 capture' full_data "$r" --leg container 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "full-data.sh: failed: scenes_d2 scenes_d1"
	assert_not_contains "$(cat "$r/calls")" "r1 check"
	assert_contains "$(cat "$r/calls")" "r1 capture --base $(tgit -C "$r" rev-parse sdl-gpu-port) [game=d1x"
	rm "$r/calls"
	out=$(FAKE_FAIL='container run' full_data "$r" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "full-data.sh: failed: container"
}

# Test that the container leg plays from copies on the container's own,
# case-sensitive file system, as Linux disks are, not from the mounted
# directories, and removes them.
test_container_leg_plays_from_copies()
{
	local r out rc d1 d2
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	out=$(full_data "$r" --leg container 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	read -r d1 d2 < "$r/data_dirs"
	[[ $d1 != "$r/d1" && $d2 != "$r/d2" ]] || fail "played from the mounts: $d1 $d2"
	[[ ! -e $d1 && ! -e $d2 ]] || fail "the copies were left: $d1 $d2"
}

# Test that the container leg keeps each game's runs and baselines, not the
# build trees, in the mounted output directory.
test_container_leg_keeps_its_logs()
{
	local r out rc keep
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	keep=$r/keep
	mkdir -p "$keep/r1/run" "$keep/r1-d1x/baseline.new" "$r"/traces/local/r1{,-d1x}/{run,src} \
		"$r/traces/local/r1/baseline.new"
	echo old > "$keep/r1/run/old.log"
	echo old > "$keep/r1-d1x/baseline.new/old.log"
	echo failed > "$r/traces/local/r1/baseline.new/s1.out"
	echo frames > "$r/traces/local/r1/run/demo.log"
	echo frames > "$r/traces/local/r1-d1x/run/d1.log"
	out=$(DXX_FULL_DATA_OUT=$keep full_data "$r" --leg container 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_eq "$(cat "$keep/r1/run/demo.log" "$keep/r1-d1x/run/d1.log")" $'frames\nframes'
	[[ ! -e $keep/r1/src ]] || fail "the build tree was kept"
	assert_eq "$(cat "$keep/r1/baseline.new/s1.out")" failed
	[[ ! -e $keep/r1/run/old.log && ! -e $keep/r1-d1x/baseline.new ]] ||
		fail "an earlier run's outputs were left"
}

# Test that a base that is the clean tree's own commit is refused, and that
# the same base with a changed tree is compared.
test_base_equal_to_a_clean_tree_is_refused()
{
	local r out rc
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	tgit -C "$r" branch -f sdl-gpu-port HEAD
	out=$(full_data "$r" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "nothing to compare; pass --base REV"
	[[ ! -e $r/calls ]] || fail "something ran: $(cat "$r/calls")"
	echo '# changed' >> "$r/tools/dev/build.sh"
	out=$(full_data "$r" 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
}

# Test that TERM or HUP to the run alone ends the step that runs, and what
# it started, before the run ends with the signal's status.
test_a_signal_ends_the_running_step()
{
	local r sig rc job
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	cat > "$r/tools/dev/r1.sh" <<EOF_HANG
#!/usr/bin/env bash
# A step that takes 0.5 s to stop, as a container's removal does.
trap 'sleep 0.5; echo stopped >> "$r/stopped"; exit 143' TERM HUP
sleep 30 &
echo "\$\$ \$!" > "$r/pids"
wait
EOF_HANG
	chmod +x "$r/tools/dev/r1.sh"
	tgit -C "$r" commit -q -a -m hang || die "commit failed"
	for sig in TERM:143 HUP:129; do
		rm -f "$r/pids" "$r/stopped"
		# Not full_data: $! would be the function's subshell, not the run.
		DXX_D1_DATA=$r/d1 DXX_D2_DATA=$r/d2 "$r/tools/dev/full-data.sh" > "$r/traces.out" 2>&1 &
		job=$!
		for _ in $(seq 100); do
			[[ -s $r/pids ]] && break
			sleep 0.1
		done
		[[ -s $r/pids ]] || die "the step did not start: $(cat "$r/traces.out")"
		kill -s "${sig%:*}" "$job"
		wait "$job" && rc=0 || rc=$?
		assert_eq "$rc" "${sig#*:}" "${sig%:*}: $(cat "$r/traces.out")"
		[[ -e $r/stopped ]] || fail "${sig%:*}: the run ended before its step"
		# shellcheck disable=SC2046  # two pids
		! kill -0 $(cat "$r/pids") 2>/dev/null || fail "${sig%:*}: the step still runs"
		rm -f "$r/traces.out"
	done
}

# Test that missing data fails the run with the reason before anything
# runs, on both legs, and that a bad argument or base is a usage error.
test_missing_data_and_bad_arguments_fail()
{
	local r out rc leg
	r=$(make_full_data_repo) || die "make_full_data_repo failed"
	for leg in '' '--leg container'; do
		# shellcheck disable=SC2086  # no leg is no argument
		out=$(DXX_D1_DATA=$r/d2 DXX_D2_DATA=$r/d2 "$r/tools/dev/full-data.sh" $leg 2>&1) && rc=0 || rc=$?
		assert_eq "$rc" 1 "$out"
		assert_contains "$out" "DXX_D1_DATA must name the directory of DESCENT.HOG"
		# shellcheck disable=SC2086
		out=$(env -u DXX_D2_DATA DXX_D1_DATA="$r/d1" "$r/tools/dev/full-data.sh" $leg 2>&1) && rc=0 || rc=$?
		assert_eq "$rc" 1 "$out"
		assert_contains "$out" "DXX_D2_DATA must name the directory of DESCENT2.HOG"
	done
	out=$(full_data "$r" --frob 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	out=$(full_data "$r" --base nothing 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "nothing is no commit"
	[[ ! -e $r/calls ]] || fail "something ran: $(cat "$r/calls")"
}

run_tests
