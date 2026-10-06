from __future__ import annotations

import os
import unittest
from unittest.mock import patch

from test.weemeet_proto import lookup_server_ip


class WeMeetProtoConfigTest(unittest.TestCase):
    def test_canonical_server_override_wins(self) -> None:
        with patch.dict(os.environ, {
            "WEMEET_SRV": "203.0.113.7",
            "WEEMEET_SRV": "198.51.100.8",
        }, clear=False):
            self.assertEqual(lookup_server_ip(), "203.0.113.7")


if __name__ == "__main__":
    unittest.main()
