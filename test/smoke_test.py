"""CI smoke test: start server, login 2 users, send meeting chat, verify delivery.

Usage:
  python smoke_test.py              # protocol test only
  python smoke_test.py --restart    # restart with WEMEET_SERVER_RESTART_CMD, then test
  python smoke_test.py --build --restart  # qmake rebuild, restart, then test
"""

import socket
import subprocess
import time
import sys
import os
import shlex

from weemeet_proto import (
    SRV_PORT, lookup_server_ip,
    pack_login_rq, pack_meeting_create_rq, pack_meeting_join_rq,
    pack_meeting_chat_rq, pack_meeting_end_rq, pack_meeting_exit_rq,
    send_packet, recv_until_type,
    LOGIN_RS, MEETING_CREATE_RS, MEETING_JOIN_RS,
    MEETING_CHAT_NOTIFY, LOGIN_SUCCESS,
)

TARGET_IP = lookup_server_ip()
VM_IP = os.environ.get("WEMEET_VM_IP", TARGET_IP)
VM_USER = os.environ.get("WEMEET_VM_USER", "hbk")
SRV_DIR = os.environ.get("WEMEET_SERVER_DIR", "/home/hbk/Desktop/QtSave/WeMeetServer")
RESTART_CMD = os.environ.get("WEMEET_SERVER_RESTART_CMD", "")
SSH_BASE = [
    "ssh", "-o", "BatchMode=yes",
    "-o", "StrictHostKeyChecking=accept-new",
    "-o", "ConnectTimeout=10",
    f"{VM_USER}@{VM_IP}",
]
TEST_CHAT_MSG = "SMOKE_TEST_HELLO"


def fail(msg):
    print(f"\n=== [FAIL] {msg} ===")
    sys.exit(1)


def rprint(msg):
    print(f"  {msg}")


def load_test_credentials():
    names = (
        "WEMEET_TEST_ACCOUNT_HOST",
        "WEMEET_TEST_PASSWORD_HOST",
        "WEMEET_TEST_ACCOUNT_GUEST",
        "WEMEET_TEST_PASSWORD_GUEST",
    )
    values = {name: os.environ.get(name, "").strip() for name in names}
    missing = [name for name, value in values.items() if not value]
    if missing:
        print("\n=== [SKIP] Missing test credential environment variables: "
              + ", ".join(missing) + " ===")
        sys.exit(2)
    return (
        values["WEMEET_TEST_ACCOUNT_HOST"],
        values["WEMEET_TEST_PASSWORD_HOST"],
        values["WEMEET_TEST_ACCOUNT_GUEST"],
        values["WEMEET_TEST_PASSWORD_GUEST"],
    )


def ssh(cmd):
    """Run a command on the configured VM using key-based SSH."""
    return subprocess.run(
        SSH_BASE + [cmd],
        capture_output=True, text=True, timeout=120, env=os.environ.copy(),
    )


def step_server_build():
    print("[Build] Building server on VM (qmake + clean build)...")
    quoted_dir = shlex.quote(SRV_DIR)
    r = ssh(f"cd {quoted_dir} && qmake WeMeetServer.pro && make clean && make -j2 2>&1")
    if r.returncode != 0:
        fail(f"Build failed:\n{r.stdout}\n{r.stderr}")
    rprint("Build OK")


def step_server_start():
    print("[Start] Restarting server...")
    if not RESTART_CMD:
        fail("Set WEMEET_SERVER_RESTART_CMD before using --restart")
    r = ssh(RESTART_CMD)
    if r.returncode != 0:
        fail(f"Start failed:\n{r.stdout}\n{r.stderr}")
    rprint("Start command sent")


def step_server_wait():
    print("[Wait]  Polling server port 8080...")
    for i in range(30):
        try:
            probe = socket.create_connection((TARGET_IP, SRV_PORT), timeout=2)
            probe.close()
            rprint(f"Ready after {i + 1}s")
            return
        except OSError:
            time.sleep(1)
    fail("Server did not open port within 30s")


# --- Protocol test steps ---

def step_login(sock, number, password, label):
    """Login and return user info dict."""
    rprint(f"{label}: connecting...")
    sock.connect((TARGET_IP, SRV_PORT))
    send_packet(sock, pack_login_rq(number, password))
    result = recv_until_type(sock, LOGIN_RS)
    if result is None:
        fail(f"{label} login: no response")
    if result["result"] != LOGIN_SUCCESS:
        fail(f"{label} login: result={result['result']}")
    rprint(f"{label}: userId={result['userId']} name={result['userName']}")
    return result


def step_create_meeting(sock, info):
    rprint("User1: creating meeting...")
    send_packet(sock, pack_meeting_create_rq(info["userId"], info["userName"]))
    result = recv_until_type(sock, MEETING_CREATE_RS)
    if result is None or result["result"] != 0:
        fail(f"Meeting create failed: {result}")
    rprint(f"meetingId={result['meetingId']}")
    return result["meetingId"]


def step_join_meeting(sock, info, meeting_id):
    rprint("User2: joining meeting...")
    send_packet(sock, pack_meeting_join_rq(info["userId"], info["userName"], meeting_id))
    result = recv_until_type(sock, MEETING_JOIN_RS)
    if result is None or result["result"] != 0:
        fail(f"Meeting join failed: {result}")
    rprint(f"Joined meetingId={result['meetingId']}")


def step_send_and_verify(sock_sender, sock_receiver, info, meeting_id):
    rprint("User1: sending chat...")
    send_packet(sock_sender, pack_meeting_chat_rq(info["userId"], meeting_id, TEST_CHAT_MSG))

    rprint("User2: waiting for chat notify...")
    result = recv_until_type(sock_receiver, MEETING_CHAT_NOTIFY, timeout=10)
    if result is None:
        fail("Chat notify: no response")
    received = result["content"]
    if received != TEST_CHAT_MSG:
        fail(f"Content mismatch: expected '{TEST_CHAT_MSG}', got '{received}'")
    rprint(f"Message verified: '{received}' from {result['userName']}")


def step_cleanup(sock_sender, sock_receiver, info1, info2, meeting_id):
    rprint("Cleanup...")
    try:
        send_packet(sock_sender, pack_meeting_end_rq(info1["userId"], meeting_id))
        time.sleep(0.3)
    except Exception:
        pass
    for s in [sock_sender, sock_receiver]:
        try:
            s.close()
        except Exception:
            pass


def main():
    do_build = "--build" in sys.argv
    do_restart = "--restart" in sys.argv
    user1, password1, user2, password2 = load_test_credentials()

    print("=== WeMeet Smoke Test ===")
    if do_build and not do_restart:
        fail("--build requires --restart so the tested process matches the new binary")
    if do_build:
        step_server_build()
    if do_restart:
        step_server_start()
        step_server_wait()

    sock1 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock2 = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    info1 = info2 = None
    meeting_id = None

    try:
        info1 = step_login(sock1, user1, password1, "User1")
        info2 = step_login(sock2, user2, password2, "User2")
        meeting_id = step_create_meeting(sock1, info1)
        step_join_meeting(sock2, info2, meeting_id)
        step_send_and_verify(sock1, sock2, info1, meeting_id)
        print("\n=== [PASS] All checks OK ===")
        sys.exit(0)
    except Exception as e:
        import traceback
        traceback.print_exc()
        fail(str(e))
    finally:
        if info1 and info2 and meeting_id:
            step_cleanup(sock1, sock2, info1, info2, meeting_id)


if __name__ == "__main__":
    main()
