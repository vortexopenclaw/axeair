#!/usr/bin/env bash
# Replays this fork's patch set onto a new upstream ESP-Miner tag.
#
#   tools/sync_upstream.sh <new-upstream-tag> [<branch>]
#
# The patch set is every commit in <current base>..HEAD, where the current
# base is the tag in UPSTREAM_VERSION. The script creates <branch> (default
# sync/<tag>) from the new tag, cherry-picks the patch set onto it, resolves
# conflicts in files this fork owns outright (.github/bitair/ours.txt) by
# taking the fork's version, and commits UPSTREAM_VERSION = <tag>.
#
# Exit status: 0 done, 3 conflicts left (the branch is left mid-cherry-pick
# so you can inspect it; the conflicted files are listed in sync-conflicts.txt),
# 2 usage error. Runs locally the same way it runs in CI.
set -euo pipefail

NEW="${1:-}"
[ -n "$NEW" ] || { echo "usage: $0 <new-upstream-tag> [branch]" >&2; exit 2; }
BRANCH="${2:-sync/$NEW}"
ROOT=$(git rev-parse --show-toplevel)
cd "$ROOT"

OLD=$(tr -d ' \n' < UPSTREAM_VERSION)
git rev-parse -q --verify "refs/tags/$OLD^{commit}" >/dev/null || { echo "base tag $OLD missing" >&2; exit 2; }
git rev-parse -q --verify "refs/tags/$NEW^{commit}" >/dev/null || { echo "new tag $NEW missing (fetch upstream tags)" >&2; exit 2; }

COMMITS=()
while IFS= read -r c; do COMMITS+=("$c"); done < <(git rev-list --reverse --no-merges "$OLD..HEAD")
echo "patch set: ${#COMMITS[@]} commit(s) on top of $OLD -> $NEW"

OURS=()
if [ -f .github/bitair/ours.txt ]; then
    while IFS= read -r line; do
        [ -n "$line" ] && [ "${line:0:1}" != "#" ] && OURS+=("$line")
    done < .github/bitair/ours.txt
fi

owned() {
    local f="$1" pat
    for pat in ${OURS[@]+"${OURS[@]}"}; do
        # shellcheck disable=SC2053
        [[ "$f" == $pat ]] && return 0
    done
    return 1
}

git checkout -q -B "$BRANCH" "refs/tags/$NEW"
rm -f sync-conflicts.txt

for c in "${COMMITS[@]}"; do
    if git cherry-pick --allow-empty -x "$c" >/dev/null 2>&1; then
        continue
    fi
    left=()
    while IFS= read -r f; do
        [ -n "$f" ] || continue
        if owned "$f"; then
            # In a cherry-pick, "theirs" is the fork's commit.
            if git cat-file -e "$c:$f" 2>/dev/null; then
                git checkout --theirs -- "$f" && git add -- "$f"
            else
                git rm -q --cached -- "$f" 2>/dev/null || true
                rm -f -- "$f"
            fi
        else
            left+=("$f")
        fi
    done < <(git diff --name-only --diff-filter=U)
    if [ ${#left[@]:-0} -gt 0 ] 2>/dev/null && [ -n "${left[*]:-}" ]; then
        printf '%s\n' "${left[@]}" > sync-conflicts.txt
        echo "conflicts in commit $(git log -1 --format='%h %s' "$c"):" >&2
        printf '  %s\n' "${left[@]}" >&2
        exit 3
    fi
    GIT_EDITOR=true git cherry-pick --continue >/dev/null
done

# Upstream workflows must not run in the fork: drop any that came back.
for f in .github/workflows/*.yml; do
    [ -e "$f" ] || continue
    case "$(basename "$f")" in
        build.yml|upstream-sync.yml) ;;
        *) git rm -q -- "$f" ;;
    esac
done

echo "$NEW" > UPSTREAM_VERSION
git add UPSTREAM_VERSION
git commit -q -m "Sync to upstream ESP-Miner $NEW" || true
echo "done: $BRANCH = $NEW + patch set"
