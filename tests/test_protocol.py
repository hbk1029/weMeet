#!/usr/bin/env python3
"""WeMeet Protocol v3 双端端到端协议测试（TCP 信令 + UDP NAT 学习与 SFU 转发）。"""

import argparse
import socket
import struct
import sys
import time

# ---- 协议号（与 common/protocol.h ProtocolVersion = 3 保持一致）----
DEF_REGISTER_RQ = 1001
DEF_REGISTER_RS = 1002
DEF_LOGIN_RQ = 1003
DEF_LOGIN_RS = 1004
DEF_FORCE_LOGOUT_NOTIFY = 1005
DEF_HEARTBEAT_PING = 1006
DEF_HEARTBEAT_PONG = 1007

DEF_FRIEND_INFO = 1101
DEF_FRIEND_STATUS_NOTIFY = 1102
DEF_ADD_FRIEND_RQ = 1103
DEF_ADD_FRIEND_RS = 1104
DEF_FRIEND_REQUEST_NOTIFY = 1105
DEF_FRIEND_REPLY_RQ = 1106
DEF_FRIEND_REPLY_RS = 1107
DEF_DELETE_FRIEND_RQ = 1108
DEF_DELETE_FRIEND_RS = 1109
DEF_USER_CHAT_RQ = 1110
DEF_USER_CHAT_NOTIFY = 1111

DEF_MEETING_CREATE_RQ = 1201
DEF_MEETING_CREATE_RS = 1202
DEF_MEETING_JOIN_RQ = 1203
DEF_MEETING_JOIN_RS = 1204
DEF_MEETING_JOIN_NOTIFY = 1205
DEF_MEETING_MEMBER_INFO = 1206
DEF_MEETING_EXIT_RQ = 1207
DEF_MEETING_EXIT_NOTIFY = 1208
DEF_MEETING_END_RQ = 1209
DEF_MEETING_KICK_RQ = 1210
DEF_MEETING_KICK_NOTIFY = 1211
DEF_MEETING_MUTE_RQ = 1212
DEF_MEETING_MUTE_NOTIFY = 1213
DEF_MEETING_CHAT_RQ = 1214
DEF_MEETING_CHAT_NOTIFY = 1215

DEF_MEETING_VIDEO_STOP_RQ = 1301
DEF_MEETING_VIDEO_STOP_NOTIFY = 1302
DEF_MEETING_IDR_REQUEST = 1303
DEF_MEETING_NACK_RQ = 1304

# ---- 状态码（与 common/protocol.h 保持一致）----
REGISTER_SUCCESS = 0
REGISTER_NAME_EXIST = 1
REGISTER_TEL_EXIST = 2
REGISTER_INVALID = 3
REGISTER_FAILED = 4

LOGIN_SUCCESS = 0
LOGIN_TEL_NOT_EXISTS = 1
LOGIN_PASSWORD_ERROR = 2

FRIEND_REQUEST_SEND = 4
REPLY_ACCEPT = 1

MEETING_CREATE_SUCCESS = 0
MEETING_JOIN_SUCCESS = 0
MEETING_NOT_EXISTS = 1
MEETING_ENDED = 2

# 回归专用测试账号（首次运行若库里不存在会自动注册）
TEST_USER_A = ("reg_user_a", "13800000003", "Test1234")
TEST_USER_B = ("reg_user_b", "13800000004", "Test1234")


def cstr(raw: bytes) -> str:
    return raw.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def pad_bytes(text: str, length: int) -> bytes:
    encoded = text.encode("utf-8")[: length - 1]
    return encoded + b"\x00" * (length - len(encoded))


def build_rtp(pt: int, seq: int, ts: int, ssrc: int, payload: bytes = b"") -> bytes:
    return struct.pack(">BBHII", 0x80, pt, seq, ts, ssrc) + payload


