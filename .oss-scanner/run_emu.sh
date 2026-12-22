#!/usr/bin/env bash
# Run a built app in esp-emu: run_emu.sh <id> <chip> [esp-emu flags...]
# Port forwards bind 127.0.0.1; esp-emu's mDNS relay and hostapd pick their
# own addresses. Pass --net only for apps that get none below.
set -euo pipefail
: "${OSS_OUT:=/opt/oss-scanner/builds}"

usage() { echo "usage: $0 <id> <chip> [esp-emu flags...]" >&2; exit 2; }

# The subnet is explicit: esp-emu's default, 192.168.4.0/24, is deprecated and
# will become 10.0.2.0/24, and ota_client's URL and the harness certificates
# name the gateway, 10.0.2.1. The firmware gets 10.0.2.2.
NET="user,net=10.0.2.0/24"

# Peers the caller starts first:
#   wifi_eap   -> hostapd /src/.oss-scanner/rogue_radius/hostapd.conf
#   ble_periph -> a Bumble controller on 127.0.0.1:9544 (see threat_model.md)
#   ota_client -> ota_server.py (HTTPS) on 127.0.0.1:8070 (seen by the device as 10.0.2.1)
app_flags() {
    case "$1" in
        http_server)
            echo "--net $NET,hostfwd=tcp:127.0.0.1:18080-:80" ;;
        ws_server)
            echo "--net $NET,hostfwd=tcp:127.0.0.1:18081-:80" ;;
        https_server)
            echo "--net $NET,hostfwd=tcp:127.0.0.1:18443-:443" ;;
        wifi_eap)
            # The example defaults to WPA3-Enterprise with PMF required.
            echo "--net $NET --wifi-ssid ESP_ENTERPRISE_AP --wifi-auth wpa3-enterprise" \
                 "--wifi-radius 127.0.0.1:1812,testing123" ;;
        ble_periph)
            echo "--ble-hci tcp:127.0.0.1:9544" ;;
        *)
            echo "--net $NET" ;;
    esac
}

main() {
    [[ $# -ge 2 ]] || usage
    local id="$1" chip="$2"
    shift 2
    [[ "$id" =~ ^[a-z0-9_]+$ && "$chip" =~ ^esp32[a-z0-9]+$ ]] || usage

    local dir="$OSS_OUT/$id-$chip" elf
    [[ -f "$dir/merged_flash.bin" ]] || { echo "not built: $dir" >&2; exit 1; }
    elf="$(find "$dir/build" -maxdepth 1 -name '*.elf' | head -n 1)"
    [[ -n "$elf" ]] || { echo "no ELF in $dir/build" >&2; exit 1; }

    # Split on purpose: the flags contain no spaces.
    # shellcheck disable=SC2046
    exec esp-emu --chip "$chip" --firmware "$dir/merged_flash.bin" --elf "$elf" \
        $(app_flags "$id") "$@"
}

main "$@"
