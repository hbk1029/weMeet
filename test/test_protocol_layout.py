import os
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(__file__))
import weemeet_proto as proto


class MeetingProtocolLayoutTest(unittest.TestCase):
    def test_register_request_includes_struct_tail_padding(self):
        packet = proto.pack_register_rq("name", "13800000000", "password")
        self.assertEqual(len(packet), 96)
        self.assertEqual(len(packet), proto.SIZES[proto.REGISTER_RQ])
        self.assertEqual(packet[94:96], b"\x00\x00")

    def test_rtcp_receiver_report_uses_rfc3550_offsets(self):
        packet = bytearray(32)
        packet[0] = 0x81
        packet[1] = 201
        struct.pack_into(">HII", packet, 2, 7, 0x01020304, 0x11223344)
        packet[12] = 64
        struct.pack_into(">I", packet, 20, 900)

        report_offset = 8
        self.assertEqual(packet[report_offset + 4], 64)
        self.assertEqual(struct.unpack_from(">I", packet, report_offset + 12)[0], 900)

    def test_create_request_has_five_ssrcs(self):
        values = (11, 12, 13, 14, 15)
        packet = proto.pack_meeting_create_rq(
            7, "creator", 8081, *values
        )
        self.assertEqual(len(packet), proto.SIZES[proto.MEETING_CREATE_RQ])
        self.assertEqual(struct.unpack_from("<H", packet, 38)[0], 8081)
        self.assertEqual(struct.unpack_from("<5I", packet, 40), values)

    def test_join_request_has_five_ssrcs(self):
        values = (21, 22, 23, 24, 25)
        packet = proto.pack_meeting_join_rq(
            8, "member", 99, 8081, *values
        )
        self.assertEqual(len(packet), proto.SIZES[proto.MEETING_JOIN_RQ])
        self.assertEqual(struct.unpack_from("<i", packet, 40)[0], 99)
        self.assertEqual(struct.unpack_from("<H", packet, 44)[0], 8081)
        self.assertEqual(struct.unpack_from("<5I", packet, 48), values)

    def test_join_notify_unpacks_five_ssrcs(self):
        packet = bytearray(proto.SIZES[proto.MEETING_JOIN_NOTIFY])
        struct.pack_into("<iii", packet, 0, proto.MEETING_JOIN_NOTIFY, 99, 8)
        packet[12:42] = proto._pad_str("member", 30)
        struct.pack_into("<iH", packet, 44, 0, 8081)
        struct.pack_into("<5I", packet, 52, 31, 32, 33, 34, 35)
        parsed = proto.unpack_meeting_join_notify(packet)
        self.assertEqual(parsed["ssrcAudio"], 31)
        self.assertEqual(parsed["ssrcCameraLow"], 32)
        self.assertEqual(parsed["ssrcCameraHigh"], 33)
        self.assertEqual(parsed["ssrcScreenLow"], 34)
        self.assertEqual(parsed["ssrcScreenHigh"], 35)

    def test_subscribe_request_matches_native_layout(self):
        packet = proto.pack_meeting_subscribe_rq(8, 99, [11, 12, 13])
        self.assertEqual(len(packet), proto.SIZES[proto.MEETING_SUBSCRIBE_RQ])
        self.assertEqual(struct.unpack_from("<4i", packet, 0),
                         (proto.MEETING_SUBSCRIBE_RQ, 8, 99, 3))
        self.assertEqual(struct.unpack_from("<3i", packet, 16), (11, 12, 13))
        self.assertEqual(packet[28:], bytes(28))
        full_packet = proto.pack_meeting_subscribe_rq(8, 99, range(10))
        self.assertEqual(len(full_packet), 56)
        with self.assertRaises(ValueError):
            proto.pack_meeting_subscribe_rq(8, 99, range(11))


if __name__ == "__main__":
    unittest.main()