class TestClient:
    def __init__(self, label: str, host: str, tcp_port: int):
        self.label = label
        self.sock = socket.create_connection((host, tcp_port), timeout=3.0)
        self.sock.settimeout(2.0)
        self.buf = bytearray()
        self.user_id = 0
        self.user_name = ""

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send_pkt(self, payload: bytes):
        self.sock.sendall(struct.pack("<i", len(payload)) + payload)

    def _recv_exact(self, n: int, timeout: float) -> bytes:
        self.sock.settimeout(timeout)
        while len(self.buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise EOFError(f"{self.label}: server closed connection")
            self.buf.extend(chunk)
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def recv_pkt(self, timeout: float = 2.0):
        hdr = self._recv_exact(4, timeout)
        (length,) = struct.unpack("<i", hdr)
        body = self._recv_exact(length, timeout)
        (ptype,) = struct.unpack_from("<i", body, 0)
        return ptype, body

    def expect_pkt(self, expected_type: int, timeout: float = 2.5) -> bytes:
        deadline = time.monotonic() + timeout
        skipped = []
        while True:
            rem = deadline - time.monotonic()
            if rem <= 0:
                raise AssertionError(
                    f"{self.label}: timed out waiting for type={expected_type}, saw={skipped}"
                )
            ptype, body = self.recv_pkt(timeout=rem)
            if ptype == expected_type:
                return body
            skipped.append(ptype)

    def expect_no_pkt(self, duration: float = 0.25):
        try:
            ptype, _ = self.recv_pkt(timeout=duration)
            raise AssertionError(f"{self.label}: expected NO packet, got type={ptype}")
        except socket.timeout:
            return

    def drain(self, duration: float = 0.2):
        pkts = []
        while True:
            try:
                pkts.append(self.recv_pkt(timeout=duration))
            except socket.timeout:
                return pkts

    def register(self, name: str, tel: str, password: str) -> int:
        self.send_pkt(
            struct.pack(
                "<i30s30s65s3x",
                DEF_REGISTER_RQ,
                pad_bytes(name, 30),
                pad_bytes(tel, 30),
                pad_bytes(password, 65),
            )
        )
        body = self.expect_pkt(DEF_REGISTER_RS)
        _, result = struct.unpack("<ii", body)
        return result

    def login(self, tel: str, password: str) -> int:
        self.send_pkt(
            struct.pack("<i30s65s1x", DEF_LOGIN_RQ, pad_bytes(tel, 30), pad_bytes(password, 65))
        )
        body = self.expect_pkt(DEF_LOGIN_RS)
        _, uid, name_raw, result = struct.unpack("<ii30s2xi", body)
        self.user_id = uid
        self.user_name = cstr(name_raw)
        return result


def ensure_test_accounts(host: str, tcp_port: int):
    cli = TestClient("Setup", host, tcp_port)
    try:
        for name, tel, password in (TEST_USER_A, TEST_USER_B):
            res = cli.register(name, tel, password)
            assert res in (REGISTER_SUCCESS, REGISTER_NAME_EXIST, REGISTER_TEL_EXIST), (
                f"unexpected register result={res} for {tel}"
            )
    finally:
        cli.close()


def run_all(host: str, tcp_port: int, udp_port: int):
    passed = []
    open_clients = []
    open_udp = []

    def new_client(label: str) -> TestClient:
        cli = TestClient(label, host, tcp_port)
        open_clients.append(cli)
        return cli

    def ok(name: str):
        print(f"  [PASS] {name}")
        passed.append(name)

    try:
        ensure_test_accounts(host, tcp_port)

        # 1. 服务端连接态门禁：未登录连接发送业务包必须静默丢弃
        unauth = new_client("Unauth")
        unauth.send_pkt(struct.pack("<i", DEF_HEARTBEAT_PING))
        unauth.send_pkt(struct.pack("<i30s2x", DEF_ADD_FRIEND_RQ, pad_bytes("someone", 30)))
        unauth.send_pkt(struct.pack("<i5I", DEF_MEETING_CREATE_RQ, 100, 101, 102, 103, 104))
        unauth.expect_no_pkt(0.3)
        unauth.close()
        ok("1. 服务端门禁拦截未登录请求 (PING / ADD_FRIEND / CREATE_MEETING)")

        # 2. 弱密码/非法手机号注册拦截 + 登录错误分支
        bad = new_client("BadLogin")
        assert bad.register("weak_user", "13899990001", "123456") == REGISTER_INVALID
        assert bad.register("bad_tel", "12345", "Test1234") == REGISTER_INVALID
        assert bad.login("13899999999", "Test1234") == LOGIN_TEL_NOT_EXISTS
        assert bad.login(TEST_USER_A[1], "WrongPass") == LOGIN_PASSWORD_ERROR
        bad.close()
        ok("2. 弱密码注册拦截 + 登录错误分支 (账号不存在=1, 密码错误=2)")

        # 3. 双账号正常登录
        a = new_client("A")
        assert a.login(TEST_USER_A[1], TEST_USER_A[2]) == LOGIN_SUCCESS
        a_init = a.drain(0.25)
        assert any(t == DEF_FRIEND_INFO for t, _ in a_init), "A did not receive FRIEND_INFO"

        b = new_client("B")
        assert b.login(TEST_USER_B[1], TEST_USER_B[2]) == LOGIN_SUCCESS
        b.drain(0.25)
        a.drain(0.15)
        ok(f"3. 双账号正常登录 (A={a.user_id}:{a.user_name}, B={b.user_id}:{b.user_name})")

        # 4. 异地顶号踢旧连接
        a2 = new_client("A2")
        assert a2.login(TEST_USER_A[1], TEST_USER_A[2]) == LOGIN_SUCCESS
        a.expect_pkt(DEF_FORCE_LOGOUT_NOTIFY)
        a.close()
        a2.drain(0.25)
        a = a2
        a.label = "A"
        b.drain(0.15)
        ok("4. 异地顶号触发旧连接 FORCE_LOGOUT_NOTIFY")

        # 5. 4 字节心跳 PING/PONG
        a.send_pkt(struct.pack("<i", DEF_HEARTBEAT_PING))
        pong = a.expect_pkt(DEF_HEARTBEAT_PONG)
        assert len(pong) == 4, f"expected 4B PONG, got {len(pong)}B"
        ok("5. 4 字节心跳 PING/PONG (Protocol v3)")

        # 6. 好友删除 → 申请 → 推送 → 同意 → 私聊（无请求侧 userId/userName）
        a.send_pkt(struct.pack("<ii", DEF_DELETE_FRIEND_RQ, b.user_id))
        a.expect_pkt(DEF_DELETE_FRIEND_RS)
        b.drain(0.15)

        a.send_pkt(struct.pack("<i30s2x", DEF_ADD_FRIEND_RQ, pad_bytes(b.user_name, 30)))
        add_rs = a.expect_pkt(DEF_ADD_FRIEND_RS)
        _, add_res, _ = struct.unpack("<iii", add_rs)
        assert add_res == FRIEND_REQUEST_SEND, f"expected REQUEST_SEND(4), got {add_res}"

        req_notify = b.expect_pkt(DEF_FRIEND_REQUEST_NOTIFY)
        _, from_id, from_name_raw, req_id = struct.unpack("<ii30s2xi", req_notify)
        assert from_id == a.user_id and cstr(from_name_raw) == a.user_name

        b.send_pkt(struct.pack("<iii", DEF_FRIEND_REPLY_RQ, req_id, REPLY_ACCEPT))
        reply_rs = b.expect_pkt(DEF_FRIEND_REPLY_RS)
        _, r_id, r_res, r_act = struct.unpack("<iiii", reply_rs)
        assert r_id == req_id and r_res == 0 and r_act == REPLY_ACCEPT
        a.drain(0.2)
        b.drain(0.2)

        a.send_pkt(struct.pack("<ii8192s", DEF_USER_CHAT_RQ, b.user_id, pad_bytes("hello v3", 8192)))
        chat_notify = b.expect_pkt(DEF_USER_CHAT_NOTIFY)
        _, sender_id, sender_name_raw, content_raw = struct.unpack("<ii30s8192s2x", chat_notify)
        assert sender_id == a.user_id and cstr(sender_name_raw) == a.user_name
        assert cstr(content_raw) == "hello v3"
        ok("6. 好友删/加/推送/同意/私聊全链路 (无请求侧 userId/userName)")

        # 7. 创建会议（24B CREATE_RQ → 68B MEMBER_INFO，无 udpPort）
        a_ssrcs = (11001, 11002, 11003, 11004, 11005)
        b_ssrcs = (22001, 22002, 22003, 22004, 22005)
        a.send_pkt(struct.pack("<i5I", DEF_MEETING_CREATE_RQ, *a_ssrcs))
        create_rs = a.expect_pkt(DEF_MEETING_CREATE_RS)
        _, meeting_id, create_res = struct.unpack("<iii", create_rs)
        assert create_res == MEETING_CREATE_SUCCESS and meeting_id > 0
        mem_a = a.expect_pkt(DEF_MEETING_MEMBER_INFO)
        assert len(mem_a) == 68
        _, m_id, m_uid, _, m_creator, *m_ssrcs = struct.unpack("<iii30s2xi5I", mem_a)
        assert m_id == meeting_id and m_uid == a.user_id and m_creator == 1 and tuple(m_ssrcs) == a_ssrcs
        ok(f"7. 创建会议 (24B CREATE_RQ → 68B MEMBER_INFO, meetingId={meeting_id})")

        # 8. 加入会议（不存在=1 / 成功=0）
        b.send_pkt(struct.pack("<ii5I", DEF_MEETING_JOIN_RQ, 999999999, *b_ssrcs))
        bad_join = b.expect_pkt(DEF_MEETING_JOIN_RS)
        assert struct.unpack("<iiii", bad_join)[2] == MEETING_NOT_EXISTS

        b.send_pkt(struct.pack("<ii5I", DEF_MEETING_JOIN_RQ, meeting_id, *b_ssrcs))
        join_rs = b.expect_pkt(DEF_MEETING_JOIN_RS)
        _, j_mid, j_res, j_creator = struct.unpack("<iiii", join_rs)
        assert j_mid == meeting_id and j_res == MEETING_JOIN_SUCCESS and j_creator == 0

        b_mems = [b.expect_pkt(DEF_MEETING_MEMBER_INFO), b.expect_pkt(DEF_MEETING_MEMBER_INFO)]
        assert all(len(m) == 68 for m in b_mems)
        join_notify = a.expect_pkt(DEF_MEETING_JOIN_NOTIFY)
        assert len(join_notify) == 68
        _, jn_mid, jn_uid, _, _, *jn_ssrcs = struct.unpack("<iii30s2xi5I", join_notify)
        assert jn_mid == meeting_id and jn_uid == b.user_id and tuple(jn_ssrcs) == b_ssrcs
        ok("8. 加入会议 (28B JOIN_RQ → 不存在=1 / 成功=0 + 68B MEMBER_INFO/JOIN_NOTIFY)")

        # 9. 纯 SSRC 动态 UDP NAT 地址学习 + 双向转发 + 默认高清选层过滤
        udp_a = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        udp_b = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        open_udp.extend((udp_a, udp_b))
        udp_a.bind(("0.0.0.0", 0))
        udp_b.bind(("0.0.0.0", 0))
        udp_a.settimeout(2.0)
        udp_b.settimeout(2.0)

        udp_a.sendto(build_rtp(96, 0xFFFF, 0, a_ssrcs[0]), (host, udp_port))
        udp_b.sendto(build_rtp(96, 0xFFFF, 0, b_ssrcs[0]), (host, udp_port))
        time.sleep(0.08)

        for sock in (udp_a, udp_b):
            sock.settimeout(0.05)
            while True:
                try:
                    sock.recvfrom(4096)
                except socket.timeout:
                    break
            sock.settimeout(2.0)

        pkt_a_to_b = build_rtp(96, 1, 960, a_ssrcs[0], b"OPUS_AUDIO_FROM_A")
        udp_a.sendto(pkt_a_to_b, (host, udp_port))
        recv_b, _ = udp_b.recvfrom(4096)
        assert recv_b == pkt_a_to_b, "B did not receive exact RTP audio from A"

        # QualityControl 默认 QUALITY_HIGH：标清低层被过滤，高清高层正常转发
        pkt_b_low = build_rtp(97, 1, 3600, b_ssrcs[1], b"H264_CAM_LOW_FROM_B")
        udp_b.sendto(pkt_b_low, (host, udp_port))
        udp_a.settimeout(0.15)
        try:
            unexpected, _ = udp_a.recvfrom(4096)
            raise AssertionError(f"A should not receive LOW layer by default, got {len(unexpected)}B")
        except socket.timeout:
            pass
        udp_a.settimeout(2.0)

        pkt_b_high = build_rtp(97, 2, 7200, b_ssrcs[2], b"H264_CAM_HIGH_FROM_B")
        udp_b.sendto(pkt_b_high, (host, udp_port))
        recv_a, _ = udp_a.recvfrom(4096)
        assert recv_a == pkt_b_high, "A did not receive exact RTP camera HIGH from B"
        ok("9. UDP SSRC 动态地址学习 + 双向音视频转发 + SFU 默认高清选层过滤")

        # 10. 会内聊天、禁言拦截、非主持人越权踢人拦截与解禁恢复
        a.send_pkt(struct.pack("<ii8192s", DEF_MEETING_CHAT_RQ, meeting_id, pad_bytes("meeting hi", 8192)))
        for cli in (a, b):
            mc = cli.expect_pkt(DEF_MEETING_CHAT_NOTIFY)
            _, uid, _, mid, content = struct.unpack("<ii30s2xi8192s", mc)
            assert uid == a.user_id and mid == meeting_id and cstr(content) == "meeting hi"

        a.send_pkt(struct.pack("<iiii", DEF_MEETING_MUTE_RQ, meeting_id, b.user_id, 1))
        for cli in (a, b):
            mn = cli.expect_pkt(DEF_MEETING_MUTE_NOTIFY)
            _, mid, uid, muted = struct.unpack("<iiii", mn)
            assert mid == meeting_id and uid == b.user_id and muted == 1

        b.send_pkt(struct.pack("<ii8192s", DEF_MEETING_CHAT_RQ, meeting_id, pad_bytes("blocked", 8192)))
        b.send_pkt(struct.pack("<iii", DEF_MEETING_KICK_RQ, meeting_id, a.user_id))
        a.expect_no_pkt(0.25)

        a.send_pkt(struct.pack("<iiii", DEF_MEETING_MUTE_RQ, meeting_id, b.user_id, 0))
        a.expect_pkt(DEF_MEETING_MUTE_NOTIFY)
        b.expect_pkt(DEF_MEETING_MUTE_NOTIFY)
        b.send_pkt(struct.pack("<ii8192s", DEF_MEETING_CHAT_RQ, meeting_id, pad_bytes("unmuted ok", 8192)))
        a.expect_pkt(DEF_MEETING_CHAT_NOTIFY)
        b.expect_pkt(DEF_MEETING_CHAT_NOTIFY)
        ok("10. 会内聊天、禁言拦截、非主持人越权踢人拦截与解禁恢复")

        # 11. 媒体控制信令：VIDEO_STOP / IDR / NACK 100ms 去重
        a.send_pkt(struct.pack("<iii", DEF_MEETING_VIDEO_STOP_RQ, meeting_id, 0))
        vs = b.expect_pkt(DEF_MEETING_VIDEO_STOP_NOTIFY)
        _, vs_uid, vs_mid, vs_src = struct.unpack("<iiii", vs)
        assert vs_uid == a.user_id and vs_mid == meeting_id and vs_src == 0

        b.send_pkt(struct.pack("<iiii", DEF_MEETING_IDR_REQUEST, meeting_id, a.user_id, 0))
        idr = a.expect_pkt(DEF_MEETING_IDR_REQUEST)
        _, idr_mid, idr_target, idr_src = struct.unpack("<iiii", idr)
        assert idr_mid == meeting_id and idr_target == a.user_id and idr_src == 0

        nack_pkt = struct.pack("<iiIHH", DEF_MEETING_NACK_RQ, meeting_id, a_ssrcs[1], 10, 2)
        b.send_pkt(nack_pkt)
        b.send_pkt(nack_pkt)
        assert a.expect_pkt(DEF_MEETING_NACK_RQ) == nack_pkt
        a.expect_no_pkt(0.2)
        ok("11. 媒体控制信令 (VIDEO_STOP / IDR / NACK 100ms 去重)")

        # 12. 踢人 → 重入 → 主持人结束会议 → 已结束房间拒绝加入
        a.send_pkt(struct.pack("<iii", DEF_MEETING_KICK_RQ, meeting_id, b.user_id))
        exit_n = a.expect_pkt(DEF_MEETING_EXIT_NOTIFY)
        _, ex_mid, ex_uid, _, ex_end = struct.unpack("<iii30s2xi", exit_n)
        assert ex_mid == meeting_id and ex_uid == b.user_id and ex_end == 0
        kick_n = b.expect_pkt(DEF_MEETING_KICK_NOTIFY)
        assert struct.unpack("<ii", kick_n)[1] == meeting_id

        b.send_pkt(struct.pack("<ii5I", DEF_MEETING_JOIN_RQ, meeting_id, *b_ssrcs))
        assert struct.unpack("<iiii", b.expect_pkt(DEF_MEETING_JOIN_RS))[2] == MEETING_JOIN_SUCCESS
        b.drain(0.2)
        a.drain(0.2)

        a.send_pkt(struct.pack("<ii", DEF_MEETING_END_RQ, meeting_id))
        for cli in (a, b):
            end_n = cli.expect_pkt(DEF_MEETING_EXIT_NOTIFY)
            assert struct.unpack("<iii30s2xi", end_n)[4] == 1

        b.send_pkt(struct.pack("<ii5I", DEF_MEETING_JOIN_RQ, meeting_id, *b_ssrcs))
        assert struct.unpack("<iiii", b.expect_pkt(DEF_MEETING_JOIN_RS))[2] == MEETING_ENDED
        ok("12. 踢人、重入、主持人结束会议与已结束房间拦截 (=2)")

        # 13. 单人会议意外断线自动毁房
        a.send_pkt(struct.pack("<i5I", DEF_MEETING_CREATE_RQ, *a_ssrcs))
        _, solo_mid, solo_res = struct.unpack("<iii", a.expect_pkt(DEF_MEETING_CREATE_RS))
        assert solo_res == MEETING_CREATE_SUCCESS
        a.drain(0.1)
        a.close()
        time.sleep(0.2)

        b.send_pkt(struct.pack("<ii5I", DEF_MEETING_JOIN_RQ, solo_mid, *b_ssrcs))
        assert struct.unpack("<iiii", b.expect_pkt(DEF_MEETING_JOIN_RS))[2] == MEETING_ENDED
        ok("13. 单人会议意外断线自动毁房")

        print(f"\nALL {len(passed)}/13 PROTOCOL CHECKS PASSED!")
    finally:
        for sock in open_udp:
            try:
                sock.close()
            except OSError:
                pass
        for cli in open_clients:
            cli.close()


def main():
    parser = argparse.ArgumentParser(description="WeMeet Protocol v3 end-to-end test suite")
    parser.add_argument("--host", default="127.0.0.1", help="Server host (default: 127.0.0.1)")
    parser.add_argument("--tcp-port", type=int, default=8080, help="Server TCP port (default: 8080)")
    parser.add_argument("--udp-port", type=int, default=8081, help="Server UDP port (default: 8081)")
    args = parser.parse_args()

    try:
        run_all(args.host, args.tcp_port, args.udp_port)
    except Exception as exc:
        print(f"\n[FAIL] {exc}", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
