"""WeMeet binary protocol pack/unpack helpers.

Verified struct sizes (MinGW 8.1 32-bit, default alignment=4):
  LOGIN_RQ=64          LOGIN_RS=44          REGISTER_RQ=96        REGISTER_RS=8
  MEETING_CREATE_RQ=60  MEETING_CREATE_RS=12  MEETING_JOIN_RQ=68
  MEETING_JOIN_RS=16    MEETING_EXIT_RQ=12    MEETING_JOIN_NOTIFY=72
  MEETING_CHAT_RQ=8204  MEETING_CHAT_NOTIFY=8236
  MEETING_AUDIO_RQ=4116 MEETING_VIDEO_RQ=524312

Padding rules: short=2-align, int=4-align. Struct tail padded to max member alignment (4).
JOIN_RQ has 2-byte pad after userName (offset 38→40) and after udpPort (offset 46→48).
JOIN_NOTIFY has 2-byte pad after userName (offset 42→44) and after udpPort (offset 50→52).
"""

import struct
import socket
import time
import random
import os

# --- Protocol constants from Net/def.h ---

# Server address (environment variables override the current dev profile).
SRV_IP = os.environ.get("WEMEET_SRV", "192.168.0.103")
SRV_PORT = int(os.environ.get("WEMEET_TCP_PORT", "8080"))
UDP_PORT = int(os.environ.get("WEMEET_UDP_PORT", "8081"))
MAX_LENGTH = 30
CONTENT_LENGTH = 8192

BASE = 1000

# Request types
REGISTER_RQ = BASE + 1
REGISTER_RS = BASE + 2
LOGIN_RQ = BASE + 3
LOGIN_RS = BASE + 4
ADD_FRIEND_RQ = BASE + 5
ADD_FRIEND_RS = BASE + 6
USER_CHAT_RQ = BASE + 7
USER_CHAT_NOTIFY = BASE + 8
FRIEND_INFO = BASE + 10
FRIEND_REQUEST_NOTIFY = BASE + 11
MEETING_CREATE_RQ = BASE + 12
MEETING_CREATE_RS = BASE + 13
MEETING_JOIN_RQ = BASE + 14
MEETING_JOIN_RS = BASE + 15
MEETING_EXIT_RQ = BASE + 16
MEETING_JOIN_NOTIFY = BASE + 17
MEETING_EXIT_NOTIFY = BASE + 18
MEETING_CHAT_RQ = BASE + 19
MEETING_CHAT_NOTIFY = BASE + 20
MEETING_MEMBER_INFO = BASE + 21
MEETING_AUDIO_RQ = BASE + 22
MEETING_VIDEO_RQ = BASE + 23
DELETE_FRIEND_RQ = BASE + 24
DELETE_FRIEND_RS = BASE + 25
FRIEND_STATUS_NOTIFY = BASE + 26
MEETING_END_RQ = BASE + 27
MEETING_KICK_RQ = BASE + 28
MEETING_KICK_NOTIFY = BASE + 29
GET_FRIEND_REQUESTS_RQ = BASE + 30
GET_FRIEND_REQUESTS_RS = BASE + 31
FRIEND_REQUEST_ACTION_RQ = BASE + 32
FRIEND_REQUEST_ACTION_RS = BASE + 33
MEETING_MUTE_RQ = BASE + 34
MEETING_MUTE_NOTIFY = BASE + 35
FORCE_LOGOUT_NOTIFY = BASE + 36
MEETING_IDR_REQUEST = BASE + 37
MEETING_NACK_RQ = BASE + 38
MEETING_SUBSCRIBE_RQ = BASE + 39
HEARTBEAT_PING = BASE + 40
HEARTBEAT_PONG = BASE + 41

# Result codes
LOGIN_SUCCESS = 0
REGISTER_SUCCESS = 0
MEETING_RESULT_OK = 0

