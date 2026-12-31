#!/usr/bin/env python3
"""SutureOS W5 gate: load a >1 MiB ELF off the FAT32 system volume and run it.

docs/kernel-userland-split.md §6, row "盘上 ELF":

    从 FAT32 `/system/bin/hello` 加载 **>1 MiB** ELF（含 1 MiB 数据段）跑通并
    校验和匹配；旧 `run hello` 仍 PASS。

What this script does
---------------------
1. builds the fixture (`tools/mkbigelf.py`): a static ELF with two PT_LOAD
   segments - RX code/rodata and a ~1.06 MiB RW data segment plus 64 KiB of
   BSS - whose `_start` checksums the mapped data and prints
   `[bigelf] RESULT PASS csum=0x........`;
2. builds the FAT32 test volume (`scripts/mkfat32_testimg.py`) and copies it to
   `build/fat32_ata.img` (the kernel's FAT32 self-test writes to the volume, so
   the gate must start from a **fresh** image; a dirty `fat32_ata.img` is what
   makes the boot-time FAT32 ops self-test FAIL);
3. injects the ELF into that image at `/system/bin/hello` (host-side FAT32
   writer: creates SYSTEM/ and BIN/, allocates clusters, fills both FAT copies
   and FSInfo) and **re-parses the image to read the file back**;
4. boots QEMU, types `runbig /system/bin/hello` and then the old `run hello`,
   and asserts the serial log;
5. re-reads the image after the boot and re-checks the file is still intact.

The host-side steps are also available alone (`--fixture-only`), which is how a
broken fixture is ruled out before blaming the kernel: it proves the ELF's
structure/payload/checksum and that the bytes in the FAT32 volume are the bytes
of that ELF.

Status note: the kernel side (W1, `kernel/syscall/loader.c` + `ring3.c`) is
owned by another work package. Until it lands, this gate is expected to FAIL at
the `runbig` step ("no such command" / unknown command) - that is a *missing
capability*, not a fixture bug, and the fixture half still passes.

Usage
-----
    py -3 scripts/elfexec_acceptance.py                  # fixture + QEMU gate
    py -3 scripts/elfexec_acceptance.py --fixture-only   # fixture self-proof only
    py -3 scripts/elfexec_acceptance.py --iso build/sutureos.iso --monitor-port 45952
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, 'build')
ELF_LOCAL = os.path.join(BUILD, 'system_bin', 'hello')          # built artifact
MANIFEST = os.path.join(BUILD, 'system_bin', 'hello.manifest.json')
FAT32_PLAIN = os.path.join(BUILD, 'fat32.img')                  # mkfat32 output
FAT32_IMAGE = os.path.join(BUILD, 'fat32_ata.img')              # what QEMU gets
SERIAL = os.path.join(BUILD, 'serial_elfexec.log')
QEMU_ARGS = os.path.join(BUILD, 'qemu_elfexec.args')

# ---- guest contract (change here if the kernel lands a different command) --
GUEST_CMD = 'runbig'                    # shell command that runs a disk ELF
GUEST_ELF_PATH = '/system/bin/hello'     # path inside the FAT32 system volume
OLD_CMD = 'run hello'                   # the built-in blob path that must keep working
MOUNT_POINT = '/mnt/fat'                # where kmain auto-mounts the FAT32 volume
GUEST_VOL_PATH = MOUNT_POINT + GUEST_ELF_PATH   # /mnt/fat/system/bin/hello
RESULT_TAG = '[bigelf] RESULT PASS'
OLD_TAG = 'hello from Vimtu64 C userland'
GUEST_DATA_TAG = '[bigelf] data='

# ---- QEMU plumbing --------------------------------------------------------
QEMU_BOOT = os.path.join(ROOT, 'scripts', 'qemu_boot.ps1')
DEFAULT_MONITOR_PORT = 45951            # Lead reserved 45951..45959 for W5
# The typed commands are longer than the shell's 64-byte input ring, and the
# guest can still be busy for a moment after it prints the prompt, so give it
# both a longer settle time before typing and a slow per-key rate (the house
# default is 400 ms): a burst into a not-yet-drained ring drops the OLDEST keys
# and silently mangles the first commands.
BOOT_WAIT_SECONDS = 60
KEY_DELAY_MS = 400
AFTER_KEYS_SECONDS = 90

SECTOR = 512
DIR_ENTRY = 32
ATTR_DIR = 0x10
ATTR_ARCHIVE = 0x20
FAT_EOC = 0x0FFFFFF8
FAT_FREE = 0x00000000


# ===========================================================================
# FAT32 image writer / reader (host side; independent of the kernel driver)
# ===========================================================================
class Fat32Volume:
    """Minimal FAT32 read/write good enough to inject a file into /dir1/dir2/file.

    Deliberately re-parses the BPB instead of reusing constants from
    scripts/mkfat32_testimg.py: if the fixture builder ever changes its geometry
    this writer keeps working, and the same parser doubles as the gate's
    independent read-back check.
    """

    def __init__(self, path):
        self.path = path
        with open(path, 'rb') as fh:
            self.img = bytearray(fh.read())
        bs = self.img[:SECTOR]
        if bs[510:512] != b'\x55\xAA':
            raise ValueError('not a FAT volume: boot signature missing')
        self.bps = struct.unpack_from('<H', bs, 11)[0]
        self.spc = bs[13]
        self.reserved = struct.unpack_from('<H', bs, 14)[0]
        self.nfats = bs[16]
        self.totsec = struct.unpack_from('<I', bs, 32)[0] or \
            struct.unpack_from('<H', bs, 19)[0]
        self.fatsz = struct.unpack_from('<I', bs, 36)[0] or \
            struct.unpack_from('<H', bs, 22)[0]
        self.root_cluster = struct.unpack_from('<I', bs, 44)[0]
        self.fsinfo_sec = struct.unpack_from('<I', bs, 48)[0]
        self.bytes_per_cluster = self.bps * self.spc
        self.data_start = self.reserved + self.nfats * self.fatsz
        self.max_cluster = (self.totsec - self.data_start) // self.spc + 1
        self.fat_off = self.reserved * self.bps
        self.fat_bytes = self.fatsz * self.bps
        self.fat_entries = self.fat_bytes // 4
        self.fat = list(struct.unpack_from('<%dI' % self.fat_entries,
                                           self.img, self.fat_off))

    # -- geometry helpers ---------------------------------------------------
    def cluster_offset(self, cl):
        return (self.data_start + (cl - 2) * self.spc) * self.bps

    def read_cluster(self, cl):
        off = self.cluster_offset(cl)
        return bytes(self.img[off:off + self.bytes_per_cluster])

    def write_cluster(self, cl, data):
        off = self.cluster_offset(cl)
        if len(data) > self.bytes_per_cluster:
            raise ValueError('payload bigger than one cluster')
        self.img[off:off + self.bytes_per_cluster] = data.ljust(
            self.bytes_per_cluster, b'\x00')

    def fat_get(self, cl):
        if cl < 0 or cl >= len(self.fat):
            raise ValueError('cluster %d is outside the FAT' % cl)
        return self.fat[cl] & 0x0FFFFFFF

    def fat_set(self, cl, value):
        self.fat[cl] = value & 0x0FFFFFFF

    def chain(self, first):
        """Follow a FAT chain (bounded so a corrupt image cannot loop forever)."""
        out = []
        cl = first
        while 2 <= cl < FAT_EOC and len(out) <= self.max_cluster + 2:
            out.append(cl)
            cl = self.fat_get(cl)
        return out

    # -- allocation ---------------------------------------------------------
    def used_clusters(self):
        used = [cl for cl in range(2, self.max_cluster + 1)
                if self.fat_get(cl) != FAT_FREE]
        return used

    def allocate(self, count):
        """Allocate `count` clusters and link them into one chain; returns first."""
        free = [cl for cl in range(2, self.max_cluster + 1)
                if self.fat_get(cl) == FAT_FREE]
        if len(free) < count:
            raise ValueError('FAT32 image has only %d free clusters, need %d'
                             % (len(free), count))
        chain = free[:count]
        for i, cl in enumerate(chain):
            self.fat_set(cl, FAT_EOC if i == len(chain) - 1 else chain[i + 1])
            self.write_cluster(cl, b'')
        return chain[0]

    # -- directory helpers --------------------------------------------------
    @staticmethod
    def dirent(name11, attr, first_cl=0, size=0):
        ent = bytearray(DIR_ENTRY)
        ent[0:11] = name11.ljust(11)[:11]
        ent[11] = attr
        struct.pack_into('<H', ent, 20, (first_cl >> 16) & 0xFFFF)
        struct.pack_into('<H', ent, 26, first_cl & 0xFFFF)
        struct.pack_into('<I', ent, 28, size & 0xFFFFFFFF)
        return ent

    def find_free_slot(self, dir_first):
        """Return (cluster, offset) of a free 32-byte slot, extending if needed."""
        clusters = self.chain(dir_first)
        if not clusters:
            raise ValueError('directory chain %d is empty' % dir_first)
        for cl in clusters:
            data = self.read_cluster(cl)
            for off in range(0, len(data), DIR_ENTRY):
                if data[off] in (0x00, 0xE5):
                    return cl, off
        # full: append a fresh cluster to the directory chain
        new_cl = self.allocate(1)
        self.fat_set(clusters[-1], new_cl)
        return new_cl, 0

    def add_entry(self, dir_first, name11, attr, first_cl=0, size=0):
        cl, off = self.find_free_slot(dir_first)
        data = bytearray(self.read_cluster(cl))
        data[off:off + DIR_ENTRY] = self.dirent(name11, attr, first_cl, size)
        self.write_cluster(cl, bytes(data))

    def make_dir(self, parent_first, name11, parent_cluster_for_dotdot):
        new_cl = self.allocate(1)
        body = bytearray(self.bytes_per_cluster)
        body[0:DIR_ENTRY] = self.dirent(b'.', ATTR_DIR, new_cl)
        body[DIR_ENTRY:2 * DIR_ENTRY] = self.dirent(
            b'..', ATTR_DIR, parent_cluster_for_dotdot)
        self.write_cluster(new_cl, bytes(body))
        self.add_entry(parent_first, name11, ATTR_DIR, new_cl, 0)
        return new_cl

    def find_entry(self, dir_first, name11):
        """Return the raw 32-byte entry named `name11` in this directory, or None."""
        for cl in self.chain(dir_first):
            data = self.read_cluster(cl)
            for off in range(0, len(data), DIR_ENTRY):
                ent = data[off:off + DIR_ENTRY]
                if ent[0] == 0x00:
                    return None                     # end of directory
                if ent[0] == 0xE5 or ent[11] == 0x0F or ent[11] & 0x08:
                    continue
                if bytes(ent[0:11]) == name11:
                    return bytes(ent)
        return None

    # -- write-back ---------------------------------------------------------
    def flush(self):
        packed = struct.pack('<%dI' % self.fat_entries, *self.fat)
        packed = packed.ljust(self.fat_bytes, b'\x00')
        for i in range(self.nfats):
            off = (self.reserved + i * self.fatsz) * self.bps
            self.img[off:off + self.fat_bytes] = packed
        # FSInfo: free-cluster count + next-free hint
        if self.fsinfo_sec:
            used = len(self.used_clusters())
            free = (self.max_cluster - 1) - used      # clusters 2..max_cluster
            base = self.fsinfo_sec * self.bps
            struct.pack_into('<I', self.img, base + 488, free)
            nxt = next((cl for cl in range(2, self.max_cluster + 1)
                        if self.fat_get(cl) == FAT_FREE), 0xFFFFFFFF)
            struct.pack_into('<I', self.img, base + 492, nxt)
        with open(self.path, 'wb') as fh:
            fh.write(self.img)


def name11(name):
    """8.3 on-disk name for a simple name (no extension here: 'hello')."""
    base, _dot, ext = name.upper().partition('.')
    return (base[:8].ljust(8) + (ext[:3].ljust(3) if ext else '   ')).encode('ascii')


def split_guest_path(path):
    return [p for p in path.strip('/').split('/') if p]


def inject_file(image_path, local_path, guest_path):
    """Put `local_path` into the FAT32 image at `guest_path` (creating dirs)."""
    vol = Fat32Volume(image_path)
    parts = split_guest_path(guest_path)
    if not parts:
        raise ValueError('empty guest path')
    with open(local_path, 'rb') as fh:
        payload = fh.read()

    cur = vol.root_cluster
    # every component except the last must be a directory, created if missing
    for comp in parts[:-1]:
        key = name11(comp)
        ent = vol.find_entry(cur, key)
        if ent is None:
            cur = vol.make_dir(cur, key,
                               0 if cur == vol.root_cluster else cur)
        else:
            if not (ent[11] & ATTR_DIR):
                raise ValueError('%s exists but is not a directory' % comp)
            cur = struct.unpack_from('<H', ent, 26)[0] | \
                (struct.unpack_from('<H', ent, 20)[0] << 16)

    clusters_needed = max(1, (len(payload) + vol.bytes_per_cluster - 1)
                          // vol.bytes_per_cluster)
    first = vol.allocate(clusters_needed)
    for i, cl in enumerate(vol.chain(first)):
        chunk = payload[i * vol.bytes_per_cluster:(i + 1) * vol.bytes_per_cluster]
        vol.write_cluster(cl, chunk)
    vol.add_entry(cur, name11(parts[-1]), ATTR_ARCHIVE, first, len(payload))
    vol.flush()
    return len(payload), clusters_needed


def read_file_back(image_path, guest_path):
    """Independent read-back through the FAT chain (the gate's own parser)."""
    vol = Fat32Volume(image_path)
    parts = split_guest_path(guest_path)
    cur = vol.root_cluster
    ent = None
    for comp in parts:
        ent = vol.find_entry(cur, name11(comp))
        if ent is None:
            raise ValueError('component %r not found in the image' % comp)
        first = struct.unpack_from('<H', ent, 26)[0] | \
            (struct.unpack_from('<H', ent, 20)[0] << 16)
        if comp != parts[-1]:
            if not (ent[11] & ATTR_DIR):
                raise ValueError('component %r is not a directory' % comp)
            cur = first
    size = struct.unpack_from('<I', ent, 28)[0]
    chain = vol.chain(struct.unpack_from('<H', ent, 26)[0] |
                      (struct.unpack_from('<H', ent, 20)[0] << 16))
    data = b''.join(vol.read_cluster(cl) for cl in chain)[:size]
    return data, size, chain


def fat32_geometry(image_path):
    v = Fat32Volume(image_path)
    return {
        'bytes_per_sector': v.bps, 'sectors_per_cluster': v.spc,
        'reserved': v.reserved, 'nfats': v.nfats, 'fatsz': v.fatsz,
        'totsec': v.totsec, 'data_start': v.data_start,
        'clusters': v.max_cluster - 1, 'root_cluster': v.root_cluster,
        'fsinfo_sector': v.fsinfo_sec,
    }


# ===========================================================================
# fixture
# ===========================================================================
def run(cmd, cwd=ROOT, timeout=600):
    return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True,
                          timeout=timeout)


