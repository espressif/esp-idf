#!/usr/bin/env bash
# Drive every app against its peer in the built image:
#   docker run --rm --network=none <image> .oss-scanner/selftest.sh
# t_* tests are called through run_test.
# shellcheck disable=SC2329
set -uf  # -f: nothing below relies on globbing
# docker exec and --entrypoint skip the image entrypoint that sources
# export.sh (python, espsecure); export.sh is not set -u safe.
if ! command -v idf.py >/dev/null; then
    set +u
    # shellcheck source=/dev/null
    . "$IDF_PATH/export.sh" >/dev/null
    set -u
fi
R=/src/.oss-scanner/run_emu.sh
M=/src/.oss-scanner/apps.txt
B=${OSS_OUT:-/opt/oss-scanner/builds}
L=${OSS_SELFTEST_LOGS:-/tmp/oss-selftest}
PY=/opt/bumble/bin/python
FAILED=0

# The image sets OSS_TARGETS; it is the one list of chips.
: "${OSS_TARGETS:?set OSS_TARGETS, as the image does}"
for v in "$B" "$L"; do
    [[ "$v" =~ ^/[A-Za-z0-9_./-]+$ && "$v" != *..* ]] || { echo "bad path: $v" >&2; exit 2; }
done
mkdir -p -- "$L"

# wait_for <log> <regex> <seconds>
wait_for() {
    local i
    for ((i = 0; i < $3 * 2; i++)); do
        grep -q -E "$2" "$1" 2>/dev/null && return 0
        sleep 0.5
    done
    return 1
}

start_dev() {
    local id=$1 chip=$2; shift 2
    "$R" "$id" "$chip" --timeout 200s "$@" > "$L/$id-$chip.log" 2>&1 &
    DEV=$!
}

stop_all() { kill "$@" 2>/dev/null; wait "$@" 2>/dev/null; }

report() {  # report <name> <ok:0|1> <detail>
    if [[ $2 == 0 ]]; then echo "PASS  $1  $3"; else echo "FAIL  $1  $3"; FAILED=1; fi
}

# A missing optional app is a SKIP; a missing required app is a FAIL.
run_test() {
    if [[ -f "$B/$2-$3/merged_flash.bin" ]]; then
        "$1" "$3"
    elif awk -v id="$2" '$1 == id && $3 == "optional" {f = 1} END {exit !f}' "$M"; then
        echo "SKIP  $2-$3  optional app not built"
    else
        report "$2-$3" 1 "not built"
    fi
}

t_wifi_sta() {
    start_dev wifi_sta "$1"
    wait_for "$L/wifi_sta-$1.log" 'got ip' 60; local ok=$?
    stop_all "$DEV"
    report "wifi_sta-$1" "$ok" "$(grep -o -m1 'got ip:[0-9.]*' "$L/wifi_sta-$1.log")"
}