# Server push types (consume silently)
SERVER_PUSH_TYPES = {
    FRIEND_INFO,
    FRIEND_REQUEST_NOTIFY,
    MEETING_JOIN_NOTIFY,
    MEETING_EXIT_NOTIFY,
    MEETING_MEMBER_INFO,
    FRIEND_STATUS_NOTIFY,
    DELETE_FRIEND_RS,
}

# Struct sizes (verified against MinGW 8.1 32-bit)
SIZES = {
    REGISTER_RQ: 96,
    REGISTER_RS: 8,
    LOGIN_RQ: 64,
    LOGIN_RS: 44,
    MEETING_CREATE_RQ: 60,
    MEETING_CREATE_RS: 12,
    MEETING_JOIN_RQ: 68,
    MEETING_JOIN_RS: 16,
    MEETING_EXIT_RQ: 12,
    MEETING_JOIN_NOTIFY: 72,
    MEETING_CHAT_RQ: 8204,
    MEETING_CHAT_NOTIFY: 8236,
    MEETING_AUDIO_RQ: 4116,
    MEETING_VIDEO_RQ: 524312,
    MEETING_SUBSCRIBE_RQ: 56,
    HEARTBEAT_PING: 12,
    HEARTBEAT_PONG: 12,
}


def _pad_str(s, size):
    """Encode UTF-8 string, truncate to size-1, null-pad to exactly size bytes."""
    b = s.encode("utf-8")[: size - 1]
    return b + b"\x00" * (size - len(b))


def _unpad_str(b):
    """Strip trailing nulls, decode UTF-8."""
    return b.rstrip(b"\x00").decode("utf-8", errors="replace")


# ---------------------------------------------------------------------------
# Register
# ---------------------------------------------------------------------------

def pack_register_rq(name, tel, password):
    """Register request including the two-byte C++ tail padding (96 bytes)."""
    buf = bytearray(96)
    struct.pack_into("<i", buf, 0, REGISTER_RQ)
    buf[4:34] = _pad_str(name, 30)
    buf[34:64] = _pad_str(tel, 30)
    buf[64:94] = _pad_str(password, 30)
    return bytes(buf)


def unpack_register_rs(data):
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "result": struct.unpack_from("<i", data, 4)[0],
    }


# ---------------------------------------------------------------------------
# Login
# ---------------------------------------------------------------------------

def pack_login_rq(tel, password):
    buf = bytearray(64)
    struct.pack_into("<i", buf, 0, LOGIN_RQ)
    buf[4:34] = _pad_str(tel, 30)
    buf[34:64] = _pad_str(password, 30)
    return bytes(buf)


def unpack_login_rs(data):
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "userId": struct.unpack_from("<i", data, 4)[0],
        "userName": _unpad_str(data[8:38]),
        "result": struct.unpack_from("<i", data, 40)[0],
    }


# ---------------------------------------------------------------------------
# Meeting Create
# ---------------------------------------------------------------------------

def pack_meeting_create_rq(user_id, user_name, udp_port=0,
                           ssrc_audio=0, ssrc_camera_low=0,
                           ssrc_camera_high=0, ssrc_screen_low=0,
                           ssrc_screen_high=0):
    """Create meeting: 60 bytes with five UDP media SSRC fields.

    Layout: type(4) + userId(4) + userName(30) + udpPort(2) +
            ssrcAudio(4) + cameraLow(4) + cameraHigh(4) +
            screenLow(4) + screenHigh(4) = 60
    """
    buf = bytearray(60)
    struct.pack_into("<i", buf, 0, MEETING_CREATE_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    buf[8:38] = _pad_str(user_name, 30)
    struct.pack_into("<H", buf, 38, udp_port)
    struct.pack_into("<I", buf, 40, ssrc_audio)
    struct.pack_into("<I", buf, 44, ssrc_camera_low)
    struct.pack_into("<I", buf, 48, ssrc_camera_high)
    struct.pack_into("<I", buf, 52, ssrc_screen_low)
    struct.pack_into("<I", buf, 56, ssrc_screen_high)
    return bytes(buf)


def unpack_meeting_create_rs(data):
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "meetingId": struct.unpack_from("<i", data, 4)[0],
        "result": struct.unpack_from("<i", data, 8)[0],
    }


