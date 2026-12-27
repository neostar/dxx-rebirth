#!/usr/bin/env bash
# The pinned FluidSynth (tools/dev/toolchain.pins) survives a SoundFont with
# modulator destinations outside its generator array (CVE-2026-111123,
# #88).  Slow and opt-in (DXX_BUILD_TESTS=1): build the pinned checkout from
# the dependency cache with deps.sh's FluidSynth options and
# AddressSanitizer, in the library itself, and run
# fluidsynth_modulator_probe.c against it, which writes the SoundFont, loads
# it and plays a note into a buffer.  Without the checkout (the reference
# container, which keeps no source cache) it is a SKIP.
source "$(dirname "$0")/lib.sh"

test_pinned_fluidsynth_survives_out_of_range_modulators()
{
	local d commit src name dir out dest rc=0 opts=() fetched=()
	[[ ${DXX_BUILD_TESTS-} == 1 ]] || skip "builds FluidSynth; set DXX_BUILD_TESTS=1 to run"
	commit=$(awk '$2 == "fluidsynth" {print $3}' "$DEV_DIR/toolchain.pins")
	[[ -n $commit ]] || die "toolchain.pins pins no fluidsynth commit"
	src=$dev_deps_cache/fluidsynth-$commit
	[[ -d $src ]] || skip "no FluidSynth checkout $src; run tools/dev/deps.sh fetch"
	while read -r _ name commit _; do
		dir=$dev_deps_cache/$name-$commit
		[[ -d $dir ]] || die "no checkout $dir; run tools/dev/deps.sh fetch"
		fetched+=("-DFETCHCONTENT_SOURCE_DIR_$(tr '[:lower:]' '[:upper:]' <<<"$name")=$dir")
	done < <(grep '^fetchcontent ' "$DEV_DIR/toolchain.pins")
	# deps.sh's options for FluidSynth, so that the library under test is
	# the one the game gets, but for the sanitizer.
	read -ra opts <<< "$(sed -n '/^cmake_options_fluidsynth()/,/^}/p' "$DEV_DIR/deps.sh" |
		bash -c 'source /dev/stdin; cmake_options_fluidsynth' | tr '\n' ' ')"
	[[ ${#opts[@]} -gt 0 ]] || die "no cmake_options_fluidsynth in deps.sh"

	d=$(make_scratch) || die "make_scratch failed"
	local asan='-fsanitize=address -fno-omit-frame-pointer -g'
	{ cmake -S "$src" -B "$d/build" -DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_C_FLAGS="$asan" -DCMAKE_CXX_FLAGS="$asan" \
		-DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=address \
		-DCMAKE_IGNORE_PREFIX_PATH='/opt/homebrew;/usr/local' \
		-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF -DFETCHCONTENT_FULLY_DISCONNECTED=ON \
		"${fetched[@]+"${fetched[@]}"}" "${opts[@]}" &&
		cmake --build "$d/build" --target libfluidsynth --parallel "$dev_jobs"; } \
		> "$d/build.log" 2>&1 || { tail -n 20 "$d/build.log" >&2; die "FluidSynth did not build"; }
	grep -q -- '-fsanitize=address' "$d/build/CMakeCache.txt" || die "the build lost ASan"
	# shellcheck disable=SC2086  # $asan is a list of flags
	cc $asan -I"$d/build/include" -I"$src/include" \
		"$DEV_DIR/tests/fluidsynth_modulator_probe.c" -L"$d/build/src" -lfluidsynth \
		-Wl,-rpath,"$d/build/src" -o "$d/probe" || die "the probe did not build"

	out=$("$d/probe" "$d/probe.sf2" 2>&1) || rc=$?
	printf '%s\n' "$out" | grep -E '^probe:|ERROR: AddressSanitizer|SUMMARY:' | sed 's/^/    /'
	assert_not_contains "$out" "AddressSanitizer"
	assert_contains "$out" "probe: loaded and played"
	for dest in 63 255; do
		assert_contains "$out" \
			"Ignoring SoundFont modulator with invalid generator destination $dest"
	done
	[[ $rc -eq 0 ]] || fail "probe exited $rc"
}

run_tests
