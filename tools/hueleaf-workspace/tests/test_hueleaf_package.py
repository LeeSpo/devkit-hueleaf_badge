import importlib.util
import json
from pathlib import Path
import subprocess

import pytest

spec = importlib.util.spec_from_file_location("workspace_hueleaf", Path(__file__).resolve().parents[1] / "workspace.py")
workspace = importlib.util.module_from_spec(spec)
spec.loader.exec_module(workspace)


def info_for(tmp_path):
    build = tmp_path / "build"
    build.mkdir()
    (build / "build_provenance.json").write_text(json.dumps({"layout_id": "remote-v1"}))
    return {"build": build, "artifacts": tmp_path / "artifacts" / "v5.5.4", "project": tmp_path / "project"}


def test_remote_build_stages_package_without_rehashing_source(tmp_path, monkeypatch):
    info = info_for(tmp_path)
    info.update(kind="gallery", target="remote-v1", source=tmp_path)
    dest = info["artifacts"]
    dest.mkdir(parents=True)
    (dest / "manifest.json").write_text("old")
    candidate = info["project"] / "tools/build_candidate.py"
    for path in (candidate, candidate.with_name("remote_layout.py"), info["project"] / "sdkconfig.remote.defaults"):
        put(tmp_path, path.relative_to(tmp_path), "")

    def run(args):
        if args[1] == candidate:
            assert args[2:] == ["--remote", "--build-dir", info["build"]]
            return
        assert args[0] == candidate.with_name("package.sh")
        staged = Path(args[-1])
        assert not staged.exists()
        assert (dest / "manifest.json").read_text() == "old"
        staged.mkdir()
        (staged / "manifest.json").write_text("new")

    monkeypatch.setenv("IDF_PYTHON_ENV_PATH", str(tmp_path / "venv"))
    monkeypatch.setattr(workspace, "run", run)
    monkeypatch.setattr(workspace, "fingerprint", lambda source: pytest.fail("remote packaging hashes its own source"))
    workspace.build(info)
    assert (dest / "manifest.json").read_text() == "new"
    previous = list(dest.parent.glob("v5.5.4.previous-*"))
    assert len(previous) == 1 and (previous[0] / "manifest.json").read_text() == "old"
    assert not list(dest.parent.glob(".v5.5.4-package-*"))


def test_remote_packaging_failure_keeps_previous_package(tmp_path, monkeypatch):
    info = info_for(tmp_path)
    dest = info["artifacts"]
    dest.mkdir(parents=True)
    (dest / "manifest.json").write_text("old")
    def fail(args):
        staged = Path(args[-1])
        staged.mkdir()
        (staged / "partial").write_text("incomplete")
        raise subprocess.CalledProcessError(1, args)
    monkeypatch.setattr(workspace, "run", fail)
    with pytest.raises(subprocess.CalledProcessError):
        workspace.package_remote(info)
    assert (dest / "manifest.json").read_text() == "old"
    assert not list(dest.parent.glob(".v5.5.4-package-*"))
    assert not list(dest.parent.glob("v5.5.4.previous-*"))


def test_target_defaults_to_current_development_layout(monkeypatch):
    monkeypatch.delenv("HUELEAF_REMOTE", raising=False)
    monkeypatch.setattr(workspace, "remote_supported", lambda info: True)
    assert workspace.remote_build({"branch": "dev"})
    assert workspace.remote_build({"branch": "remote-control"})
    monkeypatch.setenv("HUELEAF_REMOTE", "0")
    assert not workspace.remote_build({"branch": "dev"})
    monkeypatch.setenv("HUELEAF_REMOTE", "1")
    assert workspace.remote_build({"branch": "dev"})
    monkeypatch.delenv("HUELEAF_REMOTE")
    monkeypatch.setattr(workspace, "remote_supported", lambda info: False)
    assert not workspace.remote_build({"branch": "dev"})


def make_previous(dest, count):
    import os
    names = []
    for index in range(count):
        path = dest.parent / f"{dest.name}.previous-{index:032d}"
        path.mkdir()
        (path / "manifest.json").write_text(str(index))
        os.utime(path, (1_000_000 + index, 1_000_000 + index))
        names.append(path.name)
    return names


