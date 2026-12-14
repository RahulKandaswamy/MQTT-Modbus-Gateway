#!/usr/bin/env python3
"""Create the setup-hotspot secret key (ISS-020, ADR 0020).

Writes 32 random bytes as 64 hex characters to secrets/hotspot_key.txt
(gitignored). Refuses to overwrite an existing key: every unit flashed with a
key derives its hotspot password from it, so replacing the key changes the
password of every unit flashed afterwards and makes `hotspot_password.py`
compute wrong passwords for the units already installed.

Back the file up outside the repository (password manager, company vault).

Usage: python scripts/new_hotspot_key.py
"""
import os
import secrets
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
KEY_FILE = os.path.join(ROOT, "secrets", "hotspot_key.txt")


def main():
    if os.path.exists(KEY_FILE):
        sys.exit("Refusing to overwrite " + KEY_FILE + " (delete it yourself if you really "
                 "want a new key; installed units keep the old passwords).")
    os.makedirs(os.path.dirname(KEY_FILE), exist_ok=True)
    with open(KEY_FILE, "w", encoding="ascii", newline="\n") as f:
        f.write(secrets.token_hex(32) + "\n")
    print("Created " + KEY_FILE)
    print("Back it up outside the repository now: without it, lost hotspot passwords")
    print("can only be read from each unit's serial log.")


if __name__ == "__main__":
    main()
