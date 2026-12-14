"""Pin the FR4 payload expected from the running BMC without putting it in SRAM."""
import hashlib
from pathlib import Path
import struct
import sys

data = Path(sys.argv[1]).read_bytes()
magic, version, board = struct.unpack('<4sI4s', data[-12:])
if (magic != b'TKV1' or board != b'FR4\0' or not 0 < version < 0xffffffff
        or not 12 < len(data) <= 63488 or len(data) % 4):
    raise SystemExit('invalid FR4 image')
digest = ','.join(map(str, hashlib.sha256(data).digest()))
Path(sys.argv[2]).write_text(f'#define FR4_VERSION {version}u\n#define FR4_LENGTH {len(data)}u\n'
                            f'#define FR4_HASH {{ {digest} }}\n')
