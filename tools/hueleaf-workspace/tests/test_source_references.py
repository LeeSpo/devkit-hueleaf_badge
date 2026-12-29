"""Catch file references that would be broken in a clean checkout."""
from pathlib import Path
import re
import subprocess
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[3]
MARKDOWN_LINK = re.compile(r"\]\(<?([^\s)>]+)")


def tracked(*patterns):
    return subprocess.check_output(["git", "-C", str(ROOT), "ls-files", "-z", "--", *patterns]).decode().split("\0")[:-1]


def test_local_markdown_links_resolve_to_tracked_files():
    files = set(map(Path, tracked()))
    known = files | {parent for path in files for parent in path.parents}
    broken = []
    for path in sorted(files):
        if path.suffix != ".md" or not (ROOT / path).is_file():
            continue
        fence = None
        for number, line in enumerate((ROOT / path).read_text(encoding="utf-8").splitlines(), 1):
            fence_delimiter = line.lstrip()[:3]
            if fence_delimiter in ("```", "~~~"):
                if fence is None:
                    fence = fence_delimiter
                elif fence == fence_delimiter:
                    fence = None
                continue
            if fence:
                continue
            for link in MARKDOWN_LINK.findall(line):
                if re.match(r"^(?:\w+:|/)", link):
                    continue
                target = unquote(link.split("#", 1)[0])
                if not target:
                    continue
                resolved = (ROOT / path.parent / target).resolve()
                if not resolved.is_relative_to(ROOT) or resolved.relative_to(ROOT) not in known or not resolved.exists():
                    broken.append(f"{path}:{number}: {target}")
    assert not broken, "\n".join(broken)


def test_local_workspace_data_is_untracked():
    private = tracked("local/", "backups/", ".agents/", "*.kicad_*", "*.bin.sha256",
                      ":(glob)**/hueleaf_backup_*.bin", ":(glob)**/hueleaf_remote_*.bin",
                      ":(glob)**/hueleaf_efuse_*.json", ":(glob)**/hueleaf_[0-9a-f]*_*.bin",
                      ":(glob)**/hueleaf_unknown_*.bin")
    assert len(private) == 0, "Keep device backups and private workspace files out of the repository"
