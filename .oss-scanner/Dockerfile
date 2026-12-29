# OSS Scanner image. The scan runs offline: everything it needs is fetched here.
FROM espressif/idf:latest

# Parallel app builds; lower with --build-arg on a small machine.
ARG OSS_JOBS=4
# The chips to build and run. Nothing else in the harness lists them.
ENV OSS_TARGETS="esp32s3 esp32c5" \
    OSS_OUT=/opt/oss-scanner/builds \
    OSS_JOBS=${OSS_JOBS}

# hostapd: rogue RADIUS server for wifi_eap.
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates curl hostapd \
    && rm -rf /var/lib/apt/lists/*

# Test CA and server certificate for ota_client's HTTPS update server
# (ota_server.py). ca.key is kept so other certificates can be minted.
# build_apps.sh copies overlay/<id>/ over an app's copy, so ota_client
# embeds this CA in place of the example's own.
RUN set -eu; d=/opt/oss-scanner/ota_tls; o=/opt/oss-scanner/overlay/ota_client/server_certs; \
    mkdir -p "$d" "$o"; \
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
      -subj "/CN=OSS Scanner test CA" -keyout "$d/ca.key" -out "$d/ca.pem" \
      -addext basicConstraints=critical,CA:TRUE -addext keyUsage=critical,keyCertSign,cRLSign; \
    openssl req -new -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
      -subj "/CN=10.0.2.1" -keyout "$d/server.key" -out "$d/server.csr"; \
    printf 'subjectAltName=IP:10.0.2.1\nbasicConstraints=CA:FALSE\nextendedKeyUsage=serverAuth\n' \
      > "$d/server.ext"; \
    openssl x509 -req -in "$d/server.csr" -CA "$d/ca.pem" -CAkey "$d/ca.key" -CAcreateserial \
      -days 3650 -extfile "$d/server.ext" -out "$d/server.pem"; \
    rm "$d/server.csr" "$d/server.ext"; \
    cp "$d/ca.pem" "$o/ca_cert.pem"

# Bumble: virtual BLE controller and remote central. It gets its own venv,
# apart from the ESP-IDF environment installed below, so the pins in
# bumble-requirements.txt and ESP-IDF's constraints never affect each other.
# Installed before the tree is copied, so a source change does not
# reinstall it.
# --only-binary: a missing wheel must fail, not build an sdist whose build
# dependencies are not hash-checked.
COPY .oss-scanner/bumble-requirements.txt /tmp/
RUN python3 -m venv /opt/bumble \
    && /opt/bumble/bin/pip install --no-cache-dir --require-hashes --only-binary :all: \
         -r /tmp/bumble-requirements.txt \
    && rm /tmp/bumble-requirements.txt

# Scanner contract: the checkout lives at /src.
COPY . /src
WORKDIR /src

# The scanner clones without submodules, and .gitmodules URLs are relative
# to origin. IDF CI passes its own clone URL so submodules come from its
# mirror.
ARG IDF_ORIGIN_URL=https://github.com/espressif/esp-idf.git
RUN set -eu; \
    test -d .git || { echo "build context needs a full clone: .git is missing, or is a worktree's or submodule's .git file" >&2; exit 1; }; \
    url="${IDF_ORIGIN_URL:?IDF_ORIGIN_URL is empty}"; \
    if git remote get-url origin >/dev/null 2>&1; then git remote set-url origin "$url"; \
    else git remote add origin "$url"; fi; \
    git submodule sync --recursive; \
    git submodule update --init --recursive --depth 1 --jobs 8

# idf.py compares realpaths, so IDF_PATH can be a link to /src.
RUN rm -rf "$IDF_PATH" && ln -s /src "$IDF_PATH"

# Match tools and Python env to /src, esp-emu included (version and checksum
# from /src's tools.json). The image sets IDF_PYTHON_CHECK_CONSTRAINTS=no,
# which would skip the env sync. CMake is on_request on Linux, so "required"
# leaves it out: install it as the official image does, or a CMake bump in
# /src finds only the base image's older copy, which export.sh does not use.
RUN export IDF_PYTHON_CHECK_CONSTRAINTS=yes \
    && python3 "$IDF_PATH/tools/idf_tools.py" --non-interactive install required \
      --targets="$(echo "$OSS_TARGETS" | tr ' ' ',')" \
    && python3 "$IDF_PATH/tools/idf_tools.py" --non-interactive install cmake esp-emu \
    && python3 "$IDF_PATH/tools/idf_tools.py" --non-interactive install-python-env

# run_emu.sh and the smoke run below do not source export.sh.
RUN emu="$(IDF_PATH_FORCE=1 . "$IDF_PATH/export.sh" >/dev/null && command -v esp-emu)" \
    && [ -n "$emu" ] && ln -sf "$emu" /usr/local/bin/esp-emu && esp-emu --version

# Test key for ota_client's signed updates (sdkconfig/ota_client.conf).
# IDF_PATH_FORCE: under dash, export.sh cannot find itself and would rely on
# WORKDIR being /src.
RUN mkdir -p /opt/oss-scanner && IDF_PATH_FORCE=1 . "$IDF_PATH/export.sh" >/dev/null \
    && python -m espsecure generate-signing-key --version 2 --scheme rsa3072 \
         /opt/oss-scanner/app_signing.pem

RUN .oss-scanner/build_apps.sh

# Harness checks below warn into BUILD_STATUS, which the scanner reads; the
# docker log is not read when the build passes.

# hostapd needs driver=none and its RADIUS server: a usable config keeps it
# running until the timeout (exit 124), an unusable one exits at once.
RUN log="$OSS_OUT/hostapd.log"; \
    timeout 5 hostapd .oss-scanner/rogue_radius/hostapd.conf > "$log" 2>&1; \
    [ $? -eq 124 ] || echo "WARN    hostapd cannot run the rogue RADIUS server, log: $log" \
      | tee -a "$OSS_OUT/BUILD_STATUS"

# Warn only, so an emulator regression does not block the scan.
RUN for chip in $OSS_TARGETS; do \
      log="$OSS_OUT/smoke-wifi_sta-$chip.log"; \
      timeout 120 .oss-scanner/run_emu.sh wifi_sta "$chip" --exit-on "got ip" --timeout 90s \
        > "$log" 2>&1; \
      grep -q "got ip" "$log" \
        || echo "WARN    wifi_sta-$chip got no IP in esp-emu, log: $log" \
          | tee -a "$OSS_OUT/BUILD_STATUS"; \
    done
