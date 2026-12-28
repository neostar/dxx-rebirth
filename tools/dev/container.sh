#!/usr/bin/env bash
# Build and use the Linux reference container (tools/dev/container/Dockerfile),
# where tools/dev/ci.sh runs its Linux leg (ADR 4).
#
#   container.sh build          build the image (fetches the sources first),
#                               then remove older dxx-rebirth-ref images
#   container.sh tag            print the image tag for the current inputs
#   container.sh run [--clean] [--data] CMD...  run CMD offline in /work
#   container.sh check [--clean] [--fast] tools/dev/check.sh there
#   container.sh prune          remove every dxx-rebirth-ref image but the
#                               current one, dangling ones (by label) among
#                               them; never another project's images, and
#                               never the build cache, which Docker cannot
#                               filter by project
#   container.sh save           export the current image to third_party/images,
#                               replacing the one exported before
#   container.sh load           import that export, without snapshot.ubuntu.com
#
# The image is tagged by a hash of everything it is built from (Dockerfile,
# manifest, lockfile, deps.sh, env.sh), so a stale image is never used; it
# stays local and is never pushed to a registry.  run and check start a
# fresh container with --network none, a fixed locale (C.UTF-8) and
# timezone (UTC), and never mount the worktree:
#   default: /work is a fresh repository holding a copy of the working
#     tree (tracked and untracked files, not ignored ones), committed;
#   --clean: /work is a fresh `git clone` of the commit under test (HEAD)
#     from the clone's git directory, mounted read-only; uncommitted
#     changes are excluded.
# Both fetch upstream/master from that read-only git directory, so the
# checks that compare against upstream run (the default also fetches the
# fork's branches, whose commits those checks look up); without it the run
# fails rather than letting those checks SKIP.
# --data also mounts the licensed game data (docs/agents/game-data.md)
# read-only, the directory DXX_D1_DATA names at /data/d1 and DXX_D2_DATA's
# at /data/d2, with those variables set to them in the container, and
# traces/local/container, writable, at /out, for what a run keeps; it
# fails, starting nothing, when either variable names no data.  Without it
# the container sees neither.
# Neither keeps a build cache.  The container is named and removed when
# container.sh ends, on INT and TERM too: the client forwards those to the
# container's first process, which ignores them.  The Docker daemon must be running (on the
# Mac: `orb start`).
set -eu
dev_dir=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$dev_dir/../.." && pwd)
source "$dev_dir/env.sh"
manifest=$dev_dir/toolchain.pins

usage()
{
	echo "usage: $0 build|tag|run [--clean] [--data] CMD...|check [--clean] [--fast]|prune|save|load" >&2
	exit 2
}

# Print the reference pinned by `image <name>` in the manifest.
image_ref()
{
	awk -v n="$1" '$1 == "image" && $2 == n {print $3}' "$manifest"
}

# The label the Dockerfile puts on the reference image (and so on every
# dangling one it leaves behind): prune removes images by it, never others.
image_label=dxx-rebirth.reference-image

# Remove every dxx-rebirth-ref image but the one for the current inputs,
# and the dangling images that carry the label.
remove_old_images()
{
	local tag old
	tag=$(image_tag)
	docker image ls --format '{{.Repository}}:{{.Tag}}' dxx-rebirth-ref |
		while read -r old; do
			[[ $old == "$tag" ]] || docker rmi "$old" >/dev/null
		done
	docker image prune -f --filter "label=$image_label" >/dev/null
}

# The one exported image: third_party/images, gitignored.
images_dir=$root/third_party/images

image_tag()
{
	echo "dxx-rebirth-ref:$(cat "$dev_dir/container/Dockerfile" "$manifest" \
		"$dev_dir/requirements.lock" "$dev_dir/deps.sh" "$dev_dir/env.sh" |
		dev_sha256 | cut -c1-12)"
}

# The container of the run in progress and the pid of its docker client.
container='' client=''
# Remove that container, its client first, so that it cannot create it late.
stop_container()
{
	[[ -n $container ]] || return 0
	[[ -z $client ]] || kill -KILL "$client" 2>/dev/null || true
	docker rm -f "$container" >/dev/null 2>&1 || true
	container=
}
# Fail unless variable $1 names a directory holding file $2; else append to
# the caller's array mounts what mounts that directory at /data/$3.
mount_data()
{
	local dir=${!1-}
	[[ -n $dir && -f $dir/$2 ]] ||
		{ echo "container.sh: --data: $1 must name the directory of $2" >&2; exit 1; }
	mounts+=(-v "$(cd "$dir" && pwd -P):/data/$3:ro" -e "$1=/data/$3")
}