def build_fixture(rebuild_elf=True):
    """ELF -> FAT32 volume with /system/bin/hello; returns a list of checks."""
    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))

    py = sys.executable
    # 1. the ELF (and its own host-side verification)
    if rebuild_elf or not os.path.exists(ELF_LOCAL):
        r = run([py, os.path.join(ROOT, 'tools', 'mkbigelf.py')])
        check('tools/mkbigelf.py built the fixture', r.returncode == 0,
              (r.stdout + r.stderr).strip().splitlines()[-1] if (r.stdout or r.stderr) else '')
        for line in r.stdout.strip().splitlines():
            if line.startswith('[bigelf]') or line.startswith('[mkbigelf]'):
                print('[fixture] ' + line)
    else:
        r = run([py, os.path.join(ROOT, 'tools', 'mkbigelf.py'), '--verify'])
        check('tools/mkbigelf.py re-verified the existing fixture',
              r.returncode == 0, r.stdout.strip().splitlines()[-1] if r.stdout else '')
    check('ELF artifact exists', os.path.exists(ELF_LOCAL), ELF_LOCAL)
    check('ELF manifest exists', os.path.exists(MANIFEST), MANIFEST)
    if not (os.path.exists(ELF_LOCAL) and os.path.exists(MANIFEST)):
        return checks, {}
    man = json.load(open(MANIFEST, encoding='utf-8'))
    elf_size = os.path.getsize(ELF_LOCAL)
    check('ELF is >1 MiB on disk (%d bytes)' % elf_size, elf_size > 1024 * 1024,
          str(elf_size))
    check("manifest says the data segment is >=1 MiB (%s bytes)"
          % man.get('data_size'), man.get('data_size', 0) >= 1024 * 1024,
          str(man.get('data_size')))

    # 2. a fresh FAT32 volume (mkfat32_testimg.py only writes build/fat32.img)
    r = run([py, os.path.join(ROOT, 'scripts', 'mkfat32_testimg.py')])
    check('scripts/mkfat32_testimg.py rebuilt the FAT32 fixture',
          r.returncode == 0 and os.path.exists(FAT32_PLAIN),
          (r.stdout + r.stderr).strip().splitlines()[-1] if (r.stdout or r.stderr) else '')
    shutil.copy2(FAT32_PLAIN, FAT32_IMAGE)

    # 3. inject the ELF at /system/bin/hello
    try:
        written, nclusters = inject_file(FAT32_IMAGE, ELF_LOCAL, GUEST_ELF_PATH)
        check('ELF injected into the FAT32 image at %s' % GUEST_ELF_PATH, True,
              '%d bytes, %d clusters' % (written, nclusters))
    except Exception as e:                                   # noqa: BLE001
        check('ELF injected into the FAT32 image at %s' % GUEST_ELF_PATH, False,
              repr(e))
        return checks, man

    # 4. read it back through the FAT chain (independent parser)
    try:
        data, size, chain = read_file_back(FAT32_IMAGE, GUEST_ELF_PATH)
    except Exception as e:                                   # noqa: BLE001
        check('the image reads back through FAT', False, repr(e))
        return checks, man
    want = open(ELF_LOCAL, 'rb').read()
    check('read-back size matches the ELF on disk', size == len(want),
          '%d != %d' % (size, len(want)))
    check('read-back sha256 matches the ELF on disk',
          hashlib.sha256(data).hexdigest() == hashlib.sha256(want).hexdigest())
    check('the FAT chain is long enough for the payload',
          len(chain) * SECTOR >= len(want),
          '%d clusters x %d B' % (len(chain), SECTOR))
    check('every cluster in the chain is inside the volume',
          all(2 <= cl <= 4096 * 1024 for cl in chain) and len(chain) > 0)

    # 5. volume consistency after the injection
    vol = Fat32Volume(FAT32_IMAGE)
    used = vol.used_clusters()
    free = (vol.max_cluster - 1) - len(used)
    fsinfo_base = vol.fsinfo_sec * vol.bps
    fsinfo_free = struct.unpack_from('<I', vol.img, fsinfo_base + 488)[0]
    check('FSInfo free-cluster count matches the FAT', fsinfo_free == free,
          'fsinfo=%d fat=%d' % (fsinfo_free, free))
    fat2_off = (vol.reserved + vol.fatsz) * vol.bps
    check('the two FAT copies are identical',
          vol.img[vol.fat_off:vol.fat_off + vol.fat_bytes] ==
          vol.img[fat2_off:fat2_off + vol.fat_bytes])
    root = vol.chain(vol.root_cluster)
    check('root directory chain is intact (root cluster marked allocated)',
          len(root) >= 1 and vol.fat_get(vol.root_cluster) != FAT_FREE,
          'root=%d chain=%r' % (vol.root_cluster, root[:4]))
    sys_ent = vol.find_entry(vol.root_cluster, name11('system'))
    check('SYSTEM/ directory entry exists',
          sys_ent is not None and bool(sys_ent[11] & ATTR_DIR))
    if sys_ent is not None:
        sys_cl = struct.unpack_from('<H', sys_ent, 26)[0] | \
            (struct.unpack_from('<H', sys_ent, 20)[0] << 16)
        bin_ent = vol.find_entry(sys_cl, name11('bin'))
        check('BIN/ directory entry exists under SYSTEM/',
              bin_ent is not None and bool(bin_ent[11] & ATTR_DIR))
        if bin_ent is not None:
            bin_cl = struct.unpack_from('<H', bin_ent, 26)[0] | \
                (struct.unpack_from('<H', bin_ent, 20)[0] << 16)
            hel_ent = vol.find_entry(bin_cl, name11('hello'))
            check('HELLO file entry exists under /SYSTEM/BIN',
                  hel_ent is not None and not (hel_ent[11] & ATTR_DIR))
            if hel_ent is not None:
                check('HELLO entry size matches the ELF',
                      struct.unpack_from('<I', hel_ent, 28)[0] == len(want),
                      str(struct.unpack_from('<I', hel_ent, 28)[0]))
    check('data-segment checksum in the manifest is well formed',
          re.fullmatch(r'0x[0-9a-f]{8}', man.get('data_csum', '')) is not None,
          str(man.get('data_csum')))
    return checks, man


