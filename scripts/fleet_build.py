#!/usr/bin/env python3
"""Build and validate the four CrossPoint development firmware profiles."""

import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import configparser
from contextlib import contextmanager
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from time import monotonic

from fleet_artifacts import BOARDS, inspect_artifact


ROOT = Path(__file__).resolve().parents[1]


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args], text=True).strip()


def export(repo, commit, destination):
    with tempfile.TemporaryFile() as archive:
        subprocess.run(["git", "-C", repo, "archive", commit], stdout=archive, check=True)
        archive.seek(0)
        subprocess.run(["tar", "-xf", "-", "-C", destination], stdin=archive, check=True)
    # Resolve gitlinks from the commit, even when a submodule has local changes.
    entries = subprocess.check_output(["git", "-C", repo, "ls-tree", "-rz", commit])
    for entry in entries.split(b"\0"):
        if entry.startswith(b"160000 commit "):
            meta, path = entry.split(b"\t", 1)
            path = Path(os.fsdecode(path))
            if not (repo / path / ".git").exists():
                raise ValueError(f"Initialize the pinned SDK submodule at {repo / path}")
            export(repo / path, meta.split()[2].decode("ascii"), destination / path)


@contextmanager
def lock(cache):
    with (cache / "fleet.lock").open("a") as stream:
        try:
            fcntl.flock(stream, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError as error:
            raise ValueError(f"A build already owns {cache}") from error
        yield


def copy_core(seed, core):
    with tempfile.TemporaryDirectory(dir=core.parent) as temporary:
        clone = Path(temporary) / "core"
        if sys.platform == "darwin":
            subprocess.run(["cp", "-cR", seed, clone], check=True)
        else:
            shutil.copytree(seed, clone, symlinks=True)
        clone.rename(core)


def write_atomic(path, content):
    temporary = path.with_suffix(".tmp")
    temporary.write_text(content)
    temporary.replace(path)


def inspect_build_version(firmware, version, short_commit):
    version = f"{version}-dev-detached-{short_commit}"
    marker = f"CrossPoint-ESP32-{version}\0".encode("ascii")
    if marker not in firmware:
        raise ValueError(f"Application is missing the expected embedded version {version}")


def build_board(name, jobs, cache, seed, pio, source, paths, commit, objects):
    began = monotonic()
    board = BOARDS[name]
    work = cache / name
    work.mkdir(exist_ok=True)
    core = work / "core"
    if not core.is_dir():
        copy_core(seed, core)
    project = work / "project"
    project.mkdir(exist_ok=True)
    # Keep generated SDK scaffolding across builds. Only source paths in the
    # previous snapshot should be deleted when a later commit removes them.
    previous = work / "source"
    old_paths = set(previous.read_text().split("\0")) if previous.exists() else set()
    if old_paths != paths:
        # Record both sets before copying so retrying another commit after an
        # interruption also removes files from the incomplete snapshot.
        write_atomic(previous, "\0".join(sorted(old_paths | paths)))
        for path in old_paths - paths:
            target = project / path
            if target.is_symlink() or target.is_file():
                target.unlink()
    subprocess.run(["rsync", "-rlpc", str(source) + "/", project], check=True)
    if old_paths != paths:
        write_atomic(previous, "\0".join(sorted(paths)))
    git_dir = project / ".git"
    if not (git_dir / "objects/info").is_dir():
        subprocess.run(["git", "init", "-q", project], check=True)
    write_atomic(git_dir / "objects/info/alternates", str(objects) + "\n")
    write_atomic(git_dir / "HEAD", commit + "\n")
    out = work / "build"
    log = work / "build.log"
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PLATFORMIO_", "GIT_"))}
    env.update(
        PLATFORMIO_CORE_DIR=str(core),
        PLATFORMIO_BUILD_DIR=str(out),
        PLATFORMIO_BUILD_CACHE_DIR=str(work / "objects"),
        # Several upstream dependency patch scripts require this exact location.
        PLATFORMIO_LIBDEPS_DIR=str(project / ".pio" / "libdeps"),
        CMAKE_BUILD_PARALLEL_LEVEL=str(jobs),
    )
    config = configparser.ConfigParser()
    config.read(project / "platformio.ini", encoding="utf-8")
    short_commit = subprocess.check_output(
        ["git", "rev-parse", "--short", "HEAD"], cwd=project, env=env, text=True,
    ).strip()
    with log.open("w") as stream:
        result = subprocess.run(
            [pio, "run", "-e", board.env, "-j", str(jobs)],
            cwd=project, env=env, stdout=stream, stderr=subprocess.STDOUT,
        )
    if result.returncode:
        raise ValueError(f"PlatformIO exited {result.returncode}. See {log}")
    firmware = (out / board.env / "firmware.bin").read_bytes()
    partitions = (out / board.env / "partitions.bin").read_bytes()
    inspect_artifact(name, firmware, partitions)
    inspect_build_version(firmware, config.get("crosspoint", "version"), short_commit)
    return (firmware, partitions), monotonic() - began


def publish(output, commit, artifacts):
    manifest = {"commit": commit, "boards": {}}
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output.parent) as temporary:
        bundle = Path(temporary) / "bundle"
        bundle.mkdir()
        for name, (firmware, partitions) in sorted(artifacts.items()):
            target = bundle / name
            target.mkdir()
            (target / "firmware.bin").write_bytes(firmware)
            (target / "partitions.bin").write_bytes(partitions)
            manifest["boards"][name] = {
                "firmware": hashlib.sha256(firmware).hexdigest(),
                "partitions": hashlib.sha256(partitions).hexdigest(),
            }
        (bundle / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
        if os.path.lexists(output):
            raise FileExistsError(output)
        bundle.rename(output)


def build(args):
    if args.jobs < len(BOARDS):
        raise ValueError(f"--jobs must be at least {len(BOARDS)}")
    seed = args.core.resolve()
    if not (seed / "packages").is_dir():
        raise ValueError("Provide a prepared PlatformIO core using --core")
    cache = args.cache.resolve()
    if cache.is_relative_to(ROOT) or cache.is_relative_to(seed) or seed.is_relative_to(cache):
        raise ValueError("Keep the cache separate from the worktree and PlatformIO seed")
    output = args.output.parent.resolve() / args.output.name
    if output.is_relative_to(cache) or output.is_relative_to(seed):
        raise ValueError("Keep the bundle separate from the cache and PlatformIO seed")
    if os.path.lexists(output):
        raise FileExistsError(output)
    pio = shutil.which(args.pio)
    if pio is None:
        raise ValueError("PlatformIO executable was not found")
    pio = os.path.abspath(pio)
    commit = git(ROOT, "rev-parse", "--verify", "--end-of-options", args.commit + "^{commit}")
    objects = Path(git(ROOT, "rev-parse", "--path-format=absolute", "--git-path", "objects"))
    began = monotonic()
    cache.mkdir(parents=True, exist_ok=True)
    with lock(cache), tempfile.TemporaryDirectory(dir=cache) as temporary:
        seed_record = cache / "seed.json"
        seed_inputs = {"core": str(seed), "pio": pio}
        if seed_record.exists():
            if json.loads(seed_record.read_text()) != seed_inputs:
                raise ValueError("Use a separate build cache for a different PlatformIO seed or executable")
        else:
            write_atomic(seed_record, json.dumps(seed_inputs) + "\n")
        source = Path(temporary)
        export(ROOT, commit, source)
        paths = {str(path.relative_to(source)) for path in source.rglob("*")
                 if path.is_file() or path.is_symlink()}
        jobs, remainder = divmod(args.jobs, len(BOARDS))
        artifacts = {}
        with ThreadPoolExecutor(max_workers=len(BOARDS)) as pool:
            pending = {
                pool.submit(build_board, name, jobs + (index < remainder), cache,
                            seed, pio, source, paths, commit, objects): name
                for index, name in enumerate(BOARDS)
            }
            for future in as_completed(pending):
                name = pending[future]
                try:
                    artifacts[name], seconds = future.result()
                    print(f"{name}: validated ({seconds:.1f}s)", flush=True)
                except (OSError, ValueError, configparser.Error, subprocess.SubprocessError) as error:
                    print(f"{name}: build failed: {error}", file=sys.stderr, flush=True)
        if set(artifacts) != set(BOARDS):
            return 1
        publish(output, commit, artifacts)
    print(f"{commit}: four board builds validated in {monotonic() - began:.1f}s. Bundle: {output}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--commit", default="HEAD", help="Git commit to build (default: HEAD)")
    parser.add_argument("--core", type=Path, required=True, help="prepared PlatformIO core to copy")
    parser.add_argument("--cache", type=Path, required=True, help="external directory for warm per-board builds")
    parser.add_argument("--output", type=Path, required=True, help="new directory for the validated bundle")
    parser.add_argument("--pio", default="pio", help="PlatformIO executable")
    parser.add_argument("--jobs", type=int, default=max(len(BOARDS), os.cpu_count() or 1),
                        help="total compile slots for the four boards")
    try:
        return build(parser.parse_args())
    except KeyboardInterrupt:
        return 130
    except (OSError, ValueError, configparser.Error, subprocess.SubprocessError) as error:
        print(f"Build failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
