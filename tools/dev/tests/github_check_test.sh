#!/usr/bin/env bash
# Behaviour of tools/dev/github_check.py, which says whether the Linux checks
# on GitHub passed for a commit, with a fake gh serving JSON from files.
source "$(dirname "$0")/lib.sh"

# Make a scratch repository holding the script and check.sh (for --parts)
# and a fake gh; print its path.  The fake logs its arguments to gh.log and
# prints runs.json for `run list`, view-ID.json for `run view ID`; without
# the file it fails.
make_checkout()
{
	local r
	r=$(make_repo) || die "make_repo failed"
	mkdir -p "$r/tools/dev"
	cp "$DEV_DIR/github_check.py" "$DEV_DIR/check.sh" "$DEV_DIR/env.sh" "$r/tools/dev/"
	cat > "$r/gh" <<FAKE
#!/bin/sh
echo "\$*" >> "$r/gh.log"
case "\$1 \$2" in
'run list') cat "$r/runs.json" ;;
'run view') cat "$r/view-\$3.json" ;;
*) exit 9 ;;
esac
FAKE
	chmod +x "$r/gh"
	printf '%s\n' "$r"
}

# Print one run of `gh run list`: id $1, checked commit $2, conclusion $3,
# creation time $4, the workflow's branch $5.
run_entry()
{
	printf '{"databaseId":%s,"displayTitle":"Linux checks %s","status":"completed",' "$1" "$2"
	printf '"conclusion":"%s","createdAt":"%s","headBranch":"%s","url":"https://example.invalid/%s"}' \
		"$3" "${4:-2026-12-28T10:00:00Z}" "${5:-sdl-gpu-port}" "$1"
}

# Write view-$2.json into repo $1: conclusion $3, then "NAME=CONCLUSION"
# per job.
view()
{
	local r=$1 run=$2 conclusion=$3 j json=''
	shift 3
	for j in "$@"; do
		json+="${json:+,}{\"name\":\"${j%=*}\",\"conclusion\":\"${j#*=}\"}"
	done
	printf '{"status":"completed","conclusion":"%s","jobs":[%s]}\n' "$conclusion" "$json" \
		> "$r/view-$run.json"
}

good_jobs=(image=success "part shell_tests=success" "part tidy=success"
	"part sanitizer_tests=success" "part rest=success")

# Run the script of repo $1 on its HEAD.
ask()
{
	DXX_GH=$1/gh python3 "$1/tools/dev/github_check.py" HEAD 2>&1
}

# Test that a successful run of HEAD with every part job passes, naming the
# run, and that gh is asked about the fork's repository.
test_passed_run_of_the_commit_passes()
{
	local r head out
	r=$(make_checkout) || die "make_checkout failed"
	head=$(tgit -C "$r" rev-parse HEAD)
	printf '[%s]\n' "$(run_entry 7 "$head" success)" > "$r/runs.json"
	view "$r" 7 success "${good_jobs[@]}"
	out=$(ask "$r")
	assert_eq "$?" 0 "$out"
	assert_contains "$out" "https://example.invalid/7"
	assert_contains "$out" "$head"
	assert_eq "$(grep -c -- '-R neostar/dxx-rebirth' "$r/gh.log")" 2
	assert_contains "$(cat "$r/gh.log")" "--workflow linux-check.yml"
}

# Test that a missing, unfinished, failed or partial run is no pass: none
# for the commit, one of another commit, one from another branch's workflow,
# a newer failed run over an older good one, a failed or skipped or absent
# part job.
test_anything_short_of_a_full_pass_fails()
{
	local r head out rc old=0000000000000000000000000000000000000000
	r=$(make_checkout) || die "make_checkout failed"
	head=$(tgit -C "$r" rev-parse HEAD)
	view "$r" 7 success "${good_jobs[@]}"
	view "$r" 8 failure "${good_jobs[@]}"
	for runs in "" "$(run_entry 7 "$old" success)" "$(run_entry 7 "${head:0:12}" success)" \
		"$(run_entry 7 "$head" success 2026-12-28T10:00:00Z t98-linux-actions)" \
		"$(run_entry 7 "$head" success),$(run_entry 8 "$head" failure 2026-12-28T11:00:00Z)" \
		"$(run_entry 7 "$head" '')" "$(run_entry 7 "$head" cancelled)"; do
		printf '[%s]\n' "$runs" > "$r/runs.json"
		out=$(ask "$r") && rc=0 || rc=$?
		assert_eq "$rc" 1 "$runs: $out"
		assert_contains "$out" "no pass"
	done
	printf '[%s]\n' "$(run_entry 7 "$head" success)" > "$r/runs.json"
	local jobs
	for jobs in "part rest=failure" "part rest=skipped" "part other=success"; do
		view "$r" 7 success "${good_jobs[@]:0:4}" "$jobs"
		out=$(ask "$r") && rc=0 || rc=$?
		assert_eq "$rc" 1 "$jobs: $out"
		assert_contains "$out" "part rest"
	done
	view "$r" 7 failure "${good_jobs[@]}"
	out=$(ask "$r") && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
}

# Test that a gh that is missing, fails or prints no JSON is no pass, and
# that a missing commit is a usage error.
test_broken_gh_is_no_pass()
{
	local r out rc
	r=$(make_checkout) || die "make_checkout failed"
	out=$(ask "$r") && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "no pass"
	echo 'not json' > "$r/runs.json"
	out=$(ask "$r") && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "no pass"
	out=$(DXX_GH=$r/none python3 "$r/tools/dev/github_check.py" HEAD 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "no pass"
	out=$(DXX_GH=$r/gh python3 "$r/tools/dev/github_check.py" nothing 2>&1) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
}

run_tests --parallel
