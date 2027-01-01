"""Write heavily to an ext4 disk with Ext4Windows and let Linux's own checker judge it.

Usage, on Windows:
  python scripts/check_writes.py <folder of ext4w_test.exe> <source> <device>
         [--linux "wsl -d Ubuntu --"] [--seed N] [--rounds N] [--ops N] [--manifest FILE]

<source> is what ext4w mounts: an image file or a partition such as disk1:1.
<device> is the same disk as mkfs.ext4 and e2fsck see it. EVERYTHING ON IT IS
ERASED. --linux is what to put in front of those two programs.

Usage, on Linux, with the same disk mounted by the real ext4 driver:
  python3 scripts/check_writes.py --compare <manifest> <folder>

It keeps a list of what every file must contain and compares all of them:
- after many random changes and a normal unmount;
- after filling a folder with thousands of names, and the whole disk;
- after killing the app in the middle of writing. Half of the times Linux
  repairs the disk, half of the times the app does.
e2fsck must find nothing wrong, files that were not being changed must be
intact, and so must new files whose program asked Windows to save them.
"""

import argparse
import hashlib
import json
import os
import random
import shlex
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

NAMES = ["a", "relatório", "文件", "with space", "x" * 120, ".hidden", "UPPER", "photo.jpeg"]
failures = []


def fail(text):
    failures.append(text)
    print("  FAILED:", text, flush=True)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def compare(root, expected):
    """Differences between a folder and {"path": sha256, or None for a folder}."""
    found = {}
    wrong = []
    for folder, folders, files in os.walk(root, onerror=lambda e: wrong.append(f"cannot list: {e}")):
        for name in folders + files:
            path = Path(folder, name)
            key = path.relative_to(root).as_posix()
            if key == "lost+found":
                folders.remove(name)
                continue
            try:
                if name in folders:
                    found[key] = None
                else:
                    with open(path, "rb") as file:
                        found[key] = hashlib.file_digest(file, "sha256").hexdigest() \
                            if hasattr(hashlib, "file_digest") else sha(file.read())
            except OSError as error:
                found[key] = str(error)
    wrong += [f"missing: {k}" for k in expected if k not in found]
    wrong += [f"unexpected: {k}" for k in found if k not in expected]
    wrong += [f"different: {k}" for k in expected if k in found and found[k] != expected[k]]
    return wrong


def difference(old, new):
    """Which 4 KB blocks of a file changed, and how."""
    blocks = [i for i in range(0, max(len(old), len(new)), 4096) if old[i:i + 4096] != new[i:i + 4096]]
    first = new[blocks[0]:blocks[0] + 4096]
    return (f"{len(old)} bytes, now {len(new)}; blocks {[b // 4096 for b in blocks[:8]]} of "
            f"{(len(old) + 4095) // 4096} differ ({len(blocks)}), the first "
            f"{'is all zeros' if not any(first) else 'starts with ' + first[:24].hex()}")


