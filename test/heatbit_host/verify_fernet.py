#!/usr/bin/env python3
"""Checks the C Fernet tokens with the reference implementation (cryptography).

Each input line: <uuid> <worker_id> <token> <timestamp>. Only fake test
identities are used. The key is the UUID's 32 hex characters (ASCII), which
is what both the published Heatbit client and stock v0.0.38 use.
"""
import base64
import sys

from cryptography.fernet import Fernet


def main(path: str) -> int:
    failures = 0
    count = 0
    with open(path, encoding="ascii") as f:
        for line in f:
            uuid, worker_id, token, ts = line.split()
            key = base64.urlsafe_b64encode(uuid.replace("-", "").lower().encode())
            fernet = Fernet(key)
            plain = fernet.decrypt(token.encode())  # no ttl: timestamp is uptime
            got_ts = fernet.extract_timestamp(token.encode())
            count += 1
            if plain.decode() != worker_id or got_ts != int(ts):
                failures += 1
                print(f"FAIL token {count}: plaintext/timestamp mismatch")
            # Round trip the other way: a Python token must have the same layout.
            ref = fernet.encrypt_at_time(worker_id.encode(), int(ts))
            if len(ref) != len(token) or ref[:12] != token.encode()[:12]:
                failures += 1
                print(f"FAIL token {count}: layout differs from reference")
    print(f"fernet cross-check: {count} tokens, {failures} failures")
    return 1 if failures or count == 0 else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
