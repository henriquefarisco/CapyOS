# CapyFS v3 (`CPY3`) — Scientific Architecture, Security Proofs & Comparative Engineering

## 1. Executive Motivation

`CapyFS v3` (`magic = 0x33595043`, `"CPY3"`) is CapyOS's 64-bit, extent-based, cryptographically Merkle-authenticated filesystem designed to serve everything from resident sub-128-byte system configuration files up to multi-gigabyte AI model packs (`FunctionGemma 270M` 584 MB and beyond) and multi-terabyte encrypted volumes across bare metal, VMware, QEMU, and Hyper-V Generation 2 (4K physical VHDX over VMBus).

Prior to this architecture (`CapyOS <= 0.12.1`), `CapyFS v2` (`NRFS`) suffered from four structural ceilings uncovered during `FunctionGemma` integration:

1. **First-Mount Journal Overlap on Volumes >= 4 GiB**: `capyfs_format` set `data_start = inode_start + inode_table_blocks` without reserving space for the 32-block WAL, while `capyfs_journal_mount_hook` formatted `[data_start - 32, data_start)` whenever `data_start >= 34` — overwriting `bmap`, `imap`, and `inode_table` on 4 GiB+ volumes (`bad-bitmap`), and under-counting `inode_table_blocks` whenever `inode_count > 168` (`72`-byte packed inode vs `56` inodes/block).
2. **Hyper-V VMBus Write Amplification**: 4 KiB unbatched `bulk` writes decomposed through `chunk_wrapper` into `8 × 512 B` logical writes on `phys_block_size = 4096` VHDX disks, triggering `8 × (4 KiB Read + 4 KiB Write)` RMW cycles × 5 synchronous metadata/zero/data writes = **80 synchronous VMBus SRBs per 4 KiB** (~12,000,000 SRBs for 584 MB).
3. **32-Bit Size/Offset & Static 128-Inode Ceiling**: Regular files capped at `4.05 MiB` (`12` direct + `1,024` indirect blocks); `CAPYFS_INODE_BULK` capped at `4 GiB - 1 B`; volume formatting hardcoded `128` inodes.
4. **Unbounded `fsck` Heap Scaling & Malleable Encryption**: `fsck` allocated full-volume bitmaps in RAM ($O(N)$ with disk blocks), and AES-XTS-256 volume encryption without authenticated filesystem pointers could not detect silent bit-rot, misdirected writes, or offline ciphertext replay.

---

## 2. Scientific Comparison Against NTFS, APFS, ZFS, Btrfs, XFS & bcachefs

| Dimension | **NTFS** (Windows) | **APFS** (macOS) | **ZFS / Btrfs** | **CapyFS v3 (`CPY3`)** |
| :--- | :--- | :--- | :--- | :--- |
| **Max File / Volume Size** | 16 TiB–8 PiB (64-bit) | 8 EiB (64-bit) | 16 EiB / 16 EiB | **16 EiB logical / 16 TiB per 4K block_device** (64-bit on-disk structures) |
| **Small-File Latency (`<= 128 B`)** | **0 extra IOPS** (MFT resident attribute) | **>= 1 extra 4 KiB block** (no inline data in inode!) | Bonus-buffer / inline leaf | **0 extra blocks, 0 extra IOPS** (`CAPYFS_V3_FORK_INLINE` inside 256 B inode) |
| **Large-File Addressing** | Runlist extents in MFT | B-Tree of extents | Indirect / Extent B-Tree | **Hybrid**: 4 inline extents in inode (`<= 256 KiB` dense or multi-GiB sparse) -> **3-level Merkle Extent B+Tree** |
| **Metadata Integrity** | Redundant MFT header + `$LogFile` WAL | Fletcher-64 on metadata **only** | Full Merkle tree (SHA-256 / BLAKE3 / xxHash) | **Full Keyed `HMAC-SHA256` + `CRC32C` Merkle Tree** (`Super -> AG -> Inode -> B+Tree -> Data`) |
| **User Data Bit-Rot & Replay Defense** | **None** (silent corruption returned to app) | **None on user data!** (Fletcher-64 is metadata-only; silent data bit-rot undetected) | End-to-end parent-pointer data checksums | **Keyed `HMAC-SHA256-64` (`data_mac[8]`) per 64 KiB extent** stored in parent inode/B+Tree leaf |
| **Cryptographic Threat Model** | BitLocker (XTS/CBC — malleable to offline replay/bitflip) | Per-extent AES-XTS (malleable without data MAC!) | ZFS native AES-GCM/CCM | **AES-XTS-256 confidentiality + HKDF-separated `HMAC-SHA256` Merkle authentication** (defeats bit-rot, cut-and-paste & offline replay) |
| **Crash Consistency** | `$LogFile` ARIES redo/undo WAL | Container Checkpoint CoW (`nx_superblock_t` ring) | Uberblock TXG CoW + ZIL | **Generation-Gated Data & B+Tree CoW (`birth_txg`) + Deferred Extent Retirement + Dual Ping-Pong Superblocks (`LBA 0/1` + Tail `N-1`)** |
| **Copy-on-Write Clones (`reflink`)** | Block cloning (Server ReFS, **not** classic NTFS) | `clonefile(2)` extent sharing | Dedup / `FICLONE` | **`vfs_clonefile()` $O(\text{extents})$ zero-copy CoW `reflink`** with per-AG authenticated refcount table |
| **Directory Lookup & DoS Resistance** | B-Tree sorted by UTF-16 (unkeyed) | B-Tree indexed by unkeyed hash | ZAP / unkeyed CRC32c B-Tree | **Keyed `SipHash-2-4(K_dir, name)` + 50-slot 1-byte header fingerprint array** (L1-cache scan, collision-DoS immune) |
| **Inode Capacity Scaling** | Dynamic MFT growth | Dynamic object-map B-Tree | Dynamic inode allocation | **Dynamic 64-inode (`16 KiB`) chunks per 128 MiB AG** (`8,192` inodes/AG = `65,536` inodes/GiB, 0 upfront waste) |
| **Offline `fsck` Memory Complexity** | `chkdsk` $O(\text{inodes} + \text{clusters})$ | `fsck_apfs` $O(\text{container objects})$ (high RAM on large snapshots) | Scrub $O(1)$ RAM, offline repair high RAM | **Strictly bounded `<= 256 KiB` heap (`~152 KiB` measured on 64 GiB!)** via 32-AG (`4 GiB`) streaming window passes |