# ---------------------------------------------------------------------------
# Meeting Join
# ---------------------------------------------------------------------------

def pack_meeting_join_rq(user_id, user_name, meeting_id, udp_port=0,
                         ssrc_audio=0, ssrc_camera_low=0,
                         ssrc_camera_high=0, ssrc_screen_low=0,
                         ssrc_screen_high=0):
    """Join meeting: 68 bytes with five UDP media SSRC fields.

    Layout: type(4) + userId(4) + userName(30) + [pad 2] + meetingId(4) +
            udpPort(2) + [pad 2] + ssrcAudio(4) + cameraLow(4) +
            cameraHigh(4) + screenLow(4) + screenHigh(4) = 68
    """
    buf = bytearray(68)
    struct.pack_into("<i", buf, 0, MEETING_JOIN_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    buf[8:38] = _pad_str(user_name, 30)
    # 2 bytes padding at offset 38-39 (userName ends at 38, meetingId needs 4-align at 40)
    struct.pack_into("<i", buf, 40, meeting_id)
    struct.pack_into("<H", buf, 44, udp_port)
    # 2 bytes padding at offset 46-47 (udpPort ends at 46, ssrc needs 4-align at 48)
    struct.pack_into("<I", buf, 48, ssrc_audio)
    struct.pack_into("<I", buf, 52, ssrc_camera_low)
    struct.pack_into("<I", buf, 56, ssrc_camera_high)
    struct.pack_into("<I", buf, 60, ssrc_screen_low)
    struct.pack_into("<I", buf, 64, ssrc_screen_high)
    return bytes(buf)


def unpack_meeting_join_rs(data):
    """16 bytes: type + meetingId + result + isCreator."""
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "meetingId": struct.unpack_from("<i", data, 4)[0],
        "result": struct.unpack_from("<i", data, 8)[0],
        "isCreator": struct.unpack_from("<i", data, 12)[0],
    }


# ---------------------------------------------------------------------------
# Meeting Exit / End
# ---------------------------------------------------------------------------

