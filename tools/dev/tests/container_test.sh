#!/usr/bin/env bash
# tools/dev/container.sh: with a fake docker, that a run ends with its
# container; and a smoke test of the real Linux reference container:
# check.sh passes in it without a network.  That takes minutes, so it runs
# only with DXX_CONTAINER_TESTS=1 (ci.sh's container leg runs the same
# check); it also needs a running Docker daemon and the image for the
# current inputs (container.sh build).  Otherwise it is a SKIP, as it is
# inside the container itself.
source "$(dirname "$0")/lib.sh"
CONTAINER="$DEV_DIR/container.sh"

# Skip unless asked for, Docker runs and the current image exists.
need_image()
{
	[[ ${DXX_CONTAINER_TESTS-} == 1 ]] ||
		skip "takes minutes; set DXX_CONTAINER_TESTS=1 or run tools/dev/ci.sh"
	command -v docker >/dev/null || skip "docker not found; install OrbStack or Docker"
	docker info >/dev/null 2>&1 || skip "Docker daemon not running (orb start)"
	docker image inspect "$("$CONTAINER" tag)" >/dev/null 2>&1 ||
		skip "no image $("$CONTAINER" tag); run tools/dev/container.sh build"
}

# Test that the container has no network.
test_runs_offline()
{
	local out
	need_image
	out=$("$CONTAINER" run bash -c 'cat /sys/class/net/*/operstate; ls /sys/class/net' 2>&1)
	assert_eq "$out" "unknown
lo"
}

