#!/usr/bin/env bash
# Tests that the committed coverage matrix (common/render/rtrace/
# coverage_matrix.txt, #20) still cites what it says it does: a rebase that
# moves a cited line fails here until the rule is checked again.

source "$(dirname "$0")/lib.sh"

matrix=common/render/rtrace/coverage_matrix.txt

# Succeed if every citation (`path:line`, then the line's text in backticks)
# of matrix $1 holds in this tree and every unreachable rule has one; print
# what does not.
citations_hold()
{
	local rule rest path line text rc=0 found=0
	# shellcheck disable=SC2016  # literal backticks
	local cite='([A-Za-z0-9_./-]+\.(cpp|h)):([0-9]+) `([^`]+)`'
	while IFS= read -r rule; do
		[[ -z $rule || $rule == '#'* ]] && continue
		rest=$rule found=0
		while [[ $rest =~ $cite ]]; do
			path=${BASH_REMATCH[1]} line=${BASH_REMATCH[3]} text=${BASH_REMATCH[4]}
			rest=${rest#*"${BASH_REMATCH[0]}"}
			found=1
			if [[ $(sed -n "${line}p" "$REPO_ROOT/$path" 2>/dev/null) != *"$text"* ]]; then
				echo "$path:$line does not hold '$text'"
				rc=1
			fi
		done
		if [[ $rule == unreachable* && $found -eq 0 ]]; then
			echo "an unreachable rule cites no line with its text: ${rule%%:*}"
			rc=1
		fi
	done < "$1" || return 1
	return "$rc"
}

# The front end: what builds the game's draws.  common/render holds the
# device and its adapters beside it, so only the two headers that draw are in.
front_end=(similar d1x-rebirth d2x-rebirth common/2d common/3d common/main common/misc
	common/arch common/texmap common/include common/ui common/render/frame_setup.h)

# Succeed if no line of the front end under $1, nor of the further files $3...,
# matches the extended regex $2; print those that do.  A missing path fails.
nowhere_in_front_end()
{
	local root=$1 pattern=$2 path paths=() status
	shift 2
	for path in "${front_end[@]}" "$@"; do
		paths+=("$root/$path")
	done
	grep -rnE "$pattern" "${paths[@]}"
	status=$?
	[[ $status -eq 1 ]]
}

# The matrix's topology rules rest on these: no draw asks for a triangle list,
# and only ambient.h gives a draw call a texture or builds one.
no_triangles_drawn()
{
	nowhere_in_front_end "$1" 'topology::triangles' common/render/ambient.h
}

no_texture_set_outside_ambient()
{
	nowhere_in_front_end "$1" '\.texture[[:space:]]*=([^=]|$)'
}

no_draw_call_built_outside_ambient()
{
	nowhere_in_front_end "$1" 'draw_call([[:space:]]+[a-z_]+)?[[:space:]]*\{'
}

test_the_committed_matrix_cites_what_it_says()
{
	local out
	out=$(citations_hold "$REPO_ROOT/$matrix") ||
		fail "the matrix's citations: $out"
}

test_a_moved_or_missing_citation_fails()
{
	local dir rule
	dir=$(mktemp -d) || { fail "mktemp"; return; }
	# shellcheck disable=SC2016  # literal backticks
	for rule in \
		'unreachable : common/render/ambient.h:1 `.topology = topology::fan,`' \
		'reachable : nothing/here.cpp:1 `x`' \
		'unreachable : no citation at all'; do
		printf '%s\n' "$rule" > "$dir/m"
		citations_hold "$dir/m" >/dev/null && fail "accepted: $rule"
	done
	citations_hold "$dir/absent" >/dev/null 2>&1 && fail "accepted an absent matrix"
	rm -rf "$dir"
}

# Check $1 holds here, and fails on line $2 planted in each part of the front
# end, and on a tree that lacks one.
holds_and_fails_on()
{
	local check=$1 violation=$2 dir path file
	"$check" "$REPO_ROOT" || fail "$check: the front end holds a line it must not"
	dir=$(mktemp -d) || { fail "mktemp"; return; }
	for path in "${front_end[@]}" common/render/ambient.h; do
		if [[ $path == *.h ]]; then
			mkdir -p "$dir/${path%/*}" && touch "$dir/$path"
		else
			mkdir -p "$dir/$path"
		fi
	done
	"$check" "$dir" >/dev/null || fail "$check: failed on an empty front end"
	for path in "${front_end[@]}"; do
		file=$dir/$path
		[[ $path == *.h ]] || file=$file/planted.cpp
		echo "$violation" > "$file"
		"$check" "$dir" >/dev/null && fail "$check: missed '$violation' in $path"
		: > "$file"
	done
	rm -rf "$dir/common/3d"
	"$check" "$dir" >/dev/null 2>&1 && fail "$check: accepted a tree without common/3d"
	rm -rf "$dir"
}

test_the_front_end_draws_no_triangle_list()
{
	holds_and_fails_on no_triangles_drawn 'call(render::topology::triangles, v)'
}

test_only_ambient_gives_a_draw_a_texture()
{
	holds_and_fails_on no_texture_set_outside_ambient 'call.texture = slot;'
}

test_only_ambient_builds_a_draw_call()
{
	holds_and_fails_on no_draw_call_built_outside_ambient 'render::draw_call call{};'
}

run_tests
