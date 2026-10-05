"""UDP RTP flood tool for WeMeet server stress testing.

Sends RTP packets directly to server UDP port 8081.
Tests: SSRC NOT FOUND path, forwarding throughput, and saturation point.

Usage:
  python udp_flood.py --rate 1000 --duration 10              # 1000 pps for 10s (random SSRC)
  python udp_flood.py --rate 5000 --duration 30 --payload 80 # 5000 pps, 80B Opus payload
  python udp_flood.py --rate 5000 --duration 10 --ssrc 12345 # registered SSRC (forwarding test)
  python udp_flood.py --sweep 1000,5000,10000,50000          # rate sweep
"""

import socket
import struct
import time
import sys
import argparse
import random
import os


def build_rtp_packet(pt, seq, timestamp, ssrc, payload=b''):
    """Build a 12-byte RTP header + payload (all multi-byte BE)."""
    header = bytearray(12)
    header[0] = 0x80  # V=2, P=0, X=0, CC=0
    header[1] = pt & 0x7F
    # seq (big-endian, unsigned short)
    header[2] = (seq >> 8) & 0xFF
    header[3] = seq & 0xFF
    # timestamp (big-endian, unsigned int)
    header[4] = (timestamp >> 24) & 0xFF
    header[5] = (timestamp >> 16) & 0xFF
    header[6] = (timestamp >> 8) & 0xFF
    header[7] = timestamp & 0xFF
    # ssrc (big-endian, unsigned int)
    header[8] = (ssrc >> 24) & 0xFF
    header[9] = (ssrc >> 16) & 0xFF
    header[10] = (ssrc >> 8) & 0xFF
    header[11] = ssrc & 0xFF
    return bytes(header) + payload


def flood(args):
    """Send RTP packets at specified rate."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    sock.settimeout(0.5)

    server_addr = (args.ip, args.port)
    pt = args.pt
    payload = b'\x00' * args.payload
    ssrc = args.ssrc if args.ssrc > 0 else random.randint(1, 0x3FFFFFFF)
    if args.ssrc == 0:
        print(f"Using random SSRC: {ssrc} (NOT FOUND path)")
    else:
        print(f"Using fixed SSRC: {ssrc}")

    seq = random.randint(0, 65535)
    ts = random.randint(0, 0xFFFFFFFF)
    interval = 1.0 / args.rate if args.rate > 0 else 0

    print(f"Sending: {args.rate} pps, {args.payload}B payload, PT={pt}, "
          f"duration={args.duration}s, total={(args.rate * args.duration)} packets")
    print(f"Target: {args.ip}:{args.port}")

    sent = 0
    errors = 0
    t0 = time.time()
    next_tick = t0

    try:
        while time.time() - t0 < args.duration:
            pkt = build_rtp_packet(pt, seq, ts, ssrc, payload)
            try:
                sock.sendto(pkt, server_addr)
                sent += 1
            except OSError as e:
                errors += 1
                if errors <= 3:
                    print(f"  sendto error: {e}")

            seq = (seq + 1) & 0xFFFF
            ts += 960  # 48kHz audio clock, 20ms per frame

            if interval > 0:
                next_tick += interval
                now = time.time()
                if next_tick > now:
                    time.sleep(next_tick - now)
                else:
                    # Falling behind, reset
                    next_tick = now + interval
    except KeyboardInterrupt:
        print("\nInterrupted")

    elapsed = time.time() - t0
    actual_rate = sent / elapsed if elapsed > 0 else 0
    print(f"\nResults: sent={sent}, errors={errors}, "
          f"elapsed={elapsed:.2f}s, actual_rate={actual_rate:.0f} pps")

    sock.close()
    return sent, errors, elapsed


def sweep(args):
    """Run a rate sweep and report results."""
    rates = [int(r) for r in args.sweep.split(",")]
    print(f"Rate sweep: {rates} pps, {args.duration}s per rate")
    print(f"{'Rate':>10s} {'Sent':>8s} {'Errors':>8s} {'Actual':>10s} {'Loss%':>8s}")
    print("-" * 50)

    for rate in rates:
        args.rate = rate
        sent, errors, elapsed = flood(args)
        actual = sent / elapsed if elapsed > 0 else 0
        loss = 100 * errors / sent if sent > 0 else 0
        print(f"{rate:>10d} {sent:>8d} {errors:>8d} {actual:>10.0f} {loss:>8.1f}")


def main():
    parser = argparse.ArgumentParser(description="WeMeet UDP RTP flood tool")
    parser.add_argument("--rate", type=int, default=1000, help="Packets per second")
    parser.add_argument("--duration", type=int, default=10, help="Test duration in seconds")
    parser.add_argument("--payload", type=int, default=80, help="Payload size (bytes)")
    parser.add_argument("--pt", type=int, default=96, help="RTP payload type")
    parser.add_argument("--ssrc", type=int, default=0, help="SSRC (0=random)")
    parser.add_argument("--ip", default=os.environ.get("WEMEET_SRV", "192.168.0.103"), help="Server IP")
    parser.add_argument("--port", type=int, default=int(os.environ.get("WEMEET_UDP_PORT", "8081")), help="Server UDP port")
    parser.add_argument("--sweep", default=None, help="Comma-separated rates for sweep")
    args = parser.parse_args()

    if args.sweep:
        sweep(args)
    else:
        flood(args)


if __name__ == "__main__":
    main()
