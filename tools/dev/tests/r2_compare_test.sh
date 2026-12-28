#!/usr/bin/env bash
# Command-line behaviour of tools/dev/r2_compare.py: compare the game's
# frame hash log with the replay's (R2), and two record hash files.  The
# logs here are synthetic; real ones derive from the licensed data and stay
# out of git.
source "$(dirname "$0")/lib.sh"
CMP="$DEV_DIR/r2_compare.py"

# A run's logs in directory $1: the game's log of 2 title frames, 3 demo
# frames and 1 title frame after it, the replay's log of the same 6 frames
# under their global indices, and the run's output with the recorder's
# exit note.
write_run()
{
	local i=0 h
	{
		printf '# no demo\n0 640x480 %016x\n1 640x480 %016x\n' 10 11
		printf '# demo playback demos/d.dem\n0 640x480 %016x\n1 640x480 %016x\n2 640x480 %016x\n' 12 13 14
		printf '# no demo\n0 640x480 %016x\n' 15
	} > "$1/game.log"
	: > "$1/replay.log"
	for h in 10 11 12 13 14 15; do
		printf '%d 640x480 %016x\n' "$i" "$h" >> "$1/replay.log"
		i=$((i + 1))
	done
	printf 'noise\nDXX_DBG_TRACE: recorded frames 0-5 of 0-99\n' > "$1/run.out"
}

# Compare the run in directory $1, printing the output.
frames()
{
	python3 "$CMP" frames --run-output "$1/run.out" --last 99 --first-file "$1/first" \
		"$1/game.log" "$1/replay.log" 2>&1
}

# Test that a replay equal to the game on every global frame passes, saying
# how many frames were compared and how many of them were the demo's.
test_equal_logs_pass()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	out=$(frames "$d") && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_eq "$out" "R2: 6/6 frames identical (3 of the demo's)"
	[[ ! -e $d/first ]] || fail "a first differing frame is named on a pass"
}

# Test that a differing hash fails and names the frame by its global index
# and by its place in the game log's section.
test_differing_frame_is_named()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	sed 's/000000000000000d$/00000000000000ff/' "$d/replay.log" > "$d/r" && mv "$d/r" "$d/replay.log"
	out=$(frames "$d") && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_eq "$out" "R2: 5/6 frames identical; first difference: frame 3 (section '# demo playback demos/d.dem', frame 1)"
	assert_eq "$(cat "$d/first")" 3
}

# Test that a differing size alone fails too.
test_differing_size_fails()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	sed 's/^5 640x480/5 320x200/' "$d/replay.log" > "$d/r" && mv "$d/r" "$d/replay.log"
	out=$(frames "$d") && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "first difference: frame 5"
}

# Check that the run in directory $1 is unusable (status 2), with $2 in the
# message.
assert_unusable()
{
	local out rc
	out=$(frames "$1") && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "$2"
}

# Test that a game log or a replay log shorter or longer than the recording
# fails, whatever the frames they share say.
test_frame_counts_must_match()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	sed '$d' "$d/replay.log" > "$d/r" && mv "$d/r" "$d/replay.log"
	assert_unusable "$d" "the game presented 6 frames, the trace records 6, the replay gave 5"
	write_run "$d"
	echo '6 640x480 0000000000000010' >> "$d/replay.log"
	assert_unusable "$d" "the replay gave 7"
	write_run "$d"
	echo '1 640x480 0000000000000010' >> "$d/game.log"
	assert_unusable "$d" "the game presented 7 frames"
}

# Test that a missing, empty or malformed log fails.
test_unreadable_logs_fail()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	rm "$d/replay.log"
	assert_unusable "$d" "replay.log"
	write_run "$d"
	: > "$d/replay.log"
	assert_unusable "$d" "the replay gave 0"
	write_run "$d"
	: > "$d/game.log"
	assert_unusable "$d" "game.log"
	write_run "$d"
	printf '6 640x4' >> "$d/replay.log"
	assert_unusable "$d" "replay.log:7: not a frame line"
	write_run "$d"
	sed 's/^3 /4 /' "$d/replay.log" > "$d/r" && mv "$d/r" "$d/replay.log"
	assert_unusable "$d" "replay.log:4: frame 4 where frame 3 belongs"
	write_run "$d"
	sed 's/^2 640/7 640/' "$d/game.log" > "$d/r" && mv "$d/r" "$d/game.log"
	assert_unusable "$d" "not numbered from 0"
}

