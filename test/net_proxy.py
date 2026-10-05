"""TCP proxy with configurable packet loss and delay for weak-network testing.

Usage:
  python net_proxy.py --loss 5 --delay 200   # 5% loss, 200ms one-way delay
  python net_proxy.py --loss 10 --delay 400  # 10% loss, 400ms delay

Then set WEEMEET_SRV=127.0.0.1 to route stress tests through the proxy.
"""

import socket
import time
import random
import threading
import argparse
import struct
import os


class LossyProxy:
    """Bi-directional TCP proxy with configurable loss rate and delay."""

    def __init__(self, listen_port, target_ip, target_port, loss_pct=0, delay_ms=0):
        self.listen_port = listen_port
        self.target_ip = target_ip
        self.target_port = target_port
        self.loss_pct = loss_pct
        self.delay_ms = delay_ms
        self.running = True

    def start(self):
        """Start proxy server."""
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("127.0.0.1", self.listen_port))
        self.server.listen(50)
        self.server.settimeout(1.0)
        print(f"Proxy listening on 127.0.0.1:{self.listen_port} -> "
              f"{self.target_ip}:{self.target_port}")
        print(f"  loss={self.loss_pct}%, delay={self.delay_ms}ms")
        print("  Set WEEMEET_SRV=127.0.0.1 to route through proxy")

        while self.running:
            try:
                client_sock, addr = self.server.accept()
                t = threading.Thread(target=self.handle_client, args=(client_sock,))
                t.daemon = True
                t.start()
            except socket.timeout:
                continue
            except OSError:
                break

    def handle_client(self, client):
        """Proxy between client and target."""
        target = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        target.settimeout(10)
        try:
            target.connect((self.target_ip, self.target_port))
        except OSError:
            client.close()
            return

        # Start bi-directional forwarding
        t1 = threading.Thread(target=self.pipe, args=(client, target, "C->S"))
        t2 = threading.Thread(target=self.pipe, args=(target, client, "S->C"))
        t1.daemon = True
        t2.daemon = True
        t1.start()
        t2.start()
        t1.join()
        t2.join()

        try:
            client.close()
        except Exception:
            pass
        try:
            target.close()
        except Exception:
            pass

    def pipe(self, src, dst, label):
        """Forward data from src to dst with loss and delay."""
        while self.running:
            try:
                # Read length prefix (4 bytes)
                header = self._recv_exact(src, 4)
                if header is None:
                    break
                pack_len = struct.unpack("<i", header)[0]
                if pack_len <= 0 or pack_len > 100 * 1024 * 1024:
                    break

                # Read payload
                payload = self._recv_exact(src, pack_len)
                if payload is None:
                    break

                # Apply loss
                if self.loss_pct > 0 and random.random() * 100 < self.loss_pct:
                    continue  # drop this packet

                full_pkt = header + payload

                # Apply delay
                if self.delay_ms > 0:
                    time.sleep(self.delay_ms / 1000.0)

                # Forward
                try:
                    dst.sendall(full_pkt)
                except OSError:
                    break
            except Exception:
                break

    def _recv_exact(self, sock, n):
        """Receive exactly n bytes."""
        buf = bytearray()
        while len(buf) < n:
            try:
                chunk = sock.recv(n - len(buf))
                if not chunk:
                    return None
                buf.extend(chunk)
            except socket.timeout:
                return None
            except OSError:
                return None
        return bytes(buf)

    def stop(self):
        self.running = False
        try:
            self.server.close()
        except Exception:
            pass


def main():
    parser = argparse.ArgumentParser(description="TCP weak-network proxy for WeMeet")
    parser.add_argument("--loss", type=float, default=0, help="Packet loss percentage")
    parser.add_argument("--delay", type=int, default=0, help="One-way delay in ms")
    parser.add_argument("--port", type=int, default=8080, help="Local listen port")
    parser.add_argument("--target-ip", default=os.environ.get("WEMEET_SRV", "192.168.0.103"), help="Target server IP")
    parser.add_argument("--target-port", type=int, default=int(os.environ.get("WEMEET_TCP_PORT", "8080")), help="Target server port")
    args = parser.parse_args()

    proxy = LossyProxy(args.port, args.target_ip, args.target_port,
                       args.loss, args.delay)
    try:
        proxy.start()
    except KeyboardInterrupt:
        proxy.stop()


if __name__ == "__main__":
    main()
