"""Synthetic backups shared by the two installation layouts."""
import hashlib
import os
import time

from hl_preflight import BACKUP_REUSE_HOURS, FLASH_SIZE

# Locally administered test addresses only. Never copy a device ID from a log.
MAC_TEXT = "02:00:00:00:00:01"
MAC = MAC_TEXT.replace(":", "")
OTHER_MAC = "020000000002"


def write_backup(directory, kind, case="valid"):
    mac = OTHER_MAC if case == "other-chip" else MAC
    path = directory / f"hueleaf_{kind}_{mac}_20260101-000000_x.bin"
    data = bytes(16 if case == "short" else FLASH_SIZE)
    path.write_bytes(data)
    if case != "no-sidecar":
        digest = hashlib.sha256(data).hexdigest()
        path.with_suffix(".bin.sha256").write_text(f"{digest}  {path.name}\n")
    if case == "corrupt":
        with path.open("r+b") as stream:
            stream.write(b"\x01")
    if case == "stale":
        old = time.time() - (BACKUP_REUSE_HOURS + 1) * 3600
        os.utime(path, (old, old))
    return path