t_http() {
    start_dev http_server "$1"
    wait_for "$L/http_server-$1.log" 'Registering URI handlers' 60
    local out; out=$(curl -s --max-time 10 http://127.0.0.1:18080/hello)
    stop_all "$DEV"
    [[ "$out" == "Hello World!" ]]; report "http_server-$1" $? "GET /hello -> '$out'"
}

t_ws() {
    start_dev ws_server "$1"
    wait_for "$L/ws_server-$1.log" 'Registering URI handlers' 60
    local out
    out=$("$PY" -c 'from websockets.sync.client import connect
with connect("ws://127.0.0.1:18081/ws", open_timeout=10) as c:
    c.send("scanner-ping"); print(c.recv(timeout=10))' 2>&1 | tail -1)
    stop_all "$DEV"
    [[ "$out" == "scanner-ping" ]]; report "ws_server-$1" $? "echo -> '$out'"
}

# Mutual TLS. The client-certificate request first proves the server is up;
# without a certificate the device must fail the handshake with
# MBEDTLS_ERR_SSL_NO_CLIENT_CERTIFICATE (-0x7480). curl's exit code depends on
# TLS 1.2/1.3 timing, so only a non-zero exit is required of it.
t_https() {
    local c=/src/examples/protocols/https_server/simple/main/certs log="$L/https_server-$1.log" out rc
    start_dev https_server "$1"
    wait_for "$log" 'IPv4 address' 90
    out=$(curl -sk --max-time 60 --cert "$c/client_cert.pem" --key "$c/client_key.pem" https://127.0.0.1:18443/)
    curl -sk --max-time 30 -o /dev/null https://127.0.0.1:18443/; rc=$?
    wait_for "$log" 'mbedtls_ssl_handshake returned -0x7480' 10; local refused=$?
    stop_all "$DEV"
    [[ "$out" == *"Hello Secure World!"* && $rc != 0 && $refused == 0 ]]
    report "https_server-$1" $? "client cert -> '$out', no cert -> curl exit $rc, device refused: $((!refused))"
}

# ota_run <chip> <image> <name> [cert key]: serve <image> over HTTPS to one
# ota_client boot, logging to $L/<name>-<chip>.log.
ota_run() {
    local dir="$L/$3-$1" srv_args=()
    [[ $# -ge 5 ]] && srv_args=(--cert "$4" --key "$5")
    mkdir -p -- "$dir" && cp -- "$2" "$dir/hello_world.bin" || return 1
    # Truncate first: the background redirect may open the log after
    # wait_for's first grep, and a stale log would end the run early.
    : > "$L/$3-$1.log"
    python3 /src/.oss-scanner/ota_server.py "$dir" "${srv_args[@]}" > "$L/$3-srv-$1.log" 2>&1 &
    local srv=$!
    "$R" ota_client "$1" --timeout 200s > "$L/$3-$1.log" 2>&1 &
    local dev=$!
    wait_for "$L/$3-$1.log" 'upgrade successful|upgrade failed|Begin failed|Guru' 190
    local served=0
    kill -0 "$srv" 2>/dev/null || served=1  # server died: bad cert or port in use
    stop_all "$dev" "$srv"
    return "$served"  # not stop_all's: that is the killed device's status
}

# ota_case <chip> <image> <name> <installed|rejected|tls_refused> [cert key]:
# one boot, one report. A rejection must be a bad signature on an intact
# image ("image valid, signature bad"); a TLS refusal must be the device
# failing to verify the server (esp-tls, or the certificate bundle the
# example uses by default) and never downloading.
ota_case() {
    local log="$L/$3-$1.log" ok=1 seen
    if ! ota_run "$1" "$2" "$3" "${@:5}"; then
        report "$3-$1" 1 "could not serve $2, see $L/$3-srv-$1.log"
        return
    fi
    case $4 in
        installed) grep -q 'ESP_HTTPS_OTA upgrade successful' "$log" ;;
        rejected) grep -q 'Image validation failed' "$log" && grep -q 'image valid, signature bad' "$log" ;;
        tls_refused) grep -q -E 'Failed to verify (peer )?certificate' "$log" && grep -q 'OTA Begin failed' "$log" ;;
        *) false ;;  # an unknown mode must fail, not pass
    esac
    ok=$?
    seen=$(grep -a -o -E 'upgrade successful|Image validation failed|image valid, signature bad|image corrupted on flash|Failed to verify (peer )?certificate|OTA Begin failed|Guru[^\r]*' "$log" | sort -u | paste -sd ',' -)
    report "$3-$1" "$ok" "want $4, saw: ${seen:-nothing}"
}

# foreign_tls <prefix>: a CA the device does not trust, and a server
# certificate from it that is otherwise valid for 10.0.2.1.
foreign_tls() {
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 30 \
        -subj "/CN=foreign CA" -keyout "$1-ca.key" -out "$1-ca.pem" \
        -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign \
    && openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
        -subj "/CN=10.0.2.1" -keyout "$1.key" -out "$1.csr" \
    && openssl x509 -req -in "$1.csr" -CA "$1-ca.pem" -CAkey "$1-ca.key" -CAcreateserial -days 30 \
        -extfile <(printf 'subjectAltName=IP:10.0.2.1\nextendedKeyUsage=serverAuth\n') -out "$1.pem"
}

# ota_client's own build output (secure padding included): installed when
# signed with the harness key; rejected unsigned or signed with another key;
# never downloaded from a server whose certificate the device cannot verify.
# The foreign-key image must verify with its own key on the host, so the
# device can reject it only for the key that signed it.
t_ota() {
    local unsigned signed other="$L/ota-other-key-$1" foreign="$L/ota-foreign-tls-$1" setup="$L/ota-setup-$1.log"
    unsigned=$(find "$B/ota_client-$1/build" -maxdepth 1 -name '*-unsigned.bin' | head -n 1)
    if [[ -z $unsigned ]]; then
        report "ota_client-$1" 1 "no *-unsigned.bin in $B/ota_client-$1/build"
        return
    fi
    signed=${unsigned%-unsigned.bin}.bin
    rm -f -- "$other.pem"  # espsecure refuses to overwrite a key file
    if ! python -m espsecure generate-signing-key --version 2 --scheme rsa3072 "$other.pem" > "$setup" 2>&1 \
        || ! python -m espsecure sign-data --version 2 --keyfile "$other.pem" -o "$other.bin" "$unsigned" >> "$setup" 2>&1 \
        || ! python -m espsecure verify-signature --version 2 --keyfile "$other.pem" "$other.bin" >> "$setup" 2>&1 \
        || ! foreign_tls "$foreign" >> "$setup" 2>&1; then
        report "ota_client-$1" 1 "setup failed, see $setup"
        return
    fi
    ota_case "$1" "$signed" ota_signed installed
    ota_case "$1" "$unsigned" ota_unsigned rejected
    ota_case "$1" "$other.bin" ota_other_key rejected
    ota_case "$1" "$signed" ota_foreign_tls tls_refused "$foreign.pem" "$foreign.key"
}

t_eap() {
    hostapd /src/.oss-scanner/rogue_radius/hostapd.conf > "$L/hostapd-$1.log" 2>&1 &
    local hp=$!; sleep 1
    start_dev wifi_eap "$1"
    wait_for "$L/wifi_eap-$1.log" 'IP:[0-9]' 90; local ok=$?
    stop_all "$DEV" "$hp"
    report "wifi_eap-$1" "$ok" "$(grep -o -m1 'IP:[0-9.]*' "$L/wifi_eap-$1.log") (radius: $(grep -c -i 'eap' "$L/hostapd-$1.log") eap lines)"
}

# Release-mode flash encryption from blank eFuses: the first boot must make the
# key, and the example then checks plain and encrypted partitions (a raw read
# of the encrypted FAT must not show the plaintext) and encrypted NVS.
t_fe() {
    local log="$L/flash_enc-$1.log" want missing=""
    start_dev flash_enc "$1"
    wait_for "$log" 'NVS partition "custom_nvs" is encrypted|Guru Meditation' 120
    stop_all "$DEV"
    for want in 'Generating new flash encryption key' 'Flash encryption mode is RELEASE' \
                'Test string was found at offset' 'Data does not match test string' \
                'NVS partition "nvs" is encrypted' 'NVS partition "custom_nvs" is encrypted'; do
        grep -a -q -F "$want" "$log" || missing+=" '$want'"
    done
    [[ -z $missing ]]; report "flash_enc-$1" $? "${missing:+missing:}${missing:-release mode, FAT and NVS checks seen}"
}

t_ble() {
    "$PY" -m bumble.apps.controllers tcp-server:127.0.0.1:9544 tcp-server:127.0.0.1:9545 > "$L/bumble-$1.log" 2>&1 &
    local ctl=$!; sleep 2
    start_dev ble_periph "$1"
    wait_for "$L/ble_periph-$1.log" 'GAP procedure initiated: advertise' 60
    local out; out=$(timeout 20 "$PY" -m bumble.apps.scan tcp-client:127.0.0.1:9545 2>&1 | grep -m1 -o 'nimble-bleprph')
    stop_all "$DEV" "$ctl"
    [[ "$out" == nimble-bleprph ]]; report "ble_periph-$1" $? "scan saw '$out'"
}

t_ut() {
    start_dev supplicant_ut "$1" --inject-on "Press ENTER to see the list of tests" --inject '[wpa3_sae]\n'
    wait_for "$L/supplicant_ut-$1.log" '[0-9]+ Tests [0-9]+ Failures' 120
    stop_all "$DEV"
    local s; s=$(grep -o -m1 -E '[0-9]+ Tests [0-9]+ Failures [0-9]+ Ignored' "$L/supplicant_ut-$1.log")
    [[ "$s" =~ ^[1-9][0-9]*\ Tests\ 0\ Failures ]]; report "supplicant_ut-$1" $? "${s:-no summary}"
}

TESTS="t_wifi_sta:wifi_sta t_http:http_server t_ws:ws_server t_https:https_server
       t_ota:ota_client t_eap:wifi_eap t_ble:ble_periph t_fe:flash_enc t_ut:supplicant_ut"
for chip in $OSS_TARGETS; do
    [[ "$chip" =~ ^esp32[a-z0-9]+$ ]] || { echo "bad target: $chip" >&2; exit 2; }
    for t in $TESTS; do
        run_test "${t%%:*}" "${t#*:}" "$chip"
    done
done
exit "$FAILED"
