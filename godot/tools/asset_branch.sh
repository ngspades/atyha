#!/bin/sh
# SPDX-License-Identifier: MIT
# Updates the godot-asset branch: a branch of its own history holding only
#   addons/atyha/   (godot/addons/atyha/ of the given commit)
#   LICENSE, README.md
# at its root, which is what the Godot Asset Store / Asset Library download and
# install (their installer drops only the zip's top folder, so the addon must
# not sit under godot/). Built from committed content, with git plumbing: the
# working tree and the current branch are not touched.
#
#   godot/tools/asset_branch.sh [--from <commit>] [--version X.Y.Z] [--push]
#
# --from     the commit to take the addon from (default HEAD)
# --version  also tags the new commit godot-vX.Y.Z
# --push     pushes the branch (and the tag) to origin
set -eu

from=HEAD
version=""
push=0
while [ $# -gt 0 ]; do
    case "$1" in
        --from) from="$2"; shift 2 ;;
        --version) version="$2"; shift 2 ;;
        --push) push=1; shift ;;
        *) echo "usage: $0 [--from <commit>] [--version X.Y.Z] [--push]" >&2; exit 2 ;;
    esac
done

cd "$(git rev-parse --show-toplevel)"
branch=godot-asset
src=$(git rev-parse --verify "$from^{commit}")
addon=$(git rev-parse --verify "$src:godot/addons/atyha")
license=$(git rev-parse --verify "$src:LICENSE")
readme=$(git rev-parse --verify "$src:godot/addons/atyha/README.md")

addons=$(printf '040000 tree %s\tatyha\n' "$addon" | git mktree)
root=$(printf '040000 tree %s\taddons\n100644 blob %s\tLICENSE\n100644 blob %s\tREADME.md\n' \
    "$addons" "$license" "$readme" | git mktree)

# the branch's tip: local, else origin's, else none (the first commit)
parent=""
if git rev-parse --verify -q "refs/heads/$branch" >/dev/null; then
    parent=$(git rev-parse "refs/heads/$branch")
elif git rev-parse --verify -q "refs/remotes/origin/$branch" >/dev/null; then
    parent=$(git rev-parse "refs/remotes/origin/$branch")
fi

if [ -n "$parent" ] && [ "$(git rev-parse "$parent^{tree}")" = "$root" ]; then
    echo "$branch already holds the addon of $(git rev-parse --short "$src")"
    commit=$parent
else
    msg="atyha for Godot${version:+ $version}, from $(git rev-parse --short "$src")"
    if [ -n "$parent" ]; then
        commit=$(git commit-tree "$root" -p "$parent" -m "$msg")
    else
        commit=$(git commit-tree "$root" -m "$msg")
    fi
    git update-ref "refs/heads/$branch" "$commit"
    echo "$branch -> $(git rev-parse --short "$commit"): $msg"
fi

if [ -n "$version" ]; then
    git tag -f "godot-v$version" "$commit" >/dev/null
    echo "tag godot-v$version -> $(git rev-parse --short "$commit")"
fi

if [ "$push" = 1 ]; then
    git push origin "refs/heads/$branch:refs/heads/$branch"
    [ -n "$version" ] && git push origin "refs/tags/godot-v$version"
fi