def pack_meeting_exit_rq(user_id, meeting_id):
    buf = bytearray(12)
    struct.pack_into("<i", buf, 0, MEETING_EXIT_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    struct.pack_into("<i", buf, 8, meeting_id)
    return bytes(buf)


def pack_meeting_end_rq(user_id, meeting_id):
    buf = bytearray(12)
    struct.pack_into("<i", buf, 0, MEETING_END_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    struct.pack_into("<i", buf, 8, meeting_id)
    return bytes(buf)


def pack_meeting_subscribe_rq(user_id, meeting_id, publisher_ids):
    """Subscribe to at most ten publishers: 56-byte native C++ layout."""
    targets = list(publisher_ids)
    if len(targets) > 10:
        raise ValueError("publisher_ids exceeds protocol limit 10")
    buf = bytearray(56)
    struct.pack_into("<iii", buf, 0, MEETING_SUBSCRIBE_RQ, user_id, meeting_id)
    struct.pack_into("<i", buf, 12, len(targets))
    for index, publisher_id in enumerate(targets):
        struct.pack_into("<i", buf, 16 + index * 4, int(publisher_id))
    return bytes(buf)


def pack_heartbeat_ping(user_id, meeting_id):
    return struct.pack("<iii", HEARTBEAT_PING, user_id, meeting_id)


# ---------------------------------------------------------------------------
# Meeting Chat
# ---------------------------------------------------------------------------

def pack_meeting_chat_rq(user_id, meeting_id, content):
    buf = bytearray(8204)
    struct.pack_into("<i", buf, 0, MEETING_CHAT_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    struct.pack_into("<i", buf, 8, meeting_id)
    buf[12:8204] = _pad_str(content, 8192)
    return bytes(buf)


def unpack_meeting_chat_notify(data):
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "userId": struct.unpack_from("<i", data, 4)[0],
        "userName": _unpad_str(data[8:38]),
        "meetingId": struct.unpack_from("<i", data, 40)[0],
        "content": _unpad_str(data[44:8236]),
    }


# ---------------------------------------------------------------------------
# Meeting Join Notify (72 bytes with five SSRC fields)
# ---------------------------------------------------------------------------

def unpack_meeting_join_notify(data):
    """72 bytes: identity fields followed by five media SSRC values."""
    return {
        "type": struct.unpack_from("<i", data, 0)[0],
        "meetingId": struct.unpack_from("<i", data, 4)[0],
        "userId": struct.unpack_from("<i", data, 8)[0],
        "userName": _unpad_str(data[12:42]),
        "isCreator": struct.unpack_from("<i", data, 44)[0],
        "udpPort": struct.unpack_from("<H", data, 48)[0],
        "ssrcAudio": struct.unpack_from("<I", data, 52)[0],
        "ssrcCameraLow": struct.unpack_from("<I", data, 56)[0],
        "ssrcCameraHigh": struct.unpack_from("<I", data, 60)[0],
        "ssrcScreenLow": struct.unpack_from("<I", data, 64)[0],
        "ssrcScreenHigh": struct.unpack_from("<I", data, 68)[0],
    }


# ---------------------------------------------------------------------------
# Legacy meeting audio/video TCP packet helpers, retained for protocol stress tests
# ---------------------------------------------------------------------------

def pack_meeting_audio_rq(user_id, meeting_id, data_bytes):
    """Pack the legacy TCP audio struct (4116 bytes). data_bytes <= 4096."""
    buf = bytearray(4116)
    struct.pack_into("<i", buf, 0, MEETING_AUDIO_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    struct.pack_into("<i", buf, 8, meeting_id)
    dlen = min(len(data_bytes), 4096)
    struct.pack_into("<i", buf, 12, dlen)
    buf[16:16 + dlen] = data_bytes[:dlen]
    return bytes(buf)


def pack_meeting_video_rq(user_id, meeting_id, data_bytes, codec=1, video_source=0):
    """Pack the legacy TCP video struct (524312 bytes). data_bytes <= 524288."""
    buf = bytearray(524312)
    struct.pack_into("<i", buf, 0, MEETING_VIDEO_RQ)
    struct.pack_into("<i", buf, 4, user_id)
    struct.pack_into("<i", buf, 8, meeting_id)
    dlen = min(len(data_bytes), 524288)
    struct.pack_into("<i", buf, 12, dlen)
    struct.pack_into("<i", buf, 16, codec)
    struct.pack_into("<i", buf, 20, video_source)
    buf[24:24 + dlen] = data_bytes[:dlen]
    return bytes(buf)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def peek_type(data):
    """Read packType from raw bytes without knowing struct."""
    return struct.unpack_from("<i", data, 0)[0]


def send_packet(sock, payload):
    """4-byte LE length prefix + payload, matching TCPClient::sendData."""
    header = struct.pack("<i", len(payload))
    sock.sendall(header + payload)


def recv_packet(sock, timeout=5.0):
    """Read length-prefixed packet, matching TCPClient::recvData loop."""
    sock.settimeout(timeout)
    header = _recv_exact(sock, 4)
    if header is None:
        return None
    pack_len = struct.unpack("<i", header)[0]
    if pack_len <= 0 or pack_len > 100 * 1024 * 1024:
        raise ValueError(f"Bad packet length: {pack_len}")
    data = _recv_exact(sock, pack_len)
    return data


def _recv_exact(sock, n):
    """Receive exactly n bytes, return None on timeout/EOF."""
    buf = bytearray()
    while len(buf) < n:
        try:
            chunk = sock.recv(n - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        except socket.timeout:
            return None
    return bytes(buf)


def recv_packet_type(sock, expected_type, timeout=5.0):
    """Receive next packet and verify type. Returns parsed dict or None."""
    data = recv_packet(sock, timeout)
    if data is None:
        return None
    handlers = {
        LOGIN_RS: unpack_login_rs,
        MEETING_CREATE_RS: unpack_meeting_create_rs,
        MEETING_JOIN_RS: unpack_meeting_join_rs,
        MEETING_JOIN_NOTIFY: unpack_meeting_join_notify,
        MEETING_CHAT_NOTIFY: unpack_meeting_chat_notify,
    }
    pt = peek_type(data)
    if pt != expected_type:
        raise ValueError(f"Expected type {expected_type}, got {pt}")
    if pt in handlers:
        return handlers[pt](data)
    return {"type": pt, "raw": data}


def recv_until_type(sock, expected_type, timeout=5.0):
    """Receive packets, consuming server pushes, until expected type arrives."""
    deadline = time.time() + timeout
    handlers = {
        LOGIN_RS: unpack_login_rs,
        MEETING_CREATE_RS: unpack_meeting_create_rs,
        MEETING_JOIN_RS: unpack_meeting_join_rs,
        MEETING_JOIN_NOTIFY: unpack_meeting_join_notify,
        MEETING_CHAT_NOTIFY: unpack_meeting_chat_notify,
        REGISTER_RS: unpack_register_rs,
    }
    pushes = []
    while time.time() < deadline:
        remaining = deadline - time.time()
        data = recv_packet(sock, max(remaining, 0.5))
        if data is None:
            return None
        pt = peek_type(data)
        if pt in SERVER_PUSH_TYPES:
            pushes.append(pt)
            continue
        if pt == expected_type:
            if pt in handlers:
                return handlers[pt](data)
            return {"type": pt, "raw": data}
        raise ValueError(
            f"Expected type {expected_type}, got unexpected {pt}"
        )
    raise socket.timeout(f"Timeout waiting for type {expected_type}")


def lookup_server_ip():
    """Resolve server IP from env, release config, dev profile, then default."""
    if "WEMEET_SRV" in os.environ:
        return os.environ["WEMEET_SRV"]
    # Compatibility for the historical misspelling used by older local jobs.
    if "WEEMEET_SRV" in os.environ:
        return os.environ["WEEMEET_SRV"]
    project_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    candidates = [
        os.environ.get("WEMEET_CONFIG", ""),
        os.path.join(project_root, "release", "server.conf"),
        os.path.join(project_root, "config", "dev", "client.conf.example"),
    ]
    for conf_path in candidates:
        if not conf_path:
            continue
        try:
            with open(conf_path, encoding="utf-8-sig") as config_file:
                lines = [line.strip() for line in config_file.readlines()]
            if len(lines) == 3 and all(lines):
                return lines[0]
        except OSError:
            continue
    return SRV_IP


def new_connection():
    """Create a connected TCP socket to the server."""
    ip = lookup_server_ip()
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.connect((ip, SRV_PORT))
    return sock


def login_user(sock, tel, password, timeout=5.0):
    """Login and return user info dict (userId, userName) or raise."""
    send_packet(sock, pack_login_rq(tel, password))
    result = recv_until_type(sock, LOGIN_RS, timeout)
    if result is None:
        raise ConnectionError(f"Login timeout for {tel}")
    if result["result"] != LOGIN_SUCCESS:
        raise RuntimeError(f"Login failed for {tel}: result={result['result']}")
    return result


def register_user(sock, name, tel, password, timeout=5.0):
    """Register a new user. Returns result dict or raises."""
    send_packet(sock, pack_register_rq(name, tel, password))
    result = recv_until_type(sock, REGISTER_RS, timeout)
    if result is None:
        raise ConnectionError(f"Register timeout for {tel}")
    return result


def random_ssrc():
    """Generate a random 30-bit SSRC (fits in unsigned int)."""
    return random.randint(0, 0x3FFFFFFF)
