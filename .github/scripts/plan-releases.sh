#!/usr/bin/env bash
# Lists the versions to build as a JSON matrix for release.yml.
# A version is APP_VERSION in the Makefile; its build is the last commit that has it.
# Usage: plan-releases.sh <current|all>   (needs full history and GH_TOKEN for gh)
#   current: only the Makefile's version at HEAD
#   all:     every version in history
# Versions that already have a GitHub release are skipped (unless REBUILD=true).
set -euo pipefail
mode="${1:-current}"

version_at() { git show "$1:Makefile" 2>/dev/null | sed -n 's/^APP_VERSION[[:space:]]*:=[[:space:]]*//p' | tr -d '[:space:]'; }

declare -A last
order=()
for c in $(git rev-list --reverse HEAD); do
  v="$(version_at "$c")"
  [ -z "$v" ] && continue
  if [ -z "${last[$v]+x}" ]; then
    order+=("$v")
  fi
  last[$v]="$c"
done

head_ver="$(version_at HEAD)"
if [ "$mode" = all ]; then wanted=("${order[@]}"); else wanted=("$head_ver"); fi

items=()
for v in "${wanted[@]}"; do
  if [ "${REBUILD:-false}" != true ] && gh release view "v$v" >/dev/null 2>&1; then
    echo "v$v: release exists, skipped" >&2; continue
  fi
  # the previous version's last commit, for the release notes' range
  p=""; for o in "${order[@]}"; do [ "$o" = "$v" ] && break; p="${last[$o]}"; done
  echo "v$v: build ${last[$v]}" >&2
  items+=("$(jq -nc --arg v "$v" --arg s "${last[$v]}" --arg p "$p" --argjson l "$([ "$v" = "$head_ver" ] && echo true || echo false)" \
    '{version:$v, sha:$s, prev:$p, latest:$l}')")
done

if [ ${#items[@]} -eq 0 ]; then echo 'matrix=[]'; else echo "matrix=[$(IFS=,; echo "${items[*]}")]"; fi