# ===========================================================================
# QEMU gate
# ===========================================================================
def type_letters(text):
    """sendkey tokens for one shell command (qemu_boot.ps1 splits on ';')."""
    key = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', ':': 'shift-semicolon',
           '_': 'shift-minus'}
    out = []
    for ch in text:
        if ch in key:
            out.append(key[ch])
        elif ch.isalpha() and ch.isupper():
            out.append('shift-' + ch.lower())      # bare "H" is lost by PS/2
        else:
            out.append(ch)
    out.append('ret')
    return out


def after_command(log, command):
    """Text the guest printed after `command` was echoed, up to the next prompt.

    The serial log echoes every typed command at the prompt, so the block after
    a command is exactly that command's output - the only reliable way to say
    "this line came from that command" in one flat transcript.
    """
    marker = 'user@suturekernel:~$ ' + command
    idx = log.find(marker)
    if idx < 0:
        return ''
    rest = log[idx + len(marker):]
    end = rest.find('user@suturekernel:~$ ')
    return rest if end < 0 else rest[:end]


def gate_commands():
    """The exact shell command lines the gate types, in order."""
    vol_dir = GUEST_VOL_PATH.rsplit('/', 1)[0]
    return ['ls ' + vol_dir, 'stat ' + GUEST_VOL_PATH,
            '%s %s' % (GUEST_CMD, GUEST_ELF_PATH), OLD_CMD]


