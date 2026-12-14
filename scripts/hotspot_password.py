#!/usr/bin/env python3
"""Compute a gateway's setup-hotspot SSID and password from its MAC (ADR 0020).

Must match the firmware (include/wifi_hotspot_cred.h):
  SSID     = "Xpredict_Gateway_" + upper-case hex of MAC bytes 5 and 6
  digest   = HMAC-SHA256(key, b"xiot-hotspot-v1" + the 6 MAC bytes)
  password = the first 60 bits of digest (big-endian bit order), 5 bits per
             character from ALPHABET, 12 characters, grouped XXXX-XXXX-XXXX

The MAC is the factory (eFuse base) MAC that the firmware prints at boot.
The key fingerprint (first 4 bytes of SHA-256(b"xiot-key-fp" + key), hex) is
printed by the build, by this script and in the unit's boot log: if they
differ, the unit was built with another key.

Usage:
  python scripts/hotspot_password.py 24:6F:28:12:34:56
  python scripts/hotspot_password.py --self-test
Key: GATEWAY_HOTSPOT_KEY_HEX or secrets/hotspot_key.txt (as the build).
"""
import hashlib
import hmac
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEY_FILE = os.path.join(ROOT, "secrets", "hotspot_key.txt")
SSID_PREFIX = "Xpredict_Gateway_"
CONTEXT = b"xiot-hotspot-v1"
ALPHABET = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"  # Crockford base32: no I, L, O, U

# Shared test vector with test/test_wifi_hotspot_cred (key = bytes 0x00..0x1f).
TEST_KEY = bytes(range(32))
TEST_MAC = bytes.fromhex("246F28123456")
TEST_SSID = "Xpredict_Gateway_3456"
TEST_PASSWORD = "4AVF-QN8Q-GNV8"


def derive(key, mac):
    ssid = SSID_PREFIX + "%02X%02X" % (mac[4], mac[5])
    digest = hmac.new(key, CONTEXT + mac, hashlib.sha256).digest()
    bits = int.from_bytes(digest[:8], "big") >> 4  # first 60 bits
    chars = []
    for i in range(12):
        chars.append(ALPHABET[(bits >> (55 - 5 * i)) & 0x1F])
    pw = "".join(chars)
    return ssid, pw[0:4] + "-" + pw[4:8] + "-" + pw[8:12]


def key_fingerprint(key):
    return hashlib.sha256(b"xiot-key-fp" + key).hexdigest()[:8].upper()


def load_key():
    key = os.environ.get("GATEWAY_HOTSPOT_KEY_HEX", "").strip()
    if not key:
        if not os.path.isfile(KEY_FILE):
            sys.exit("No key: " + KEY_FILE + " missing and GATEWAY_HOTSPOT_KEY_HEX not set")
        with open(KEY_FILE, encoding="utf-8-sig", errors="replace") as f:
            key = f.read().strip()
    if not re.fullmatch(r"[0-9a-fA-F]{64}", key):
        sys.exit("The key must be 64 hex characters")
    return bytes.fromhex(key)


def parse_mac(text):
    hexdigits = re.sub(r"[^0-9a-fA-F]", "", text)
    if len(hexdigits) != 12:
        sys.exit("MAC must have 6 bytes, e.g. 24:6F:28:12:34:56")
    return bytes.fromhex(hexdigits)


def main(argv):
    if len(argv) == 2 and argv[1] == "--self-test":
        ssid, pw = derive(TEST_KEY, TEST_MAC)
        print("test vector:", ssid, pw, "fingerprint", key_fingerprint(TEST_KEY))
        ok = ssid == TEST_SSID and pw == TEST_PASSWORD
        sys.exit(0 if ok else "self-test FAILED")
    if len(argv) != 2:
        sys.exit(__doc__)
    key = load_key()
    ssid, pw = derive(key, parse_mac(argv[1]))
    print("SSID:     " + ssid)
    print("Password: " + pw)
    print("Key fingerprint: " + key_fingerprint(key))


if __name__ == "__main__":
    main(sys.argv)