def test_only_the_newest_previous_packages_are_kept(tmp_path, monkeypatch):
    info = info_for(tmp_path)
    dest = info["artifacts"]
    dest.mkdir(parents=True)
    (dest / "manifest.json").write_text("old")
    names = make_previous(dest, 5)
    def package(args):
        staged = Path(args[-1])
        staged.mkdir()
        (staged / "manifest.json").write_text("new")
    monkeypatch.setattr(workspace, "run", package)
    workspace.package_remote(info)
    kept = sorted(p.name for p in dest.parent.glob("v5.5.4.previous-*"))
    # the package that was just superseded plus the newest older one
    assert len(kept) == workspace.KEEP_PREVIOUS_PACKAGES == 2
    assert names[-1] in kept
    assert any((p / "manifest.json").read_text() == "old" for p in dest.parent.glob("v5.5.4.previous-*"))
    assert (dest / "manifest.json").read_text() == "new"


def git_repo(tmp_path):
    subprocess.run(["git", "-C", str(tmp_path), "init", "-q"], check=True)
    return tmp_path


def put(root, name, text):
    path = root / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text)


def test_fingerprint_ignores_unrelated_files(tmp_path):
    root = git_repo(tmp_path)
    project = "firmware/hueleaf-gallery"
    put(root, project + "/CMakeLists.txt", "project")
    put(root, project + "/main/main.c", "int x;")
    put(root, "README.md", "doc v1")
    base = workspace.fingerprint(root)
    put(root, "README.md", "doc v2")
    assert workspace.fingerprint(root) == base
    put(root, project + "/main/main.c", "int y;")
    assert workspace.fingerprint(root) != base


def test_port_check_only_rejects_known_non_serial_devices(tmp_path, monkeypatch):
    monkeypatch.setattr(workspace.stat, "S_ISCHR", lambda mode: True)
    for name in ("cu.usbmodem1101", "cu.wchusbserial1410", "cu.SLAB_USBtoUART", "ttyACM0"):
        (tmp_path / name).touch()
        workspace.check_port(str(tmp_path / name))
    for name in ("cu.Bluetooth-Incoming-Port", "cu.debug-console"):
        (tmp_path / name).touch()
        with pytest.raises(RuntimeError, match="不是 USB 串口"):
            workspace.check_port(str(tmp_path / name))
    with pytest.raises(RuntimeError, match="实际设备串口"):
        workspace.check_port(str(tmp_path / "missing"))
    monkeypatch.setattr(workspace.stat, "S_ISCHR", lambda mode: False)
    with pytest.raises(RuntimeError, match="实际设备串口"):
        workspace.check_port(str(tmp_path / "ttyACM0"))


def test_device_args_accept_one_port_and_at_most_one_backup_flag():
    assert workspace.device_args(["/dev/cu.x"]) == ("/dev/cu.x", [])
    assert workspace.device_args(["/dev/cu.x", "--skip-backup"]) == ("/dev/cu.x", ["--skip-backup"])
    assert workspace.device_args(["--force-backup", "/dev/cu.x"]) == ("/dev/cu.x", ["--force-backup"])
    for bad in ([], ["a", "b"], ["a", "--bogus"], ["a", "--skip-backup", "--force-backup"]):
        with pytest.raises(RuntimeError, match="用法"):
            workspace.device_args(bad)


def install_info(tmp_path, layout_id):
    info = info_for(tmp_path)
    info["kind"] = "gallery"
    (info["artifacts"] / "install").mkdir(parents=True)
    return info, {"layout_id": layout_id} if layout_id else {}


def run_hardware(tmp_path, monkeypatch, layout_id, flags=(), command="install"):
    info, record = install_info(tmp_path, layout_id)
    calls = []
    monkeypatch.setattr(workspace, "checked_manifest", lambda info: record)
    monkeypatch.setattr(workspace, "check_port", lambda port: None)
    monkeypatch.setattr(workspace, "run", lambda args, **kw: calls.append([str(a) for a in args]))
    monkeypatch.setenv("IDF_PYTHON_ENV_PATH", str(tmp_path / "python"))
    monkeypatch.delenv("HUELEAF_MIGRATE_REPLACE_STOCK", raising=False)
    workspace.hardware(info, command, "/dev/cu.usbmodem1", flags)
    return calls


def test_remote_install_reads_efuse_once_inside_the_installer(tmp_path, monkeypatch):
    calls = run_hardware(tmp_path, monkeypatch, "remote-v1", ["--skip-backup"])
    assert len(calls) == 1 and "espefuse" not in " ".join(calls[0])
    assert calls[0][-1] == "--skip-backup" and "/dev/cu.usbmodem1" in calls[0]


def test_remote_preflight_forwards_flags_and_preflight_only(tmp_path, monkeypatch):
    calls = run_hardware(tmp_path, monkeypatch, "remote-v1", ["--force-backup"], command="preflight")
    assert "--force-backup" in calls[0] and "--preflight-only" in calls[0]



