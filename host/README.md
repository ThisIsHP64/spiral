# spiral_host

Host-side tooling that reads the iPhone 4S 5.1.1 (9B206) IPSW layer by layer and generates the installer manifest. It needs Python 3.11+ and `cryptography`. It never mounts anything and doesn't depend on the OS's HFS+ driver.

## What the manifest is

The manifest tells the on-device installer how to rebuild Siri's files from the user's own download of Apple's IPSW. It contains only **numbers and paths**: byte ranges, chunk tables, offsets, modes, hashes, and the opcodes and pointer values generated when rebuilding the one shared-cache image. Every byte of Apple content is a `copy` range, so the package ships none of it. `tests/test_firmware.py` enforces this.

Layers, outermost first:

| Layer | Module | Notes |
|---|---|---|
| zip member | `zipmember.py` | the rootfs is deflated, so the device must inflate it from the start |
| FileVault v2 (`encrcdsa`) | `filevault.py` | 4 KiB chunks with per-chunk IVs, so chunks decrypt independently |
| UDIF (`koly`, `blkx`) | `udif.py` | zlib chunks, expanded on demand |
| Apple partition map | `apm.py` | finds the HFSX partition |
| HFS+/HFSX | `hfs.py` | catalog, extents overflow, attributes B-trees; maps files to volume byte ranges |
| decmpfs | `decmpfs.py` | type 3 (inline) and type 4 (resource fork), which covers every Siri binary |
| dyld_v1 cache | `dyldcache.py`, `extract.py` | rebuilds `SpringBoard.assistantUIBundle` as a standalone dylib |

`simulate.py` is a reference implementation of the device pipeline. It rebuilds every entry from only the manifest and the raw IPSW in one forward pass, and checks each SHA-256.

## Usage

```sh
cd host
python3 -m spiral_host build --ipsw ../assets/firmware/iPhone4,1_5.1.1_9B206_Restore.ipsw \
    --key-file ../assets/firmware/keys.txt --work /tmp/spiral-work --out ../build/manifest.json
python3 -m spiral_host verify --ipsw ../assets/firmware/iPhone4,1_5.1.1_9B206_Restore.ipsw \
    --manifest ../build/manifest.json
```

`--work` receives the extracted rootfs dmg (about 790 MB), which later runs reuse.

## Tests

```sh
cd host
python3 -m unittest discover -s tests -t .
```

The firmware tests skip unless the IPSW and key are present. Override their locations with `SPIRAL_IPSW`, `SPIRAL_KEY_FILE` and `SPIRAL_WORK`.

## Current numbers (9B206)

1,647 entries (944 files, 663 directories, 40 symlinks) from 4.9 MB of volume data in 102 UDIF chunks (17.7 MB compressed). The last chunk needed is about 784.8 MB into the 787 MB member, so the device effectively streams the whole rootfs once. The downloaded range starts at the member (byte 34,572,425 of the IPSW), so the earlier ramdisks are skipped.
