"""Register two isolated automation accounts using environment-only secrets."""

from __future__ import annotations

import os
import json
import socket
import time

from weemeet_proto import (
    REGISTER_SUCCESS, login_user, lookup_server_ip, new_connection, register_user,
)


def main() -> int:
    headless_raw = os.environ.get("WEMEET_HEADLESS_ACCOUNTS_JSON", "").strip()
    if headless_raw:
        headless = json.loads(headless_raw)
        if not isinstance(headless, list) or not headless:
            raise SystemExit("WEMEET_HEADLESS_ACCOUNTS_JSON must be a non-empty array")
        pairs = tuple(
            (f"headless_{index}", str(item.get("account", "")),
             str(item.get("password", "")))
            for index, item in enumerate(headless)
            if isinstance(item, dict)
        )
        if len(pairs) != len(headless):
            raise SystemExit("headless account entries must be objects")
    else:
        pairs = (
            ("host", os.environ.get("WEMEET_TEST_ACCOUNT_HOST", ""),
             os.environ.get("WEMEET_TEST_PASSWORD_HOST", "")),
            ("guest", os.environ.get("WEMEET_TEST_ACCOUNT_GUEST", ""),
             os.environ.get("WEMEET_TEST_PASSWORD_GUEST", "")),
        )
    if any(not account or not password for _, account, password in pairs):
        raise SystemExit("test account environment variables are incomplete")
    for role, account, password in pairs:
        if not 8 <= len(password) <= 16:
            raise SystemExit(f"{role} password length must be 8-16")
        name = f"codexrtc_{role}_{account[-6:]}"
        sock: socket.socket | None = None
        try:
            sock = new_connection()
            result = register_user(sock, name, account, password)
            if result.get("result") != REGISTER_SUCCESS:
                raise RuntimeError(f"{role} registration failed: result={result.get('result')}")
        finally:
            if sock is not None:
                sock.close()
        verified = False
        for _ in range(20):
            try:
                with new_connection() as verify_socket:
                    login_user(verify_socket, account, password, timeout=5.0)
                verified = True
                break
            except (ConnectionError, OSError, RuntimeError):
                time.sleep(0.5)
        if not verified:
            raise RuntimeError(f"{role} account was not login-ready after registration")
    print(f"EPHEMERAL_ACCOUNTS=READY count={len(pairs)} target={lookup_server_ip()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
