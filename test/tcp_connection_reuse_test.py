"""Stress TCP fd reuse after clients close with an incomplete frame.

The server keeps framing state per accepted fd.  Linux commonly reuses the
same small fd for the next connection, so stale partial bytes can corrupt an
otherwise valid login unless close/error cleanup is correct.
"""

from __future__ import annotations

import os
import socket

from weemeet_proto import login_user, new_connection, pack_login_rq


def required_env(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        raise RuntimeError(f"missing environment variable: {name}")
    return value


def main() -> int:
    accounts = (
        (required_env("WEMEET_TEST_ACCOUNT_HOST"),
         required_env("WEMEET_TEST_PASSWORD_HOST")),
        (required_env("WEMEET_TEST_ACCOUNT_GUEST"),
         required_env("WEMEET_TEST_PASSWORD_GUEST")),
    )
    cycles = int(os.environ.get("WEMEET_TCP_REUSE_CYCLES", "32"))
    if not 1 <= cycles <= 500:
        raise RuntimeError("WEMEET_TCP_REUSE_CYCLES must be in [1, 500]")

    partial_frame = pack_login_rq(*accounts[0])[:7]
    for index in range(cycles):
        partial_socket: socket.socket | None = None
        try:
            partial_socket = new_connection()
            partial_socket.sendall(partial_frame)
        finally:
            if partial_socket is not None:
                partial_socket.close()

        with new_connection() as login_socket:
            login_user(login_socket, *accounts[index % len(accounts)], timeout=3.0)

    print(f"TCP_CONNECTION_REUSE=PASS cycles={cycles}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
