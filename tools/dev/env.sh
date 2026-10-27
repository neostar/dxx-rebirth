# shellcheck shell=bash
# Environment shared by the tools in tools/dev and their tests; sourced,
# not run.

# git's repository variables.  Inside a git hook git exports some of them
# for the repository being committed to; the shell tests must never see
# any of them, or their throwaway repositories become that repository.
# shellcheck disable=SC2034  # used by the scripts sourcing this file
dev_git_repo_vars=(GIT_DIR GIT_INDEX_FILE GIT_WORK_TREE GIT_COMMON_DIR
	GIT_OBJECT_DIRECTORY GIT_ALTERNATE_OBJECT_DIRECTORIES GIT_PREFIX
	GIT_NAMESPACE)

# Sanitizer failures exit non-zero instead of calling abort(): on macOS an
# abort brings up a CrashReporter dialog.  LeakSanitizer is unsupported on
# Apple Silicon macOS (use `leaks --atExit` there); elsewhere it stays on.
# Settings already in the environment win.
if [[ $(uname -s) == Darwin ]]; then
	_dev_detect_leaks=0
else
	_dev_detect_leaks=1
fi
export ASAN_OPTIONS=${ASAN_OPTIONS:-abort_on_error=0:halt_on_error=1:detect_leaks=$_dev_detect_leaks}
export UBSAN_OPTIONS=${UBSAN_OPTIONS:-print_stacktrace=1:halt_on_error=1:abort_on_error=0}
unset _dev_detect_leaks

# This machine's OS (darwin, linux) and platform (OS-ARCH, as in the
# manifest's `prebuilt` lines).
# shellcheck disable=SC2034  # used by the scripts sourcing this file
dev_os=$(uname -s | tr '[:upper:]' '[:lower:]')
# shellcheck disable=SC2034
dev_platform=$dev_os-$(uname -m)

# How many jobs the tools run at once: DXX_JOBS, else the performance-core
# count (Apple Silicon), else every CPU.
# shellcheck disable=SC2034  # used by the scripts sourcing this file
dev_jobs=${DXX_JOBS:-$(sysctl -n hw.perflevel0.physicalcpu 2>/dev/null ||
	sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)}
# Anything but a positive integer would make check.sh wait forever for a
# free job slot; refuse it in every tool that sources this file.
if [[ ! $dev_jobs =~ ^[1-9][0-9]*$ ]]; then
	echo "env.sh: DXX_JOBS must be a positive integer, got '$dev_jobs'" >&2
	exit 2
fi

# The pinned dependencies (tools/dev/toolchain.pins): deps.sh fetches
# their sources once into the sha256-verified cache and builds them into the
# prefix, one per OS and architecture; both are gitignored under
# third_party/.  DXX_DEPS_CACHE and DXX_DEPS_PREFIX override them.
_dev_root=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
# A linked worktree has no dependencies of its own: each path below that
# is missing defaults to the main clone's (the directory holding git's
# common dir), so builds there need no exported paths.
if _dev_main=$(git -C "$_dev_root" rev-parse --path-format=absolute --git-common-dir 2>/dev/null); then
	_dev_main=${_dev_main%/*}
else
	_dev_main=$_dev_root
fi
_dev_default()
{
	if [[ -e $_dev_root/$1 || ! -e $_dev_main/$1 ]]; then echo "$_dev_root/$1"; else echo "$_dev_main/$1"; fi
}
# shellcheck disable=SC2034  # used by the scripts sourcing this file
dev_deps_cache=${DXX_DEPS_CACHE:-$(_dev_default third_party/cache)}
# shellcheck disable=SC2034
dev_deps_prefix=${DXX_DEPS_PREFIX:-$(_dev_default "third_party/$dev_platform")}
# The Python venv from tools/dev/requirements.lock (deps.sh venv): Python,
# FLIP and numpy, and the pinned shellcheck and cmake.  When it exists its
# bin comes first on PATH, so the fork's tools run the pinned versions.
# DXX_VENV overrides it.
# shellcheck disable=SC2034
dev_venv=${DXX_VENV:-$(_dev_default "third_party/venv-$dev_platform")}
if [[ -x $dev_venv/bin/python3 && :$PATH: != *":$dev_venv/bin:"* ]]; then
	export PATH=$dev_venv/bin:$PATH
fi
unset _dev_root _dev_main
unset -f _dev_default

# The DXX_* settings the shell tests may see: the ones that pick this
# machine's tools and caches or opt into slow tests.  Any other DXX_*
# (a token, DXX_ALLOW_LARGE_COMMIT, a test's own override) stays out.
# shellcheck disable=SC2034  # used by the scripts sourcing this file
dev_test_dxx_vars=(DXX_JOBS DXX_VENV DXX_DEPS_PREFIX DXX_DEPS_CACHE DXX_BUILD_TESTS
	DXX_REPRO_TESTS DXX_CONTAINER_TESTS)

# Fill array $1 with NAME=VALUE for each variable the shell tests may see
# (ADR 4): the basics, the DXX_* settings above, the sanitizer options set
# above and SDL_MAC_BACKGROUND_APP (no-window.sh); everything else in the
# caller's environment stays out.
dev_test_env()
{
	local -n _env=$1
	local v
	_env=()
	for v in PATH HOME TMPDIR LANG LC_ALL TZ USER ASAN_OPTIONS UBSAN_OPTIONS \
		SDL_MAC_BACKGROUND_APP "${dev_test_dxx_vars[@]}"; do
		[[ -v $v ]] && _env+=("$v=${!v}")
	done
}

# Print the path of LLVM tool $1 (clangd, clang-format, clang-tidy): the
# pinned LLVM release that deps.sh installs into the prefix, never
# Homebrew's or Xcode's.
dev_llvm_tool()
{
	echo "$dev_deps_prefix/opt/llvm/bin/$1"
}

# Keep directory $1 (made if missing) out of Time Machine backups: a
# sticky exclusion (`tmutil addexclusion` without -p), which needs no sudo
# and stays with the directory, added once (`tmutil isexcluded`).
# DXX_TMUTIL names the program (default tmutil); without it (the
# container) this is a SKIP.
dev_tm_exclude()
{
	local tm=${DXX_TMUTIL:-tmutil}
	if ! command -v "$tm" >/dev/null; then
		echo "SKIP time machine: $tm not found; $1 stays in backups"
		return 0
	fi
	mkdir -p "$1" || return 0
	"$tm" isexcluded "$1" 2>/dev/null | grep -q '^\[Excluded\]' && return 0
	"$tm" addexclusion "$1" || echo "WARN time machine: $tm addexclusion $1 failed"
}

# Print the sha256 of file $1, or of the standard input without one:
# sha256sum on Linux, shasum on the Mac.
dev_sha256()
{
	if command -v sha256sum >/dev/null; then
		sha256sum "$@"
	else
		shasum -a 256 "$@"
	fi | awk '{print $1}'
}

# Print the Python version that manifest $1 pins for the venv.
dev_venv_python()
{
	awk '$1 == "venv" && $2 == "python" {print $3}' "$1"
}

# Print what the venv of manifest $1 records in venv.stamp: its Python
# version and the sha256 of the lockfile next to the manifest.
dev_venv_pins()
{
	printf 'python %s\nlock %s\n' "$(dev_venv_python "$1")" \
		"$(dev_sha256 "$(dirname "$1")/requirements.lock" 2>/dev/null)"
}
