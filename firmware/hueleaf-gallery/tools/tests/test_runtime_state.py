import os
from pathlib import Path
import subprocess


def test_gallery_refuses_static_fatfs_buffers(tmp_path):
    root = Path(__file__).resolve().parents[2]
    (tmp_path / "sdkconfig.h").write_text("#define CONFIG_FATFS_USE_DYN_BUFFERS 0\n")
    result = subprocess.run([
        os.environ.get("CC", "cc"), "-std=gnu11", "-I", str(tmp_path),
        "-I", str(root / "test_host/proto_stubs"), "-I", str(root / "main"),
        "-c", str(root / "main/status_cache.c"), "-o", str(tmp_path / "bad.o"),
    ], capture_output=True, text=True)
    assert result.returncode != 0
    assert "requires dynamic FatFS buffers" in result.stderr
