# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
"""HTTPS file server playing ota_client's update server.

The device fetches https://10.0.2.1:8070/hello_world.bin, which esp-emu
routes to 127.0.0.1:8070 on the host. The device trusts the CA in
/opt/oss-scanner/ota_tls/ca.pem and ESP-IDF's common CA bundle; ca.key there
can sign other certificates.
"""

import argparse
import functools
import http.server
import ssl

TLS_DIR = '/opt/oss-scanner/ota_tls'


class TimeoutHandler(http.server.SimpleHTTPRequestHandler):
    # Drop a client stalled in the handshake or the request; each one would
    # otherwise hold a thread for the server's lifetime.
    timeout = 30


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument('directory', help='directory to serve; put the image in it as hello_world.bin')
    parser.add_argument('--port', type=int, default=8070)
    parser.add_argument('--cert', default=f'{TLS_DIR}/server.pem')
    parser.add_argument('--key', default=f'{TLS_DIR}/server.key')
    args = parser.parse_args()

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(args.cert, args.key)
    handler = functools.partial(TimeoutHandler, directory=args.directory)
    with http.server.ThreadingHTTPServer(('127.0.0.1', args.port), handler) as server:
        # Handshake in the handler thread: a device stalled mid-handshake must
        # not block accept() for the next connection.
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        server.serve_forever()


if __name__ == '__main__':
    main()