### Why CapyFS v3 Scientifically Surpasses Both NTFS and APFS on Their Weaknesses
1. **Against NTFS**: NTFS lacks user-data cryptographic authentication (silent bit-rot or offline disk tampering corrupts user files undetected), lacks native `clonefile` CoW reflinks, and suffers MFT/runlist fragmentation under heavy churn. CapyFS v3 provides **end-to-end keyed Merkle authentication over both metadata and user data**, **$O(\text{extents})$ CoW reflinks**, **Ping-Pong atomic epoch superblocks**, and **$O(1)$ hierarchical bitmap summary allocation** while matching NTFS's zero-IOPS **resident inline data** for small files.
2. **Against APFS**: APFS omits user-data checksums (only checksumming metadata with non-cryptographic Fletcher-64), omits resident inline small-file data inside inodes (forcing a minimum 4 KiB allocation per tiny file), and suffers heavy read-IOPS degradation on virtualized/rotational media due to full object-map B-Tree indirection on every write. CapyFS v3 authenticates **every data extent with keyed `HMAC-SHA256-64`**, embeds **`<= 128 B` files directly in the 256-byte inode (`0` blocks)**, maps extents directly to physical LBAs (avoiding APFS `omap` double lookup), and bounds `fsck` repair to **`<= 256 KiB` RAM**.

---

## 3. On-Disk Geometry & Disjointness Invariant

Every CapyFS v3 volume of $N$ 4 KiB blocks enforces strict physical partition disjointness:

$$
[0, 1]_{\text{Super A/B}} \;\sqcup\; [2,\; 2 + L_{\text{intent}})_{\text{Intent WAL}} \;\sqcup\; \bigsqcup_{g=0}^{G-1} [\text{AG}_g) \;\sqcup\; \{N - 1\}_{\text{Super Tail}}
$$

- **Superblocks (`struct capy_super_v3`, 512 B)**:
  - `LBA 0` (Slot A, written on even `txg`), `LBA 1` (Slot B, written on odd `txg`), and `LBA N-1` (Tail mirror).
  - Protected by `CRC32C` + 256-bit `HMAC-SHA256(K_meta, super)` and `root_tree_mac[16]` (Merkle root over all `ag_count` AG headers).
  - Mount probes `{0, 1, N-1}` and selects the valid authenticated superblock with maximum `txg` — surviving any torn superblock write.
- **Allocation Groups (`CAPYFS_V3_AG_BLOCKS = 32,768` blocks = `128 MiB` per AG)**:
  - `ag_base + 0`: `struct capy_ag_header_v3` (4 KiB) — `summary_l1[8]` hierarchical free-space bitmask (`__builtin_ctzll` $O(1)$ search), up to `128` dynamic inode chunk pointers (`8,192` inodes/AG), `inode_alloc_bmap[128]`, `bmap_mac[16]`, `refcnt_mac[16]`, `ag_mac[16]`.
  - `ag_base + 1`: 4 KiB Block Allocation Bitmap (`32,768` bits).
  - `ag_base + 2`: `struct capy_reflink_block_v3` (4 KiB) — CoW reference counts for shared extents (`refcount >= 2`).
  - `ag_base + 3 .. span - 1`: Unified dynamic 4-block inode chunks (`16` × 256 B inodes/block = `64` inodes/chunk) and `1..16` block (`4..64 KiB`) authenticated file/B+Tree/directory extents.

---

## 4. Cryptographic Domain Separation & Merkle Authentication

