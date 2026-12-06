import select
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_filesystem import BLOCK_SIZE, BUILD, extend_home


class LauncherTests(unittest.TestCase):
    def test_relative_image_creation_reuse_and_exclusive_access(self):
        with tempfile.TemporaryDirectory() as temp:
            directory = Path(temp)
            image = directory / "private practice.img"
            launcher = [BUILD.parent / "run.sh", image.name]
            with subprocess.Popen(launcher, cwd=directory, stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE) as shell:
                try:
                    shell.stdin.write(b"pwd\n")
                    shell.stdin.flush()
                    ready, _, _ = select.select([shell.stdout], [], [], 10)
                    self.assertTrue(ready, "run.sh did not enter the shell")
                    self.assertEqual(shell.stdout.readline(), b"/\n")
                    self.assertEqual(image.stat().st_size, 4096 * BLOCK_SIZE)
                    for name in ["shell", "mkfs"]:
                        with self.subTest(second_program=name):
                            result = subprocess.run(
                                [BUILD / name, image.name], cwd=directory, input=b"exit\n",
                                capture_output=True, timeout=10,
                            )
                            self.assertNotEqual(result.returncode, 0)
                            self.assertTrue(result.stderr.strip())
                    out, errors = shell.communicate(
                        b"create /root/keep\nopen /root/keep\nwrite 0 still here\nexit\n",
                        timeout=10,
                    )
                    self.assertEqual(shell.returncode, 0, errors)
                    self.assertEqual(out, b"0\n")
                finally:
                    if shell.poll() is None:
                        shell.kill()
                        shell.communicate()
            reopened = subprocess.run(
                launcher, cwd=directory, input=b"open /root/keep\nread 0\nexit\n",
                capture_output=True, timeout=10,
            )
            self.assertEqual(reopened.returncode, 0, reopened.stderr)
            self.assertEqual(reopened.stdout, b"0\nstill here\n")

            invalid = b"existing non-image data"
            image.write_bytes(invalid)
            rejected = subprocess.run(
                launcher, cwd=directory, input=b"exit\n", capture_output=True, timeout=10,
            )
            self.assertNotEqual(rejected.returncode, 0)
            self.assertTrue(rejected.stderr.strip())
            self.assertEqual(image.read_bytes(), invalid)


class OperationTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.image = Path(temporary.name) / "disk.img"
        subprocess.run([BUILD / "mkfs", self.image], capture_output=True, check=True, timeout=10)

    def session(self, commands, *, expected_errors=0):
        result = subprocess.run(
            [BUILD / "shell", self.image], input="\n".join([*commands, "exit", ""]),
            capture_output=True, text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(len(result.stderr.splitlines()), expected_errors, result.stderr)
        return result.stdout.splitlines()

    def free_counts(self):
        with self.image.open("rb") as stream:
            stream.seek(44)
            return struct.unpack("<II", stream.read(8))

    def test_help_describes_all_shell_commands(self):
        commands = {
            "pwd", "ls", "cd", "mkdir", "rmdir", "opendir", "closedir",
            "create", "rm", "open", "close", "read", "write", "seek", "flush",
            "whoami", "useradd", "su", "help", "exit",
        }
        listed = []
        for line in self.session(["help"]):
            usage, separator, description = line.strip().partition("  ")
            if separator:
                self.assertRegex(description, r"[A-Za-z]+", line)
                listed.append(usage.split()[0])
        self.assertCountEqual(listed, commands)

    def test_indirect_write_overwrite_and_reclaim(self):
        initial_inodes, initial_blocks = self.free_counts()
        chunks = [chr(ord("A") + index) * BLOCK_SIZE for index in range(8)] + ["tail"]
        commands = ["mkdir /root/work", "create /root/work/log", "open /root/work/log"]
        commands.extend("write 0 " + chunk for chunk in chunks)
        commands.extend(["seek 0 8190", "write 0 wxyz", "seek 0 8188", "read 0 8", "close 0"])
        self.assertEqual(self.session(commands), ["0", "HHwxyzil"])
        # A directory block, nine file content blocks and one indirect index block.
        self.assertEqual(self.free_counts(), (initial_inodes - 2, initial_blocks - 11))

        contents = "".join(chunks)
        contents = contents[:8190] + "wxyz" + contents[8194:]
        self.assertEqual(self.session([
            "cd /root/work", "open log", "read 0", "close 0", "rm log",
            "cd ..", "rmdir work", "ls",
        ]), ["0", contents])
        self.assertEqual(self.free_counts(), (initial_inodes, initial_blocks))

    def test_only_flush_or_close_writes_file_data(self):
        self.session(["create /root/log"])
        original = "before_flush_marker"
        explicit = "flushed_file_marker"
        closed = "closed_file_marker!"
        # stderr is unbuffered even with piped input/output. A deliberate missing
        # path acknowledges all previous commands without closing or flushing the file.
        checkpoint = "/missing-checkpoint"
        with subprocess.Popen(
            [BUILD / "shell", self.image], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        ) as proc:
            def stage(*commands):
                proc.stdin.write(("\n".join([*commands, "ls " + checkpoint, ""])).encode())
                proc.stdin.flush()
                ready, _, _ = select.select([proc.stderr], [], [], 10)
                self.assertTrue(ready, "shell did not reach the checkpoint")
                self.assertIn(checkpoint.encode(), proc.stderr.readline())

            try:
                stage("open /root/log", "write 0 " + original, "seek 0 0", "read 0")
                self.assertNotIn(original.encode(), self.image.read_bytes())
                stage("flush 0", "flush 0")
                self.assertIn(original.encode(), self.image.read_bytes())
                stage("seek 0 0", "write 0 " + explicit, "flush")
                self.assertIn(explicit.encode(), self.image.read_bytes())
                stage("seek 0 0", "write 0 " + closed)
                self.assertNotIn(closed.encode(), self.image.read_bytes())
                stage("close 0")
                self.assertIn(closed.encode(), self.image.read_bytes())
                output, errors = proc.communicate(b"exit\n", timeout=10)
                self.assertEqual(proc.returncode, 0)
                self.assertEqual(output.decode().splitlines(), ["0", original])
                self.assertEqual(errors, b"")
            finally:
                if proc.poll() is None:
                    proc.kill()
                    proc.communicate()
        self.assertEqual(self.session(["open /root/log", "read 0"]), ["0", closed])

    def test_shared_file_has_independent_offsets(self):
        self.assertEqual(self.session([
            "cd /root", "create shared", "open shared", "write 0 abcdef", "open shared",
            "read 1 2", "write 0 XYZ", "read 1 5", "seek 0 1", "write 0 !", "seek 1 0",
            "read 1 2", "close 0", "read 1", "close 1",
        ]), ["0", "1", "ab", "cdefX", "a!", "cdefXYZ"])
        self.assertEqual(self.session(["open /root/shared", "read 0"]), ["0", "a!cdefXYZ"])

    def test_full_disk_reserves_pending_growth_and_reclaims_after_restart(self):
        initial_counts = self.free_counts()
        # Pack a directory exactly to its 32-entry block, so creating its next
        # ordinary file will need a data block for the parent as well as an inode.
        prepare = ["cd /root", "mkdir packed", "create last", "create extra"]
        prepare.extend(f"create packed/item{i}" for i in range(30))
        self.session(prepare)
        _, free = self.free_counts()
        max_blocks = 520
        remaining = free - 1  # The last free block will be claimed in memory.
        commands = ["cd /root"]
        fillers = []
        while remaining > 0:
            name = "fill" + str(len(fillers))
            blocks = min(remaining - 1, max_blocks)  # one indirect block per filler here
            self.assertGreater(blocks, 8)
            commands.extend(["create " + name, "open " + name])
            commands.extend(["write 0 " + "x" * BLOCK_SIZE] * blocks)
            if not fillers:
                self.assertEqual(blocks, max_blocks)
                commands.extend(["write 0 too-large", f"seek 0 {blocks * BLOCK_SIZE - 2}", "read 0"])
            commands.append("close 0")
            fillers.append(name)
            remaining -= blocks + 1
        self.assertEqual(self.session(commands, expected_errors=1), ["0", "xx"] + ["0"] * (len(fillers) - 1))
        self.assertEqual(self.free_counts()[1], 1)

        # Neither another open file nor either kind of directory growth can
        # consume the block promised to an accepted write, before it is flushed.
        self.assertEqual(self.session([
            "cd /root", "open last", "write 0 reserved", "open extra", "write 1 overflow",
            "mkdir denied", "create packed/denied", "close 0", "close 1",
        ], expected_errors=3), ["0", "1"])
        self.assertEqual(self.free_counts()[1], 0)
        check = self.session([
            "cd /root", "open extra", "read 0", "close 0", "open last", "read 0", "close 0",
            "ls denied", "ls packed/denied", "open fill0", f"seek 0 {max_blocks * BLOCK_SIZE - 1}",
            "read 0", "close 0",
        ], expected_errors=2)
        self.assertEqual(check, ["0", "", "0", "reserved", "0", "x"])

        cleanup = ["cd /root", "rm last", "rm extra"]
        cleanup.extend("rm " + name for name in fillers)
        cleanup.extend(f"rm packed/item{i}" for i in range(30))
        cleanup.extend(["rmdir packed", "ls"])
        self.assertEqual(self.session(cleanup), [])
        self.assertEqual(self.free_counts(), initial_counts)
        self.assertEqual(self.session(["mkdir /root/reused", "ls /root"]), ["reused"])

    def test_directory_handles_and_deletion_rules(self):
        self.assertEqual(self.session([
            "mkdir /root/docs", "opendir /root/docs", "rmdir /root/docs", "closedir 0",
            "cd /root/docs", "create draft", "open draft", "rm draft", "write 0 hello",
            "close 0", "cd ..", "rmdir docs", "ls docs",
        ], expected_errors=3), ["0", "0", "draft"])
        self.assertEqual(self.session([
            "cd /root/docs", "open draft", "read 0", "close 0", "rm draft", "cd ..",
            "rmdir docs", "mkdir docs", "opendir docs", "closedir 0", "rmdir docs", "ls",
        ]), ["0", "hello", "0"])

    def test_users_own_their_files_across_sessions(self):
        self.assertEqual(self.session([
            "whoami", "useradd alice", "useradd bob", "su alice", "whoami", "cd /home/alice",
            "create diary", "open diary", "write 0 private entry", "su bob", "whoami",
            "cd /home/bob", "cd /home/alice", "pwd", "open /home/alice/diary", "read 0",
            "create own", "ls",
        ], expected_errors=3), ["root", "alice", "0", "bob", "/home/bob", "own"])
        self.assertEqual(self.session([
            "whoami", "pwd", "su alice", "cd /home/alice", "open diary", "read 0",
            "close 0", "open diary", "seek 0 8", "write 0 notes",
        ]), ["root", "/", "0", "private entry", "0"])
        self.assertEqual(self.session(["open /home/alice/diary", "read 0"]), ["0", "private notes"])

    def test_edit_existing_lfs1_directory(self):
        extend_home(self.image)
        self.assertEqual(self.session([
            "cd /home/study", "create outline", "open outline", "write 0 chapter one",
        ]), ["0"])
        self.assertEqual(self.session([
            "cd /home/study", "ls", "pwd", "open outline", "read 0", "close 0", "rm outline",
        ]), ["outline", "/home/study", "0", "chapter one"])


if __name__ == "__main__":
    unittest.main()