# Test that the container's toolchain matches the pins: GCC 14, Clang 19,
# ccache, scons, the legacy SDL libraries, and clangd, clang-format and
# clang-tidy from the pinned LLVM release.
test_toolchain_matches_pins()
{
	local out rc
	need_image
	out=$("$CONTAINER" run tools/dev/doctor.sh 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_contains "$out" "ok   llvm 23.1.3"
	assert_contains "$out" "ok   SDL_mixer"
}

# Test that the fast checks pass in the container, offline.
test_fast_checks_pass()
{
	local out rc
	need_image
	out=$("$CONTAINER" check --fast 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_contains "$out" "check.sh: fast checks passed"
}

# Test that the clean clone has upstream/master, so stale_hashes runs.
test_clean_clone_has_upstream()
{
	local out
	need_image
	real_git rev-parse -q --verify upstream/master >/dev/null ||
		skip "no upstream/master here"
	# raw git: the container's clone
	out=$("$CONTAINER" run --clean git rev-parse --verify -q upstream/master 2>&1)
	assert_eq "$out" "$(real_git rev-parse upstream/master)"
}

# Make a throwaway repository holding container.sh, with upstream/master,
# and a fake docker in its bin/: `run` makes a container, a file under
# containers/ named after --name, and its client ignores INT and TERM, as
# the real one does when the container's first process does (it forwards
# them); `rm -f NAME` removes the container, which ends the client.  Print
# the repository's path.
make_container_repo()
{
	local r
	r=$(make_repo) || die "make_repo failed"
	mkdir -p "$r/tools/dev" "$r/bin" "$r/containers"
	cp "$DEV_DIR"/{container,env,deps}.sh "$DEV_DIR"/{toolchain.pins,requirements.lock} "$r/tools/dev/"
	cp -R "$DEV_DIR/container" "$r/tools/dev/"
	cat > "$r/bin/docker" <<DOCKER
#!/usr/bin/env bash
case \$1 in
image) exit 0 ;;
rm) rm -f "$r/containers/\${!#}"; exit 0 ;;
run) ;;
*) exit 9 ;;
esac
trap '' INT TERM
name=unnamed
while [[ \$# -gt 0 ]]; do
	[[ \$1 != --name ]] || name=\$2
	shift
done
: > "$r/containers/\$name"
: > "$r/started"
# 20 s at most, so that a failing test ends.
for _ in \$(seq 200); do
	[[ -e "$r/containers/\$name" ]] || exit 137
	[[ ! -e "$r/finish" ]] || break
	# The client loses its daemon: it fails, the container stays.
	[[ ! -e "$r/lost" ]] || exit 1
	sleep 0.1
done
rm -f "$r/containers/\$name"
exit 3
DOCKER
	chmod +x "$r/bin/docker"
	printf '%s\n' "$r"
}

# Start `container.sh run $3... true` of repo $1 as a job of its own
# process group, wait for its container, send it signal $2 ($4 = group: the
# whole group, as `timeout` does), and print its exit status.  A test file
# run as a background command (check.sh) ignores INT, which no shell below
# it can undo: python3 restores it before container.sh starts.
end_run_early()
{
	local r=$1 sig=$2 target=$3 job
	shift 3
	rm -f "$r/started"
	set -m
	PATH="$r/bin:$PATH" python3 -I -c 'import os, signal, sys
signal.signal(signal.SIGINT, signal.SIG_DFL)
os.execv(sys.argv[1], sys.argv[1:])' "$r/tools/dev/container.sh" run "$@" true > "$r/out" 2>&1 &
	job=$!
	set +m
	for _ in $(seq 100); do
		[[ -e $r/started ]] && break
		sleep 0.1
	done
	[[ -e $r/started ]] || die "no container started: $(cat "$r/out")"
	[[ $target != group ]] || job=-$job
	kill -s "$sig" -- "$job"
	wait "${job#-}"
	echo $?
}

# Test that a run ended by INT or TERM, sent to container.sh alone or to its
# process group, leaves no container, in both kinds of run.
test_run_ended_early_leaves_no_container()
{
	local r sig target opt rc
	r=$(make_container_repo) || die "make_container_repo failed"
	tgit -C "$r" update-ref refs/remotes/upstream/master HEAD
	for sig in TERM INT; do
		for target in alone group; do
			for opt in --clean ''; do
				# shellcheck disable=SC2086  # no option is no argument
				rc=$(end_run_early "$r" "$sig" "$target" $opt) || die "$sig $target $opt"
				assert_eq "$(ls "$r/containers")" "" "$sig $target $opt: containers left"
				[[ $rc -gt 128 ]] || fail "$sig $target $opt: status $rc, not a signal's"
			done
		done
	done
}

# Test that a run that ends by itself passes the container's status on.
test_run_passes_the_status_on()
{
	local r rc
	r=$(make_container_repo) || die "make_container_repo failed"
	: > "$r/finish"
	PATH="$r/bin:$PATH" "$r/tools/dev/container.sh" run --clean true > "$r/out" 2>&1 && rc=0 || rc=$?
	assert_eq "$rc" 3 "$(cat "$r/out")"
}

# Test that a run whose client fails under a running container removes it.
test_run_with_a_lost_client_leaves_no_container()
{
	local r rc
	r=$(make_container_repo) || die "make_container_repo failed"
	: > "$r/lost"
	PATH="$r/bin:$PATH" "$r/tools/dev/container.sh" run --clean true > "$r/out" 2>&1 && rc=0 || rc=$?
	assert_eq "$rc" 1 "$(cat "$r/out")"
	assert_eq "$(ls "$r/containers")" ""
}

# Test that a failing `docker save` fails the export and keeps the last one.
test_failed_save_keeps_the_old_export()
{
	local r out rc file
	r=$(make_container_repo) || die "make_container_repo failed"
	printf '#!/bin/sh\necho partial; exit 1\n' > "$r/bin/docker"
	file=$r/third_party/images/$("$r/tools/dev/container.sh" tag | tr : -).tar.zst
	mkdir -p "${file%/*}"
	echo old > "$file"
	out=$(PATH="$r/bin:$PATH" "$r/tools/dev/container.sh" save 2>&1) && rc=0 || rc=$?
	[[ $rc -ne 0 ]] || fail "save passed: $out"
	assert_eq "$(cat "$file")" old
	assert_eq "$(ls "${file%/*}")" "${file##*/}"
}

# A fake docker for make_container_repo's repository that writes `run`'s
# arguments, one a line, to args; and data directories d1/ and d2/ there.
record_docker_args()
{
	mkdir -p "$1/d1" "$1/d2"
	: > "$1/d1/DESCENT.HOG"
	: > "$1/d2/DESCENT2.HOG"
	cat > "$1/bin/docker" <<DOCKER
#!/bin/sh
[ "\$1" != run ] || printf '%s\\n' "\$@" > "$1/args"
DOCKER
}

# Test that only --data mounts the game data: D1 and D2 read-only, their
# names set for the container, and traces/local/container, writable, for
# what a run keeps; still without a network.
test_data_is_mounted_read_only_when_asked()
{
	local r out rc args mode
	r=$(make_container_repo) || die "make_container_repo failed"
	r=$(cd "$r" && pwd -P)
	record_docker_args "$r"
	tgit -C "$r" update-ref refs/remotes/upstream/master HEAD
	for mode in --clean ''; do
		rm -f "$r/args"
		# shellcheck disable=SC2086  # no option is no argument
		out=$(PATH="$r/bin:$PATH" DXX_D1_DATA="$r/d1" DXX_D2_DATA="$r/d2" \
			"$r/tools/dev/container.sh" run $mode --data true 2>&1) && rc=0 || rc=$?
		assert_eq "$rc" 0 "$out"
		args=$(cat "$r/args")
		assert_contains "$args" "$r/d1:/data/d1:ro"
		assert_contains "$args" "$r/d2:/data/d2:ro"
		assert_contains "$args" "DXX_D1_DATA=/data/d1"
		assert_contains "$args" "DXX_D2_DATA=/data/d2"
		assert_contains "$args" "$r/traces/local/container:/out"
		assert_contains "$args" $'--network\nnone'

		rm -f "$r/args"
		# shellcheck disable=SC2086
		out=$(PATH="$r/bin:$PATH" DXX_D1_DATA="$r/d1" DXX_D2_DATA="$r/d2" \
			"$r/tools/dev/container.sh" run $mode true 2>&1) && rc=0 || rc=$?
		assert_eq "$rc" 0 "$out"
		args=$(cat "$r/args")
		assert_not_contains "$args" /data/
		assert_not_contains "$args" DXX_D2_DATA
		assert_not_contains "$args" traces/local
	done
}

# Test that --data without either game's data fails, naming what is
# missing, and starts no container.
test_data_missing_fails_with_the_reason()
{
	local r out rc
	r=$(make_container_repo) || die "make_container_repo failed"
	r=$(cd "$r" && pwd -P)
	record_docker_args "$r"
	out=$(env -u DXX_D1_DATA PATH="$r/bin:$PATH" DXX_D2_DATA="$r/d2" \
		"$r/tools/dev/container.sh" run --data true 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "DXX_D1_DATA must name the directory of DESCENT.HOG"
	out=$(PATH="$r/bin:$PATH" DXX_D1_DATA="$r/d1" DXX_D2_DATA="$r/d1" \
		"$r/tools/dev/container.sh" run --data true 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "DXX_D2_DATA must name the directory of DESCENT2.HOG"
	[[ ! -e $r/args ]] || fail "a container was started: $(cat "$r/args")"
}

run_tests