When the volume root secret is installed (`install_journal_root_secret_from_key`), CapyFS v3 derives three independent keys bound to the volume's 128-bit `volume_uuid`:

- $K_{\text{meta}} = \text{HMAC-SHA256}(K_{\text{root}}, \text{"capyfs-v3-meta"} \parallel 0 \parallel \text{UUID})$
- $K_{\text{data}} = \text{HMAC-SHA256}(K_{\text{root}}, \text{"capyfs-v3-data"} \parallel 0 \parallel \text{UUID})$
- $K_{\text{dir}} = \text{Trunc}_{128}(\text{HMAC-SHA256}(K_{\text{root}}, \text{"capyfs-v3-dir"} \parallel 0 \parallel \text{UUID}))$

Every metadata object incorporates `(domain_id, object_id / phys_block)` into `HMAC-SHA256-128`, and every extent (`1..16` blocks, `<= 64 KiB`) stores `data_mac[8] = Trunc_64(HMAC-SHA256(K_data, phys_block || block_count || data))` in its parent inode or B+Tree leaf. Because `data_mac` is bound to `(phys_block, block_count)` rather than `ino`, `vfs_clonefile` (`reflink`) shares physical extents across files in $O(\text{extents})$ metadata time while preserving full Merkle tamper, cut-and-paste, and rollback detection.

---

## 5. Vectorized 64 KiB Storage Pipeline & Hyper-V Latency Elimination

Across both CapyFS v2 (`bulk`) and CapyFS v3, contiguous file transfers coalesce up to `16` blocks (`64 KiB`) through:

`vfs_write / vfs_read (64 KiB)` -> `CapyFS extent run` -> `crypt_aes_xts (16-block run)` -> `chunk_wrapper (16 chunks)` -> `offset_wrapper` -> `storvsc_block_write_run_ex / ahci_write_run_ex (128 × 512B or 16 × 4096B = 1 single 64 KiB GPA-direct VMBus SRB / PRDT)`

On Hyper-V Gen2 4K physical VHDX storage (`phys_block_size = 4096`, `logical_block_size = 512`), aligned `64 KiB` extent runs through `chunk_wrapper (4096 -> 512)` -> `storvsc_block` bypass 512 B Read-Modify-Write completely: deterministic driver-stack verification (`tests/drivers/test_storvsc_block.c`) confirms a single `64 KiB` `WRITE_10` VMBus SRB instead of `256` unbatched RMW SRBs (**`256×` reduction** per write pass, or **`512×`** compared against legacy block zero-fill + payload write), while cooperative yielding between `64 KiB` slices preserves desktop frame pacing (`compositor_stats::max_frame_delta_us`).

---

## 6. Crash-Consistent Overwrite CoW, Fail-Closed `fsck_v3` & Safe `v2 -> v3` Migration

- **Generation-Gated Copy-on-Write & Isolated I/O Buffers (`src/fs/capyfs/v3/capyfs_v3_btree.c`, `capyfs_v3_extents.c`)**: Overwriting any committed file extent allocates a fresh physical extent, authenticates and writes the new payload first, updates B+Tree nodes via `birth_txg`-gated Copy-on-Write, and defers freeing retired committed blocks until `v3_commit_super` persists the next epoch. Uncommitted crashes (`buffer_cache_invalidate` / power loss before `fsync`) preserve previously `fsync`ed file contents intact, and each read/write operation uses an isolated heap buffer so concurrent/interleaved reads cannot corrupt in-flight writes. Continuous dense `> 4 GiB` streaming writes (`4.30 GB`, `65,664` extents across `33` AGs and a 3-level Merkle B+Tree) are validated end-to-end in `tests/fs/test_capyfs_v3_extents_merkle.c`.
- **Bounded-RAM, Fail-Closed `fsck_v3` (`src/fs/fsck/fsck_v3_streaming.c`)**: Verifies the full Merkle hierarchy and scans/repairs physical block allocation in fixed windows of `32` AGs (`4 GiB` physical span = `128 KiB` bitmap window + `24 KiB` scratch = **`~153 KiB` total heap** on both `4 GiB` and `64 GiB` volumes). Before writing any repaired bitmap, `fsck_v3_repair` executes a complete read-only reference-completeness pass across all AG headers, inode chunks, inode MACs, and extent B+Tree nodes — aborting with zero disk writes if any read or MAC check fails so live file extents can never be freed from incomplete state.
- **Verified Non-Destructive Migrator (`src/fs/capyfs/v3/capyfs_migrate.c`)**: `capyfs_migrate_v2_to_v3(src_v2_dev, dst_v3_dev, &report)` snapshots the source v2 metadata SHA-256, runs a reversible backing-storage canary check (`verify_disjoint_storage`) to reject aliased or overlapping descriptors before `capyfs_v3_format` touches `LBA 0`, migrates directories, regular files, permissions, and `CAPYFS_INODE_BULK` assets into CapyFS v3, verifies every migrated file's SHA-256 readback, runs `fsck_v3_check`, and re-verifies that the source v2 image received zero writes.