def all_echoes_typed(log):
    """True when every typed command came back intact in the shell echo.

    SutureOS' shell reads a 64-byte keyboard ring; if the guest is still busy
    after printing the prompt and the host keeps sending, the oldest keys are
    dropped and a command is silently mangled (observed once: `ls /mnt/fat/...`
    arrived as `t/system/bin/hello`). A mangled run says nothing about the
    kernel, so the gate retries instead of reporting a false FAIL."""
    return all('user@suturekernel:~$ ' + c in log for c in gate_commands())


def run_qemu(iso, monitor_port, after_keys, key_delay=KEY_DELAY_MS):
    if os.path.exists(SERIAL):
        os.remove(SERIAL)
    with open(QEMU_ARGS, 'w', encoding='ascii', newline='') as fh:
        fh.write('-cdrom %s -boot d -smp 2 -no-reboot -no-shutdown '
                 '-drive id=adisk,file=build/fat32_ata.img,format=raw,if=ide\n'
                 % os.path.relpath(iso, ROOT).replace('\\', '/'))
    # Evidence commands first: they prove the *fixture* is visible through the
    # kernel's own FAT32 driver before the loader is asked to do anything.
    keys = []
    for cmd in gate_commands():
        keys += type_letters(cmd)
    r = run(['powershell', '-NoProfile', '-File', QEMU_BOOT,
             '-SerialLog', 'build/serial_elfexec.log',
             '-ArgFile', 'build/qemu_elfexec.args',
             '-BootWaitSeconds', str(BOOT_WAIT_SECONDS),
             '-KeyDelayMs', str(key_delay),
             '-Keys', ';'.join(keys),
             '-AfterKeysSeconds', str(after_keys),
             '-MonitorPort', str(monitor_port)], timeout=after_keys + 400)
    log = ''
    if os.path.exists(SERIAL):
        log = open(SERIAL, encoding='utf-8', errors='replace').read()
    return log, r


