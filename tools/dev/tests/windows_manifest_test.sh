#!/usr/bin/env bash
# The application manifest a Windows build embeds: per-monitor DPI awareness
# for SDL3, upstream's for SDL1.2 and SDL2 (docs/agents/sdl-window.md section
# 8).  SConstruct's own Windows settings run in SCons with nothing executed,
# so the test needs neither Windows nor mingw: it reads windres's command line
# and dependencies, and preprocesses the resource script with that command's
# macros.  That windres embeds the file and Windows obeys it stays untested.
source "$(dirname "$0")/lib.sh"

rc_dir=similar/arch/win32

# Print what SCons would run and use to compile $1's (D1XProgram or
# D2XProgram) resources for SDL major version $2.
resource_dry_run()
{
	local d
	d=$(make_scratch) || die "make_scratch failed"
	cat > "$d/dry-run.sconstruct" <<-'EOF'
		import sys, types
		with open('SConstruct', encoding='utf-8') as f:
		    source, _, _ = f.read().rpartition('\nmain(register_program)\n')
		assert source, 'SConstruct no longer ends in main(register_program)'
		# Python before 3.13 looks a dataclass's module up in sys.modules.
		names = sys.modules.setdefault('dxx_sconstruct', types.ModuleType('dxx_sconstruct')).__dict__
		names.update(globals(), __name__='dxx_sconstruct')
		exec(compile(source, 'SConstruct', 'exec', dont_inherit=True), names)
		program_type = names[ARGUMENTS['program']]
		user_settings = types.SimpleNamespace(builddir=ARGUMENTS['out'], _sdl_major=int(ARGUMENTS['sdl']))
		program = types.SimpleNamespace(user_settings=user_settings, target=program_type.target,
		    env_CPPDEFINES=program_type.env_CPPDEFINES, DXX_VERSION_SEQ='0,0,0')
		env = Environment(tools=['mingw'])
		settings = program_type.Win32PlatformSettings(program, user_settings)
		settings.adjust_environment(program, env)
		Default(settings.platform_objects)
	EOF
	(cd "$REPO_ROOT" && scons -n --tree=all -f "$d/dry-run.sconstruct" "program=$1" "sdl=$2" "out=$d/out") 2>&1
}

# Print the manifest the resource script names under the -D options of the
# windres command in dry run $1.
manifest_named()
{
	local d macros
	d=$(make_scratch) || die "make_scratch failed"
	# windres's own header and the build's version header.
	: > "$d/afxres.h"; : > "$d/vers_id.h"
	mapfile -t macros < <(grep -m1 '^windres ' <<< "$1" | grep -oE -- '-D[^ ]+')
	cc -E -P -x c -I "$d" "${macros[@]}" "$REPO_ROOT/$rc_dir/dxx-rebirth.rc" |
		sed -n 's/.*RT_MANIFEST[[:space:]]*"\([^"]*\)".*/\1/p'
}

# Fail unless both games' resources for SDL major version $1 embed manifest $2
# and are rebuilt when it changes.
assert_manifest()
{
	local program out
	for program in D1XProgram D2XProgram; do
		out=$(resource_dry_run "$program" "$1")
		assert_contains "$out" 'windres ' "$program, SDL $1"
		assert_eq "$(manifest_named "$out")" "$2" "$program, SDL $1: the embedded manifest"
		assert_contains "$out" "+-$rc_dir/$2" "$program, SDL $1: the dependency"
	done
}

# Print the text of element $2 of manifest $1.
manifest_setting()
{
	python3 -I - "$REPO_ROOT/$rc_dir/$1" "$2" <<-'EOF'
		import sys, xml.etree.ElementTree as ET
		for e in ET.parse(sys.argv[1]).iter():
		    if e.tag.rpartition('}')[2] == sys.argv[2]:
		        print(e.tag, e.text)
	EOF
}

need_scons()
{
	command -v scons >/dev/null || skip 'no scons in PATH'
}

# Test that an SDL3 build embeds the per-monitor manifest.
test_sdl3_embeds_the_per_monitor_manifest()
{
	need_scons
	assert_manifest 3 dxx-rebirth-sdl3.manifest
}

# Test that SDL1.2 and SDL2 builds keep upstream's manifest.
test_older_sdl_keeps_upstreams_manifest()
{
	need_scons
	assert_manifest 1 dxx-rebirth.manifest
	assert_manifest 2 dxx-rebirth.manifest
}

# Test that the SDL3 manifest asks for what SDL itself would, had a manifest
# not settled it: Per-Monitor V2, and per monitor on a Windows without it.
# The namespaces are part of the setting: Windows ignores one in another.
test_the_sdl3_manifest_is_per_monitor_v2()
{
	assert_eq "$(manifest_setting dxx-rebirth-sdl3.manifest dpiAwareness)" \
		'{http://schemas.microsoft.com/SMI/2016/WindowsSettings}dpiAwareness PerMonitorV2, PerMonitor'
	assert_eq "$(manifest_setting dxx-rebirth-sdl3.manifest dpiAware)" \
		'{http://schemas.microsoft.com/SMI/2005/WindowsSettings}dpiAware true/pm'
}

run_tests
