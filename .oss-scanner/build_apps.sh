#!/usr/bin/env bash
# Build every app in apps.txt for every chip in OSS_TARGETS into
# $OSS_OUT/<id>-<chip>/. Fails if any required build failed.

# export.sh breaks under `set -u`; --job children inherit its environment.
set -eo pipefail
: "${IDF_PATH:?set IDF_PATH}"
if [[ "${1-}" != --job ]]; then
    # shellcheck source=/dev/null
    . "$IDF_PATH/export.sh" >/dev/null
fi
set -uf  # -f: target and manifest words are never globbed

: "${OSS_TARGETS:?set OSS_TARGETS, e.g. \"esp32s3 esp32c6\"}"
: "${OSS_OUT:?set OSS_OUT}"
: "${OSS_JOBS:=4}"
HERE="$(cd "$(dirname "$0")" && pwd)"
MANIFEST="$HERE/apps.txt"
STATUS="$OSS_OUT/BUILD_STATUS"
# Files generated with the image (ota_client's CA) that replace an app's own.
OVERLAY=/opt/oss-scanner/overlay

die() { echo "build_apps: $*" >&2; exit 1; }

# Manifest words become paths and arguments: keep them inside IDF_PATH.
check_entry() {
    local id="$1" path="$2" need="$3"
    [[ "$id" =~ ^[a-z0-9_]+$ ]] || die "bad id: $id"
    [[ "$path" =~ ^[A-Za-z0-9_][A-Za-z0-9_./-]*$ && "$path" != *..* ]] || die "bad path: $path"
    [[ "$need" == required || "$need" == optional ]] || die "bad flag for $id: $need"
    [[ -f "$IDF_PATH/$path/CMakeLists.txt" ]] || die "not an app: $path"
}

check_chip() { [[ "$1" =~ ^esp32[a-z0-9]+$ ]] || die "bad target: $1"; }

check_settings() {
    local chip
    [[ "$OSS_JOBS" =~ ^[1-9][0-9]?$ ]] || die "bad OSS_JOBS: $OSS_JOBS"
    for chip in $OSS_TARGETS; do
        check_chip "$chip"
    done
}

# idf.py's ninja and the bootloader's `cmake --build` each default to every
# CPU; split the CPUs between the OSS_JOBS parallel builds instead (a build
# briefly runs up to twice its share while its bootloader compiles).
set_build_jobs() {
    local n=$(( $(nproc) / OSS_JOBS ))
    : "${IDF_PY_BUILD_JOBS:=$(( n > 0 ? n : 1 ))}"
    [[ "$IDF_PY_BUILD_JOBS" =~ ^[1-9][0-9]{0,3}$ ]] || die "bad IDF_PY_BUILD_JOBS: $IDF_PY_BUILD_JOBS"
    export IDF_PY_BUILD_JOBS CMAKE_BUILD_PARALLEL_LEVEL="$IDF_PY_BUILD_JOBS"
}

# Later files win: an app's sdkconfig.defaults cannot undo the hardening
# overlay, sdkconfig/<id>.conf can. IDF also applies <file>.<target>.
defaults_for() {
    local app="$1" id="$2" list="$HERE/sdkconfig.base"
    [[ -f "$app/sdkconfig.defaults" ]] && list+=";$app/sdkconfig.defaults"
    list+=";$HERE/sdkconfig.scanner"
    [[ -f "$HERE/sdkconfig/$id.conf" ]] && list+=";$HERE/sdkconfig/$id.conf"
    printf '%s' "$list"
}

# A private app copy keeps each chip's dependencies.lock and
# managed_components/ apart, so offline rebuilds never re-solve them.
build_one() {
    local id="$1" chip="$3" dir="$OSS_OUT/$1-$3"
    local app="$dir/app"
    # Parallel downloads into the component manager's shared cache race
    # (FileExistsError), so each build gets its own, dropped once built:
    # offline rebuilds use the app copy's managed_components.
    export IDF_COMPONENT_CACHE_PATH="$dir/component_cache"
    rm -rf "$dir" && mkdir -p "$dir" \
    && cp -a "$IDF_PATH/$2" "$app" \
    && rm -rf "$app/build" "$app/managed_components" "$app/sdkconfig" \
    && { [[ ! -d "$OVERLAY/$id" ]] || cp -a "$OVERLAY/$id/." "$app/"; } \
    && idf.py -C "$app" -B "$dir/build" -D IDF_TARGET="$chip" \
        -D SDKCONFIG="$dir/sdkconfig" \
        -D SDKCONFIG_DEFAULTS="$(defaults_for "$app" "$id")" build \
    && idf.py -C "$app" -B "$dir/build" -D SDKCONFIG="$dir/sdkconfig" \
        merge-bin -o "$dir/merged_flash.bin" \
    && rm -rf "$IDF_COMPONENT_CACHE_PATH"
}

# Each >> append is one short write, so parallel jobs do not interleave.
# Fails only for a required build; main's xargs relies on that.
job() {
    [[ $# -eq 4 ]] || die "job needs 4 arguments, got $#"
    check_entry "$1" "$2" "$4"  # a job may be started by hand; validate again
    check_chip "$3"
    local id="$1" path="$2" chip="$3" need="$4" log="$OSS_OUT/$1-$3.log"
    if build_one "$id" "$path" "$chip" > "$log" 2>&1; then
        echo "ok      $id-$chip" >> "$STATUS"
        return 0
    fi
    echo "FAILED  $id-$chip ($need), log: $log" >> "$STATUS"
    tail -n 40 "$log" >&2
    [[ "$need" == optional ]]
}

# Ids name output directories, so they must be unique.
list_jobs() {
    local id path need chip
    local -A seen=()
    while read -r id path need; do
        [[ -z "$id" || "$id" == \#* ]] && continue
        check_entry "$id" "$path" "$need"
        [[ -z "${seen[$id]-}" ]] || die "duplicate id: $id"
        seen[$id]=1
        for chip in $OSS_TARGETS; do
            echo "$id $path $chip $need"
        done
    done < "$MANIFEST"
}

main() {
    if [[ "${1-}" == --job ]]; then
        shift
        job "$@"
        return
    fi
    check_settings
    set_build_jobs
    mkdir -p "$OSS_OUT"
    : > "$STATUS"
    local jobs failed=0
    jobs="$(list_jobs)"  # validates the whole manifest before any build starts
    xargs -r -P "$OSS_JOBS" -L 1 "$0" --job <<< "$jobs" || failed=1
    sort "$STATUS"
    return "$failed"
}

main "$@"