# Run the remaining arguments offline in the image, in /work (see above).
# The client runs as a job, under an EXIT trap: a signal that reaches
# container.sh while it waits for a job ends it, and runs the trap, at
# once; after a foreground command it would act only when that ends.
run_offline()
{
	local tag clean=0 mounts=()
	[[ ${1-} == --clean ]] && { clean=1; shift; }
	if [[ ${1-} == --data ]]; then
		shift
		mount_data DXX_D1_DATA DESCENT.HOG d1
		mount_data DXX_D2_DATA DESCENT2.HOG d2
		mkdir -p "$root/traces/local/container"
		mounts+=(-v "$root/traces/local/container:/out")
	fi
	tag=$(image_tag)
	docker image inspect "$tag" >/dev/null 2>&1 ||
		{ echo "container.sh: no image $tag; run tools/dev/container.sh build" >&2; exit 1; }
	container=dxx-rebirth-ref-$$-$RANDOM
	trap stop_container EXIT
	if [[ $clean -eq 1 ]]; then
		echo "container.sh: --clean checks commit $(git -C "$root" rev-parse --short HEAD); uncommitted changes are excluded"
		docker run --rm --name "$container" --network none --platform linux/amd64 \
			-v "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir):/src.git:ro" \
			-e CI_COMMIT="$(git -C "$root" rev-parse HEAD)" \
			"${mounts[@]+"${mounts[@]}"}" \
			"$tag" bash -c '
			set -e
			git clone -q --no-checkout /src.git /work && cd /work
			git -c advice.detachedHead=false checkout -q --detach "$CI_COMMIT"
			git fetch -q /src.git "+refs/remotes/upstream/master:refs/remotes/upstream/master" ||
				{ echo "container.sh: no upstream/master in the clone; fetch upstream" >&2; exit 1; }
			tools/dev/setup.sh >/dev/null
			exec "$@"' bash "$@" < /dev/null &
	else
		# No extended attributes: Linux tar warns on macOS ones.
		(cd "$root" && git ls-files -z -co --exclude-standard |
			COPYFILE_DISABLE=1 tar --no-xattrs --null -T - -cf -) |
			docker run --rm --name "$container" -i --network none --platform linux/amd64 \
			-v "$(git -C "$root" rev-parse --path-format=absolute --git-common-dir):/src.git:ro" \
			"${mounts[@]+"${mounts[@]}"}" \
			"$tag" bash -c '
			set -e
			mkdir /work && tar -x -C /work && cd /work
			git init -q -b main && git -c core.safecrlf=false add -A
			git -c user.name=ci -c user.email=ci@example.invalid commit -q -m worktree
			git fetch -q /src.git "+refs/remotes/upstream/master:refs/remotes/upstream/master" \
				"+refs/heads/*:refs/remotes/origin/*" ||
				{ echo "container.sh: no upstream/master in the copy; fetch upstream" >&2; exit 1; }
			tools/dev/setup.sh >/dev/null
			exec "$@"' bash "$@" &
	fi
	local rc=0
	client=$!
	wait "$client" || rc=$?
	client=
	return "$rc"
}

case "${1-}" in
build)
	"$dev_dir/deps.sh" --platform linux-x86_64 fetch
	docker build --platform linux/amd64 \
		--build-context deps-cache="$dev_deps_cache" \
		--build-arg BASE="$(image_ref ubuntu)" --build-arg UV="$(image_ref uv)" \
		--build-arg SNAPSHOT="$(image_ref ubuntu-snapshot)" \
		-t "$(image_tag)" -f "$dev_dir/container/Dockerfile" "$dev_dir"
	# Only the image for the current inputs is ever used.
	remove_old_images
	;;
tag) image_tag ;;
prune)
	remove_old_images
	# docker builder prune filters by age, id or type, never by project:
	# it would drop other projects' cache too.  Left to the owner.
	echo "container.sh: removed old dxx-rebirth-ref images; the build cache is shared" \
		"with other projects and left alone (docker buildx du shows it)"
	;;
save)
	tag=$(image_tag)
	file=$images_dir/${tag/:/-}.tar.zst
	mkdir -p "$images_dir"
	set -o pipefail
	docker save "$tag" | zstd -q -T0 -o "$file.part" ||
		{ rm -f "$file.part"; echo "container.sh: cannot export $tag" >&2; exit 1; }
	find "$images_dir" -name 'dxx-rebirth-ref-*' ! -name "$(basename "$file").part" -delete
	mv "$file.part" "$file"
	echo "container.sh: saved $tag to $file"
	;;
load)
	tag=$(image_tag)
	file=$images_dir/${tag/:/-}.tar.zst
	[[ -f $file ]] || { echo "container.sh: no export $file; run container.sh save" >&2; exit 1; }
	zstd -dcq "$file" | docker load
	;;
run)
	shift
	opts=()
	[[ ${1-} == --clean ]] && { opts+=(--clean); shift; }
	[[ ${1-} == --data ]] && { opts+=(--data); shift; }
	[[ $# -gt 0 ]] || usage
	run_offline "${opts[@]+"${opts[@]}"}" "$@"
	;;
check)
	shift
	opts=() fast=()
	while [[ $# -gt 0 ]]; do
		case $1 in
		--clean) opts=(--clean) ;;
		--fast) fast=(--fast) ;;
		*) usage ;;
		esac
		shift
	done
	run_offline "${opts[@]+"${opts[@]}"}" tools/dev/check.sh "${fast[@]+"${fast[@]}"}"
	;;
*) usage ;;
esac