# Test that a run without a demo frame fails: nothing of S2 was compared.
test_no_demo_frame_fails()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	sed 's/^# demo playback.*/# no demo/' "$d/game.log" > "$d/r" && mv "$d/r" "$d/game.log"
	assert_unusable "$d" "no demo frame"
}

# Test that the recorder's exit note must show a whole trace: present once,
# from frame 0, short of the last frame asked for, and no sign that the
# recording ended early or the game did not end by itself.
test_exit_note_must_show_a_whole_trace()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	write_run "$d"
	echo noise > "$d/run.out"
	assert_unusable "$d" "no recorder exit note"
	write_run "$d"
	echo 'DXX_DBG_TRACE: recorded frames 0-5 of 0-99' >> "$d/run.out"
	assert_unusable "$d" "2 recorder exit notes"
	write_run "$d"
	echo 'DXX_DBG_TRACE: recorded frames 1-5 of 0-99' > "$d/run.out"
	assert_unusable "$d" "starts at frame 1"
	write_run "$d"
	echo 'DXX_DBG_TRACE: recorded frames 0-99 of 0-99' > "$d/run.out"
	assert_unusable "$d" "reached its last frame"
	write_run "$d"
	echo 'DXX_DBG_TRACE: recording ended: the render target changed from 1x1 to 2x2 at frame 4' >> "$d/run.out"
	assert_unusable "$d" "recording ended"
	write_run "$d"
	echo 'run.sh: d2x-rebirth still runs 30 s after TERM; killing it' >> "$d/run.out"
	assert_unusable "$d" "still runs"
	write_run "$d"
	echo 'no-window.sh: new crash report of the run: /x.ips' >> "$d/run.out"
	assert_unusable "$d" "crash report"
	write_run "$d"
	echo "run.sh: d2x-rebirth: hidden run opened audio driver 'coreaudio', not dummy or disk" >> "$d/run.out"
	assert_unusable "$d" "hidden run"
	write_run "$d"
	echo 'run.sh: d2x-rebirth: stderr still open 5 s after the run; cannot check its audio driver' >> "$d/run.out"
	assert_unusable "$d" "cannot check its audio"
	write_run "$d"
	rm "$d/run.out"
	assert_unusable "$d" "run.out"
}

# Write record hash file $1 from the lines in the other arguments.
write_records()
{
	local f=$1
	shift
	printf '%s\n' "$@" > "$f"
}

# Compare frame $2 of the record hash files game and replay in directory $1.
records()
{
	python3 "$CMP" records "$1/game" "$1/replay" "$2" 2>&1
}

# Test that the first record after which the pixels differ is named, with
# what it did.
test_first_differing_record_is_named()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_records "$d/game" '4 0 0000000000000001 clear' '4 1 0000000000000002 draw slot=3' \
		'4 2 0000000000000003 draw slot=4' '4 3 0000000000000003 present'
	write_records "$d/replay" '4 0 0000000000000001 clear' '4 1 0000000000000002 draw slot=3' \
		'4 2 00000000000000ff draw slot=4' '4 3 00000000000000ff present'
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_eq "$out" "R2: first differing record: frame 4, record 2 (draw slot=4)"
}

# Test that records that are not the same calls, or one stream ending before
# the other, are differences too.
test_differing_record_streams()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_records "$d/game" '4 0 0000000000000001 clear' '4 1 0000000000000002 draw slot=3'
	write_records "$d/replay" '4 0 0000000000000001 clear' '4 1 0000000000000002 draw slot=9'
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "record 1 (draw slot=3; the replay: draw slot=9)"
	write_records "$d/replay" '4 0 0000000000000001 clear'
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 1 "$out"
	assert_contains "$out" "record 1 (draw slot=3; the replay: nothing)"
}

# Test that equal records say so with status 0, and that a frame without
# records on either side, or a missing or malformed file, fails.
test_record_files_fail_closed()
{
	local d out rc
	d=$(make_scratch) || die "make_scratch failed"
	write_records "$d/game" '4 0 0000000000000001 clear'
	write_records "$d/replay" '4 0 0000000000000001 clear'
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 0 "$out"
	assert_contains "$out" "all 1 records of frame 4 are equal"
	out=$(records "$d" 5) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	assert_contains "$out" "no record of frame 5"
	echo 'garbage' >> "$d/replay"
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
	rm "$d/replay"
	out=$(records "$d" 4) && rc=0 || rc=$?
	assert_eq "$rc" 2 "$out"
}

run_tests