def gate_checks(log, man):
    checks = []

    def check(name, cond, detail=''):
        checks.append((name, bool(cond), detail))

    expected_csum = man.get('data_csum', '')
    expected_csum2 = man.get('data2_csum', '')
    expected_size = man.get('data_size', 0)
    expected_size2 = man.get('data2_size', 0)
    check('guest reached the shell prompt', 'user@suturekernel:~$ ' in log)
    check('no kernel PANIC',
          'PANIC' not in log.upper().replace('NO PANIC', ''))
    check('the FAT32 volume is mounted at %s' % MOUNT_POINT,
          'FAT32 volume auto-mounted at %s' % MOUNT_POINT in log)
    # The fixture must not upset the volume: the kernel's own FAT32 self-tests
    # still have to pass on the image the gate injected a 1.1 MiB file into.
    check('FAT32 ops self-test still passes on the injected volume',
          '[fat32] ops self-test PASS' in log)
    check('FAT32 LFN self-test still passes on the injected volume',
          '[fat32] lfn self-test PASS' in log)
    # The kernel's FAT32 driver must see the injected file itself - this is the
    # boundary between "fixture is wrong" and "loader is missing".
    ls_out = after_command(log, 'ls ' + GUEST_VOL_PATH.rsplit('/', 1)[0])
    check("the kernel lists the injected file ('ls %s')"
          % GUEST_VOL_PATH.rsplit('/', 1)[0],
          'HELLO' in ls_out.upper(), ls_out.strip().splitlines()[:3])
    stat_out = after_command(log, 'stat ' + GUEST_VOL_PATH)
    check('the kernel stats the injected ELF as a %d-byte file' % len(
        open(ELF_LOCAL, 'rb').read()), 'Size: %d bytes' % len(
        open(ELF_LOCAL, 'rb').read()) in stat_out,
          stat_out.strip().splitlines()[:4])
    check('the guest ran the disk ELF (%s %s)' % (GUEST_CMD, GUEST_ELF_PATH),
          RESULT_TAG in log or '[bigelf]' in log)
    check('the disk ELF printed RESULT PASS', RESULT_TAG in log)
    m = re.search(r'\[bigelf\] RESULT PASS csum=(0x[0-9a-fA-F]{8})'
                  r'(?: csum2=(0x[0-9a-fA-F]{8}))?', log)
    check('the guest checksum is present', m is not None)
    if m:
        check('the guest checksum equals the host recomputation (%s)'
              % expected_csum, m.group(1).lower() == expected_csum.lower(),
              '%s != %s' % (m.group(1), expected_csum))
        check('the guest data2 checksum is present', m.group(2) is not None)
        if m.group(2):
            check('the guest data2 checksum equals the host recomputation (%s)'
                  % expected_csum2,
                  m.group(2).lower() == expected_csum2.lower(),
                  '%s != %s' % (m.group(2), expected_csum2))
    d = re.search(r'\[bigelf\] data=(\d+) bytes d2=(\d+) rodata=(\w+) bss=(\w+)',
                  log)
    check('the guest reported the data sizes and the rodata/bss checks',
          d is not None)
    if d:
        check('the guest saw %d bytes of data segment' % expected_size,
              int(d.group(1)) == expected_size, d.group(1))
        check('the guest saw %d bytes of the non-adjacent data2 segment'
              % expected_size2, int(d.group(2)) == expected_size2, d.group(2))
        check('the guest read .rodata intact', d.group(3) == 'OK', d.group(3))
        check('the guest found .bss zeroed by the loader', d.group(4) == 'OK',
              d.group(4))
    check('the old built-in blob path still works (%s)' % OLD_CMD,
          OLD_TAG in log)
    check('the old blob exited cleanly',
          re.search(r'run: hello exited with 0', log) is not None)
    check('no [bigelf] FAIL in the log', '[bigelf] RESULT FAIL' not in log)
    # the loader (k-mem's side) may log; surface it instead of asserting a
    # string we do not own.
    elf_logs = [ln for ln in log.splitlines()
                if re.search(r'\[(elf|elfexec|loader|exec)\]', ln)]
    if elf_logs:
        for ln in elf_logs[:12]:
            print('[guest] ' + ln)
    return checks, elf_logs


