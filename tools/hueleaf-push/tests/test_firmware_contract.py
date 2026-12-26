"""Compatibility checks for the independently shipped firmware and clients."""
from pathlib import Path
import re
import subprocess
import sys
from uuid import UUID

TOOLS = Path(__file__).resolve().parents[1]
REPO = TOOLS.parents[1]
FIRMWARE = REPO / "firmware/hueleaf-gallery"
sys.path.insert(0, str(TOOLS))

import hlble
import hlformat
import hlpicker


def test_remote_v1_gatt_uuids(tmp_path):
    probe = tmp_path / "remote-uuids"
    subprocess.run([
        "cc", "-std=c11", "-Wall", "-Werror", "-x", "c",
        "-I", str(FIRMWARE / "main"), "-I", str(FIRMWARE / "test_host/remote_stubs"),
        "-", "-o", str(probe),
    ], check=True, input=b"""
#include <stdio.h>
#include "ble_remote.h"

int main(void)
{
    const uint8_t uuids[][16] = {
        {REMOTE_UUID_BYTES(REMOTE_SERVICE_ID)},
        {REMOTE_UUID_BYTES(REMOTE_RX_ID)},
        {REMOTE_UUID_BYTES(REMOTE_TX_ID)},
        {REMOTE_UUID_BYTES(REMOTE_CHALLENGE_ID)},
    };
    return fwrite(uuids, sizeof(uuids), 1, stdout) != 1;
}
""")
    wire = subprocess.check_output([str(probe)])
    android = REPO / "android/hueleaf-remote/app/src/main/java/com/hueleaf/remote/RemoteClient.kt"
    template = re.search(r'fun uuid\(n: Int\).*UUID\.fromString\("([^"]+)"\)', android.read_text())
    assert template is not None, "Android's advertised GATT UUIDs must be checked"
    for i, host in enumerate((hlble.SERVICE, hlble.RX, hlble.TX, hlble.CHALLENGE), 1):
        expected = UUID(f"8f51000{i}-6c8f-4d84-9af8-6e1f9000a001")
        assert UUID(bytes=wire[(i - 1) * 16:i * 16][::-1]) == expected
        assert UUID(host) == expected
        assert UUID(template[1].replace("$n", str(i))) == expected


def test_picker_preview_geometry_matches_firmware():
    source = (FIRMWARE / "main/gallery_layout.h").read_text()
    constants = {name: int(value) for name, value in
                 re.findall(r"^#define (PK_\w+)\s+(\d+)$", source, re.MULTILINE)}
    for name in ("PK_ROWS", "PK_ROW_H", "PK_Y0", "PK_NUM_RIGHT", "PK_LABEL_X"):
        assert constants[name] == getattr(hlpicker, name), name

    assert hlpicker.PK_LABEL_X + hlpicker.LABEL_W <= hlformat.WIDTH
    assert 0 < hlpicker.LABEL_H <= hlpicker.PK_ROW_H - 2
    limit = re.search(r"^#define PK_LABEL_MAX\s+\(5 \+ 255 \+ 4 \+ (\d+) \* (\d+)\)$",
                      source, re.MULTILINE)
    assert limit is not None, "Check the storage limit against the host label format"
    assert hlpicker.LABEL_MAX_BYTES == 9 + 255 + int(limit[1]) * int(limit[2])
