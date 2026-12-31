#!/bin/sh
# Build the scanner image and run selftest.sh in it offline:
#   check_image.sh <context> <out> [docker build args...]
# <context> must be a full clone (.git a directory; submodules are fetched by
# the Dockerfile). Fails on a build error, a FAILED or WARN line in
# BUILD_STATUS, or a failed selftest. Logs and timings are copied to <out>
# when the script ends; <out> must not exist yet, so it may be inside
# <context> without ending up in the image.
# POSIX sh: IDF CI runs this in espressif/docker-builder, which may lack bash.
set -eu

[ $# -ge 2 ] || { echo "usage: $0 <context> <out> [docker build args...]" >&2; exit 2; }
ctx=$1 out=$2
shift 2
[ ! -e "$out" ] || { echo "check_image: $out exists; remove it first" >&2; exit 2; }
id=${CI_JOB_ID:-$$}
tag=oss-scanner-check:$id
name=oss-scanner-check-$id
tmp=$(mktemp -d)
# Logs first: they matter most when the docker daemon is the problem. Each
# image is many GB, so remove it even when a step fails.
trap 'mask_logs; mkdir -p "$out" && cp -R "$tmp/." "$out/"; rm -rf "$tmp";
      docker rm -f "$name" >/dev/null 2>&1 || :; docker rmi -f "$tag" >/dev/null 2>&1 || :' EXIT

# mask_logs: IDF CI's clone URL carries a job token, and git prints the
# submodule URLs it resolves from it; the build argument also reaches the
# environment of every later build step. GitLab masks the job log, not the
# artifacts, so mask credentials in URLs in every kept file.
mask_logs() {
    find "$tmp" -type f | while IFS= read -r f; do
        sed -e 's#://[^/@[:space:]]*@#://***@#g' "$f" > "$f.masked" && mv "$f.masked" "$f"
    done
}

# limited <seconds> <cmd...>: stop a hung step, so the EXIT trap still runs and
# keeps the logs; a job killed at its own timeout runs no trap.
limited() {
    secs=$1
    shift
    if command -v timeout >/dev/null; then
        timeout "$secs" "$@"
    else
        "$@"
    fi
}

# run_logged <log> <cmd...>: stream the command's output and keep it in <log>.
# Returns the command's status, which a plain pipe into tee would lose.
run_logged() {
    log=$1
    shift
    { rc=0; "$@" || rc=$?; echo "$rc" > "$log.rc"; } 2>&1 | tee "$log"
    rc=1
    read -r rc < "$log.rc" && rm -f "$log.rc"
    return "$rc"
}

# timed <label> <start>: record how long a step took since <start>.
timed() {
    s=$(( $(date +%s) - $2 ))
    echo "check_image: $1 took $((s / 60)) min $((s % 60)) s" | tee -a "$tmp/timings.txt"
}

# Step limits: build 40 min, selftest 15 min, inside the job's 1 hour (the
# first CI run took 7.5 and 4 min). --pull: test the base image the scanner
# would pull, not a cached one.
start=$(date +%s)
status=0
run_logged "$tmp/build.log" limited 2400 docker build --pull -f "$ctx/.oss-scanner/Dockerfile" -t "$tag" "$@" "$ctx" \
    || status=$?
timed "image build" "$start"
[ "$status" -eq 0 ] || exit "$status"

# The selftest container also gathers the build logs, so docker cp needs no
# glob. The image's entrypoint sources export.sh first.
start=$(date +%s)
run_logged "$tmp/selftest.log" limited 900 docker run --name "$name" --network=none \
    -e OSS_SELFTEST_LOGS=/tmp/oss-logs/selftest "$tag" sh -c \
    '.oss-scanner/selftest.sh; rc=$?; mkdir -p /tmp/oss-logs/builds;
     cp /opt/oss-scanner/builds/BUILD_STATUS /opt/oss-scanner/builds/*.log /tmp/oss-logs/builds/;
     exit $rc' || status=1
timed "selftest" "$start"

docker cp "$name:/tmp/oss-logs/." "$tmp/" || status=1
# OTA images served by the selftest are large and rebuilt every run.
find "$tmp" -name '*.bin' -exec rm -f {} +
if [ ! -f "$tmp/builds/BUILD_STATUS" ] || grep -E '^(FAILED|WARN)' "$tmp/builds/BUILD_STATUS"; then
    status=1
fi
exit "$status"