# ===========================================================================
# main
# ===========================================================================
def report(checks, title):
    failed = [c for c in checks if not c[1]]
    for name, ok, detail in checks:
        print('  [%s] %s%s' % ('ok' if ok else 'FAIL', name,
                               ('  (%s)' % detail) if (detail and not ok) else ''))
    print('[elfexec] %s checks=%d ok=%d fail=%d'
          % (title, len(checks), len(checks) - len(failed), len(failed)))
    return len(failed)


def main():
    ap = argparse.ArgumentParser(description='SutureOS W5 disk-ELF gate')
    ap.add_argument('--fixture-only', action='store_true',
                    help='build and verify the fixture, do not boot QEMU')
    ap.add_argument('--iso', default=os.path.join('build', 'sutureos.iso'),
                    help='ISO to boot (default build/sutureos.iso)')
    ap.add_argument('--monitor-port', type=int, default=DEFAULT_MONITOR_PORT)
    ap.add_argument('--after-keys', type=int, default=AFTER_KEYS_SECONDS,
                    help='seconds to wait for the guest after the last key')
    ap.add_argument('--key-delay', type=int, default=KEY_DELAY_MS,
                    help='milliseconds between injected keys (raise it if the '
                         'shell mangling above keeps appearing)')
    ap.add_argument('--attempts', type=int, default=3,
                    help='retry the QEMU run this many times: a killed QEMU or '
                         'a mangled key sequence must not be reported as a '
                         'kernel failure')
    ap.add_argument('--skip-fixture', action='store_true',
                    help='reuse the injected build/fat32_ata.img')
    args = ap.parse_args()

    if not args.skip_fixture:
        print('[elfexec] building the fixture (mkbigelf + mkfat32 + inject)')
        fchecks, man = build_fixture()
        nfail = report(fchecks, 'fixture')
        if nfail:
            print('[elfexec] RESULT: FAIL (the fixture itself is broken - '
                  'do not blame the kernel before fixing it)')
            return 1
        print('[elfexec] fixture OK: %d checks' % len(fchecks))
    else:
        for path, what in ((MANIFEST, 'ELF manifest'),
                           (FAT32_IMAGE, 'injected FAT32 image')):
            if not os.path.exists(path):
                print('[elfexec] --skip-fixture needs %s (%s missing)'
                      % (what, path))
                return 1
        man = json.load(open(MANIFEST, encoding='utf-8'))
        print('[elfexec] reusing build/fat32_ata.img')

    print('[elfexec] fixture contract: %s' % man.get('result_line', '?'))
    print('[elfexec] fixture: %d bytes sha256=%s'
          % (os.path.getsize(ELF_LOCAL), hashlib.sha256(
              open(ELF_LOCAL, 'rb').read()).hexdigest()))

    if args.fixture_only:
        print('[elfexec] RESULT: PASS (fixture self-proof only; QEMU gate not run)')
        return 0

    iso = args.iso if os.path.isabs(args.iso) else os.path.join(ROOT, args.iso)
    if not os.path.exists(iso):
        print('[elfexec] missing ISO: %s (run scripts/build.py + build_iso.py first)'
              % iso)
        return 1

    log = ''
    gchecks = []
    typed_ok = False
    attempts = max(1, args.attempts)
    for attempt in range(1, attempts + 1):
        if attempt > 1:
            print('[elfexec] attempt %d/%d' % (attempt, attempts))
        log, r = run_qemu(iso, args.monitor_port, args.after_keys,
                          args.key_delay)
        if 'user@suturekernel:~$ ' not in log:
            print('[elfexec] QEMU did not reach the shell prompt')
            continue
        if not all_echoes_typed(log):
            missing = [c for c in gate_commands()
                       if 'user@suturekernel:~$ ' + c not in log]
            print('[elfexec] typed commands were mangled (lost keys): %r - '
                  'this is a host/guest timing issue, not a kernel verdict'
                  % (missing,))
            continue
        typed_ok = True
        gchecks, _ = gate_checks(log, man)
        if not [c for c in gchecks if not c[1]]:
            break
        break

    if not typed_ok:
        print('[elfexec] RESULT: FAIL (could not type the gate commands '
              'reliably in %d attempt(s); the run is inconclusive - re-run when '
              'the machine is idle, or raise --key-delay)' % attempts)
        return 1

    # the volume is dirty after the boot (the FAT32 self-test writes to it):
    # prove the injected file itself is still intact.
    post = []
    try:
        data, size, _chain = read_file_back(FAT32_IMAGE, GUEST_ELF_PATH)
        want = open(ELF_LOCAL, 'rb').read()
        post.append(('the ELF is still intact in the volume after the boot',
                     size == len(want) and
                     hashlib.sha256(data).hexdigest() ==
                     hashlib.sha256(want).hexdigest(),
                     '%d bytes' % size))
    except Exception as e:                                   # noqa: BLE001
        post.append(('the ELF is still intact in the volume after the boot',
                     False, repr(e)))

    print('[elfexec] serial log: %s (%d bytes)' % (SERIAL,
                                                   os.path.getsize(SERIAL)
                                                   if os.path.exists(SERIAL) else 0))
    nfail = report(gchecks + post, 'gate')
    if nfail and RESULT_TAG not in log:
        print('[elfexec] note: the disk-ELF loader is a W1 deliverable '
              '(kernel/syscall/loader.c + ring3.c). A missing/unknown command '
              'here means the kernel side has not landed yet.')
        tail = [ln for ln in log.splitlines() if ln.startswith('runbig') or
                'no such' in ln or 'unknown' in ln.lower()]
        for ln in tail[:6]:
            print('[guest] ' + ln)
    print('[elfexec] RESULT:', 'PASS' if nfail == 0 else 'FAIL')
    return 0 if nfail == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
