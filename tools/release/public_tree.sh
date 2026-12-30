#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Makes the public source tree out of what is committed: a git repo of its own with a single commit and the tag
# v<version>. Nothing is uploaded here. Project maintainer: EreCore (Dean Schroeder)
#   public_tree.sh <target folder>        makes source/ and sources/NX2Phone-<version>-source.tar.gz there
set -euo pipefail
Q=$(cd "$(dirname "$0")/../.." && pwd); z=$(realpath -m "$1"); v=$(cat "$Q/VERSION")
[ -z "$(git -C "$Q" status --porcelain)" ] || { echo "There are changes that are not committed." >&2; exit 1; }
rm -rf "$z/source"; mkdir -p "$z/source" "$z/sources"
git -C "$Q" archive HEAD | tar x -C "$z/source"
cd "$z/source"
sed "s/@VERSION@/$v/g" tools/release/public/THIRD_PARTY_NOTICES.md > THIRD_PARTY_NOTICES.md
sed "s/@VERSION@/$v/g" tools/release/public/CHANGES.md > CHANGES.md
# nothing private: no user name of a computer, no address, no key
private=$(mktemp); trap 'rm -f "$private"' EXIT
{ printf '%s\n' "$HOME" "$(id -un)@"; cat ~/.config/nx2phone/private.txt 2>/dev/null || true; } | grep . > "$private"
if grep -rnIFf "$private" . || grep -rnIE "BEGIN ([A-Z]+ )?PRIVATE KEY-----[[:space:]]*[A-Za-z0-9+/]{40}|(aas_et/|ya29\.)[A-Za-z0-9_-]{60}" . ; then
  echo "This must not go out." >&2; exit 1; fi
export GIT_AUTHOR_NAME="EreCore" GIT_AUTHOR_EMAIL="EreCore@users.noreply.github.com" GIT_COMMITTER_NAME="EreCore" GIT_COMMITTER_EMAIL="EreCore@users.noreply.github.com"
git init -q -b main; git add -A -f
git -c commit.gpgsign=false commit -q -m "NX2Phone $v"
git -c tag.gpgsign=false tag -a "v$v" -m "NX2Phone $v"
git archive --prefix="NX2Phone-$v/" --format=tar "v$v" | gzip -n9 > "$z/sources/NX2Phone-$v-source.tar.gz"
echo "$(git ls-files | wc -l) files, $(git rev-parse --short HEAD), $(du -h "$z/sources/NX2Phone-$v-source.tar.gz" | cut -f1)"
