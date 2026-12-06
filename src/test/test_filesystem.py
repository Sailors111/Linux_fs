import struct
import subprocess
import tempfile
import unittest
from pathlib import Path


BUILD = Path(__file__).resolve().parents[2] / "build"
BLOCK_SIZE = 1024
INODE_SIZE = 128
ENTRY = struct.Struct("<H30s")


def inode_offset(number):
    return 3 * BLOCK_SIZE + number * INODE_SIZE


def directory_entry(number, name):
    return ENTRY.pack(number, name.encode("ascii"))


def extend_home(image):
    """Put an ordinary file in /home and a child directory in its ninth block."""
    data = bytearray(image.read_bytes())
    home = inode_offset(2)
    child = inode_offset(4)
    data[child:child + INODE_SIZE] = data[home:home + INODE_SIZE]
    struct.pack_into("<H", data, child + 8, 47)
    data[47 * BLOCK_SIZE:47 * BLOCK_SIZE + 2 * ENTRY.size] = (
        directory_entry(4, ".") + directory_entry(2, "..")
    )
    data[inode_offset(3)] = 1  # An empty regular file
    data[inode_offset(3) + 1] = data[home + 1]

    # Include a vacant slot among the entries, before the indirect block.
    entries = [
        directory_entry(2, "."), directory_entry(0, ".."), directory_entry(3, "memo"),
        directory_entry(3, ".secret"), bytes(ENTRY.size), directory_entry(3, "study notes"),
    ]
    for slot in range(len(entries), 256):
        entries.append(directory_entry(3, f"note{slot}"))
    data[37 * BLOCK_SIZE:45 * BLOCK_SIZE] = b"".join(entries)
    struct.pack_into("<I8HH", data, home + 4, 257 * ENTRY.size, *range(37, 45), 45)
    struct.pack_into("<H", data, 45 * BLOCK_SIZE, 46)
    data[46 * BLOCK_SIZE:46 * BLOCK_SIZE + ENTRY.size] = directory_entry(4, "study")

    data[BLOCK_SIZE] |= (1 << 3) | (1 << 4)
    for block in range(38, 48):
        data[2 * BLOCK_SIZE + block // 8] |= 1 << (block % 8)
    struct.pack_into("<II", data, 44, 251, 4048)
    image.write_bytes(data)


class FileSystemTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.image = self.directory / "custom.img"
        self.format_image(self.image)

    def format_image(self, *args):
        result = subprocess.run(
            [BUILD / "mkfs", *args], cwd=self.directory, capture_output=True,
            text=True, timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)

    def session(self, commands, *, default_image=False):
        args = [] if default_image else [self.image]
        result = subprocess.run(
            [BUILD / "shell", *args], cwd=self.directory, capture_output=True,
            text=True, input="\n".join([*commands, "exit", ""]), timeout=10,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.splitlines(), result.stderr

    def test_initial_image_layout(self):
        image = self.image.read_bytes()
        self.assertEqual(len(image), 4096 * BLOCK_SIZE)
        self.assertEqual(image[:4], b"LFS1")
        self.assertEqual(
            struct.unpack_from("<12I", image, 4),
            (1, 1024, 4096, 128, 256, 1, 2, 3, 35, 0, 253, 4058),
        )
        self.assertEqual(image[BLOCK_SIZE:2 * BLOCK_SIZE], b"\x07".ljust(BLOCK_SIZE, b"\0"))
        allocated_blocks = b"\xff" * 4 + b"\x3f"
        self.assertEqual(image[2 * BLOCK_SIZE:3 * BLOCK_SIZE], allocated_blocks.ljust(BLOCK_SIZE, b"\0"))

        directories = [
            {".": 0, "..": 0, "root": 1, "home": 2},
            {".": 1, "..": 0},
            {".": 2, "..": 0},
        ]
        for number, expected in enumerate(directories):
            with self.subTest(inode=number):
                start = inode_offset(number)
                self.assertEqual(image[start], 2)
                self.assertEqual(struct.unpack_from("<H", image, start + 2)[0], 0)
                length = struct.unpack_from("<I", image, start + 4)[0]
                self.assertEqual(length, len(expected) * ENTRY.size)
                self.assertEqual(
                    struct.unpack_from("<9H", image, start + 8), (35 + number,) + (0,) * 8
                )
                self.assertEqual(image[start + 26:start + INODE_SIZE], bytes(INODE_SIZE - 26))
                offset = (35 + number) * BLOCK_SIZE
                contents = {}
                for target, name in ENTRY.iter_unpack(image[offset:offset + length]):
                    contents[name.split(b"\0", 1)[0].decode("ascii")] = target
                self.assertEqual(contents, expected)

    def test_navigation(self):
        paths, errors = self.session([
            "pwd", "cd ..", "pwd", "cd home", "pwd", "cd .", "pwd",
            "cd ../root//./", "pwd", "cd /root/../home///", "pwd",
            "cd", "pwd", "cd ////", "pwd",
        ])
        self.assertEqual(paths, ["/", "/", "/home", "/home", "/root", "/home", "/root", "/"])
        self.assertEqual(errors, "")

    def test_default_image_name(self):
        self.format_image()
        self.assertTrue((self.directory / "disk.txt").is_file())
        paths, errors = self.session(["cd /home", "pwd"], default_image=True)
        self.assertEqual(paths, ["/home"])
        self.assertEqual(errors, "")

    def test_indirect_directory_entry(self):
        extend_home(self.image)
        paths, errors = self.session(["cd /home/study", "pwd", "cd ../study/..", "pwd"])
        self.assertEqual(paths, ["/home/study", "/home"])
        self.assertEqual(errors, "")

    def test_failed_change_preserves_current_directory(self):
        extend_home(self.image)
        for path in ["../missing", "/home/missing/..", "/home/memo", "/home/memo/.."]:
            with self.subTest(path=path):
                paths, errors = self.session([
                    "cd /home/study", "cd " + path, "pwd", "cd ../study/..", "pwd",
                ])
                self.assertEqual(paths, ["/home/study", "/home"])
                self.assertTrue(errors.strip())

    def test_ls_current_directory(self):
        lines, errors = self.session(["ls", "cd /home", "pwd", "ls"])
        self.assertCountEqual(lines[:2], ["home", "root"])
        self.assertEqual(lines[2:], ["/home"])
        self.assertEqual(errors, "")

    def test_ls_directory_and_file_operands(self):
        extend_home(self.image)
        lines, errors = self.session([
            "cd /root", "ls /home/", "ls ../home/study notes", "pwd",
        ])
        names = ["memo", "study notes", "study"] + [f"note{slot}" for slot in range(6, 256)]
        self.assertCountEqual(lines[:-2], names)
        self.assertEqual(lines[-2:], ["../home/study notes", "/root"])
        self.assertEqual(errors, "")

    def test_ls_file_with_trailing_slash(self):
        extend_home(self.image)
        lines, errors = self.session(["cd /root", "ls /home/memo/", "pwd", "ls ../home/memo"])
        self.assertIn("not a directory", errors.lower())
        self.assertEqual(lines, ["/root", "../home/memo"])


if __name__ == "__main__":
    unittest.main()
