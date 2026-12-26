from pathlib import Path
import shutil
import subprocess

import pytest


def test_browser_conversion_upload_and_display_state():
    node = shutil.which("node")
    if not node:
        pytest.skip("Node.js is required for the asynchronous browser-state regression")
    script = Path(__file__).with_name("gui_conversion_state.js")
    subprocess.run([node, "--experimental-vm-modules", str(script)], check=True, timeout=30)