class Model:
    """Makes random changes under a folder and remembers the result."""

    def __init__(self, root, rng, prefix=""):
        self.root, self.rng, self.prefix = Path(root), rng, prefix
        self.files = {}         # path: content
        self.folders = {""}
        self.saved = {}         # path: content, after FlushFileBuffers
        self.count = 0
        if prefix:
            (self.root / prefix).mkdir()

    def full(self, path):
        return self.root / self.prefix / path

    def new_path(self):
        self.count += 1
        folder = self.rng.choice(sorted(self.folders))
        return f"{folder}/{self.count}-{self.rng.choice(NAMES)}".lstrip("/")

    def data(self):
        size = self.rng.choice([0, 1, 100, 4095, 4096, 4097, 60_000, 200_000, 1_500_000])
        return self.rng.randbytes(self.rng.randint(size // 2, size))

    def write(self, path, data, save):
        with open(self.full(path), "wb") as file:
            file.write(data)
            if save:
                file.flush()
                os.fsync(file.fileno())     # FlushFileBuffers
        self.files[path] = data
        if save:
            self.saved[path] = data

    def step(self):
        kind = self.rng.choices(
            ["new", "over", "append", "middle", "cut", "delete", "move", "folder", "move_folder", "drop_folder"],
            [30, 8, 10, 8, 6, 14, 10, 6, 3, 2])[0]
        path = self.rng.choice(sorted(self.files)) if self.files else None
        if kind in ("new", "folder") or path is None or len(self.files) > 1500 and kind == "new":
            new = self.new_path()
            if kind == "folder" and len(self.folders) < 60:
                self.full(new).mkdir()
                self.folders.add(new)
            else:
                self.write(new, self.data(), self.rng.random() < 0.3)
            return
        if kind in ("move_folder", "drop_folder"):
            self.folder_step(kind)
            return
        self.saved.pop(path, None)      # it is changing: no promise until the next save
        old = self.files[path]
        if kind == "over":
            self.write(path, self.data(), self.rng.random() < 0.3)
        elif kind == "append":
            more = self.data()
            with open(self.full(path), "ab") as file:
                file.write(more)
            self.files[path] = old + more
        elif kind == "middle":
            part = self.data()[:50_000]
            at = self.rng.randint(0, len(old))
            with open(self.full(path), "r+b") as file:
                file.seek(at)
                file.write(part)
            self.files[path] = old[:at] + part + old[at + len(part):]
        elif kind == "cut":
            size = self.rng.randint(0, len(old) + 5000)     # also makes it bigger
            os.truncate(self.full(path), size)
            self.files[path] = old[:size].ljust(size, b"\0")
        elif kind == "delete":
            os.remove(self.full(path))
            del self.files[path]
        elif kind == "move":
            new = self.new_path()
            os.rename(self.full(path), self.full(new))
            self.files[new] = self.files.pop(path)

    def folder_step(self, kind):
        folders = sorted(self.folders - {""})
        if not folders:
            return
        old = self.rng.choice(folders)
        inside = [f for f in self.files if f.startswith(old + "/")]
        below = [f for f in self.folders if f.startswith(old + "/")]
        for path in inside:
            self.saved.pop(path, None)
        if kind == "drop_folder":
            shutil.rmtree(self.full(old))
            for path in inside:
                del self.files[path]
            self.folders -= {old, *below}
            return
        self.count += 1
        new = f"moved-{self.count}"
        os.rename(self.full(old), self.full(new))
        for path in inside:
            self.files[new + path[len(old):]] = self.files.pop(path)
        self.folders -= {old, *below}
        self.folders |= {new, *(new + path[len(old):] for path in below)}

    def expected(self):
        return {**{f: None for f in self.folders if f}, **{f: sha(d) for f, d in self.files.items()}}


class Disk:
    def __init__(self, args):
        self.exe = Path(args.tests, "ext4w_test.exe").resolve()
        self.source, self.device = args.source, args.device
        self.linux = shlex.split(args.linux)
        self.settings = tempfile.mkdtemp(prefix="ext4w_writes_")
        self.env = {**os.environ, "EXT4W_TEST_ADMIN": "1", "EXT4W_TEST_APPDATA": self.settings,
                    "APPDATA": self.settings}
        self.root = ""

    def app(self, *command, ok=True):
        result = subprocess.run([self.exe, *command], env=self.env, capture_output=True, text=True,
                                encoding="utf-8", timeout=120, creationflags=subprocess.CREATE_NO_WINDOW)
        if ok and result.returncode:
            raise RuntimeError(f"ext4w {' '.join(command)}: {result.stdout}{result.stderr}")
        return result.stdout

    def mount(self, write):
        text = self.app("mount", self.source, "--json", *(["--rw"] if write else []))
        mounted = json.loads(text)
        self.root = mounted[0]["drive"].rstrip("\\") + "\\"
        return self.root

    def unmount(self):
        self.app("quit")
        self.wait_gone()

    def kill(self):
        # Only the test build has this name, so this never ends an installed app
        subprocess.run(["taskkill", "/f", "/im", self.exe.name], check=True, capture_output=True)
        self.wait_gone()

    def wait_gone(self):
        for _ in range(500):
            running = subprocess.run(["tasklist", "/fi", f"imagename eq {self.exe.name}"],
                                     capture_output=True, text=True, errors="replace").stdout
            if self.exe.name not in running and not os.path.exists(self.root):
                return
            time.sleep(0.02)
        raise RuntimeError("the server did not stop")

    def run_linux(self, *command, text=None):
        result = subprocess.run([*self.linux, *command, self.device], capture_output=True, text=True,
                                encoding="utf-8", errors="replace", input=text)
        return result.returncode, (result.stdout + result.stderr).strip()

    def format(self, options):
        code, text = self.run_linux("mkfs.ext4", "-F", "-q", *options)
        if code:
            sys.exit(f"mkfs.ext4: {text}")
        # Linux turns on checksums in the journal the first time it mounts a
        # disk. debugfs does the same without Linux running.
        code, text = self.run_linux("debugfs", "-w", "-f", "-", text="journal_open -c -v 3\njournal_close\n")
        code, text = self.run_linux("dumpe2fs", "-h")
        if "journal_checksum_v3" not in text:
            sys.exit(f"the journal has no checksums: {text}")

    def must_be_clean(self, when):
        code, text = self.run_linux("e2fsck", "-f", "-n")
        if code:
            lines = text.splitlines()
            fail(f"{when}: e2fsck found errors (code {code}, {len(lines)} lines)\n" + "\n".join(lines[:25]))
            self.run_linux("e2fsck", "-f", "-y")        # so that the next round starts clean
        return code == 0


def check_files(disk, expected, when):
    root = disk.mount(write=False)
    wrong = compare(root, expected)
    disk.unmount()
    if wrong:
        fail(f"{when}: {len(wrong)} files or folders differ\n" + "\n".join(wrong[:15]))


def big_folder(disk, stable, rng):
    """Enough names for the index of the folder to need a second level."""
    when = "big folder"
    expected = {**stable, "big": None}
    folder = Path(disk.mount(write=True), "big")
    folder.mkdir()
    names = [f"{i}-" + "y" * rng.randint(180, 240) for i in range(7000)]
    started = time.time()
    for number, name in enumerate(names, 1):
        (folder / name).touch()
        if number % 1000 == 0:
            print(f"  {number} files, {(time.time() - started):.1f} s", flush=True)
        expected["big/" + name] = sha(b"")
    disk.unmount()
    disk.must_be_clean(when)
    check_files(disk, expected, when)

    disk.mount(write=True)
    rng.shuffle(names)
    for name in names[:3500]:
        (folder / name).unlink()
        del expected["big/" + name]
    disk.unmount()
    disk.must_be_clean(f"{when}, half deleted")
    check_files(disk, expected, f"{when}, half deleted")
    disk.mount(write=True)
    shutil.rmtree(folder)
    disk.unmount()
    disk.must_be_clean(f"{when}, deleted")


def full_disk(disk, stable, rng):
    """Write until Windows says that the disk is full, twice."""
    folder = Path(disk.mount(write=True), "full")
    for turn in (1, 2):
        folder.mkdir()
        count = 0
        for size in (8_000_000, 100_000, 3_000, 0):
            try:
                for _ in range(3000 if size < 10_000 else 100_000):
                    (folder / f"{count}-{'z' * rng.randint(1, 200)}").write_bytes(rng.randbytes(size))
                    count += 1
            except OSError as error:
                if error.errno != 28:       # ENOSPC
                    fail(f"full disk: {size} bytes: {error}")
        disk.unmount()
        disk.must_be_clean(f"full disk {turn}")
        wrong = [w for w in compare(disk.mount(write=True), stable) if ": full" not in w]
        if wrong:
            fail(f"full disk {turn}: {len(wrong)} other files differ\n" + "\n".join(wrong[:15]))
        shutil.rmtree(folder)
    disk.unmount()
    disk.must_be_clean("full disk, emptied")
    check_files(disk, stable, "full disk, emptied")
    return f"full disk: {count} files until nothing else fit"


def interrupted(disk, model, stable, number, rng):
    """Kill the app while it writes in a folder of its own. Returns a line for the report."""
    disk.mount(write=True)
    name = f"crash-{number}"
    crash = Model(disk.root, rng, name)
    stop = threading.Event()

    def work():
        try:
            while not stop.is_set():
                crash.step()
        except OSError:
            pass            # the drive is gone

    thread = threading.Thread(target=work)
    thread.start()
    time.sleep(rng.uniform(0.3, 4))
    done = crash.count
    alive = thread.is_alive()
    disk.kill()
    stop.set()
    thread.join()
    if not alive:
        fail(f"kill {number}: writing stopped before the app was killed")

    by_linux = number % 2 == 0
    who = "Linux" if by_linux else "the app"
    when = f"kill {number}, repaired by {who}"
    if by_linux:
        code, text = disk.run_linux("e2fsck", "-f", "-p")
        if code > 1:
            fail(f"{when}: e2fsck could not repair it alone (code {code})\n" + "\n".join(text.splitlines()[:25]))
            disk.run_linux("e2fsck", "-f", "-y")
        # e2fsck goes on without the journal and often manages, so its code is not enough
        if "corrupt" in text or "aborted" in text or "recovering journal" not in text:
            fail(f"{when}: the journal was not used\n" + "\n".join(text.splitlines()[:5]))
    else:
        try:
            disk.mount(write=True)
            disk.unmount()
        except RuntimeError as error:
            fail(f"{when}: {error}")
            disk.run_linux("e2fsck", "-f", "-y")
    disk.must_be_clean(when)

    root = disk.mount(write=True)
    wrong = [w for w in compare(root, stable) if f": {name}" not in w]
    if wrong:
        fail(f"{when}: {len(wrong)} files that nobody touched differ\n" + "\n".join(wrong[:15]))
    lost = []
    for path, data in crash.saved.items():
        try:
            now = crash.full(path).read_bytes()
            if now != data:
                lost.append(f"different: {path}, {difference(data, now)}")
        except OSError as error:
            lost.append(f"{path}: {error.strerror}")
    if lost:
        fail(f"{when}: {len(lost)} of {len(crash.saved)} saved files were lost\n" + "\n".join(lost[:15]))
    try:
        if crash.full("").exists():
            shutil.rmtree(crash.full(""))
    except OSError as error:
        fail(f"{when}: cannot delete the leftovers: {error}")
    disk.unmount()
    disk.must_be_clean(f"{when}, leftovers deleted")
    return f"{when}: {done} new files before the kill, {len(crash.saved)} of them saved"


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    if sys.argv[1:2] == ["--compare"]:
        wrong = compare(sys.argv[3], json.loads(Path(sys.argv[2]).read_text(encoding="utf-8")))
        print("\n".join(wrong[:40]) or "Every file is the same in Linux")
        return bool(wrong)

    parser = argparse.ArgumentParser()
    parser.add_argument("tests")
    parser.add_argument("source")
    parser.add_argument("device")
    parser.add_argument("--linux", default="")
    parser.add_argument("--mkfs", default="", help="more options for mkfs.ext4")
    parser.add_argument("--fill", action="store_true", help="also fill the disk until nothing fits")
    parser.add_argument("--seed", type=int, default=random.randrange(10**6))
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--kills", type=int, default=8)
    parser.add_argument("--ops", type=int, default=1500)
    parser.add_argument("--manifest")
    args = parser.parse_args()
    print("Seed", args.seed, flush=True)
    rng = random.Random(args.seed)
    disk = Disk(args)
    started = time.time()

    def report(text):
        print(f"[{time.time() - started:4.0f} s] {text}", flush=True)

    try:
        disk.format(shlex.split(args.mkfs))
        model = Model(disk.mount(write=True), rng)
        for number in range(1, args.rounds + 1):
            for _ in range(args.ops):
                model.step()
            disk.unmount()
            expected = model.expected()
            size = sum(map(len, model.files.values())) >> 20
            report(f"round {number}: {args.ops} changes, now {len(model.files)} files with {size} MB")
            disk.must_be_clean(f"round {number}")
            check_files(disk, expected, f"round {number}")
            if number < args.rounds:
                disk.mount(write=True)
        big_folder(disk, expected, rng)
        report("a folder with 7000 long names, then half of them deleted")
        if args.fill:
            report(full_disk(disk, expected, rng))
        for number in range(1, args.kills + 1):
            report(interrupted(disk, model, expected, number, rng))
        check_files(disk, expected, "the end")
        if args.manifest:
            Path(args.manifest).write_text(json.dumps(expected), encoding="utf-8")
    finally:
        disk.app("quit", ok=False)
        shutil.rmtree(disk.settings, ignore_errors=True)
    report(f"{len(failures)} failures (seed {args.seed})")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
