# Plan: read APFS images

Status: research only, nothing implemented. Forked from `darlinghq/darling-dmg` at
`9970e16` (2026-12-04), which is 42 commits ahead of the pin Darling `v0.1.20260608`
builds (`1a6de10`).

Why: `darling-dmg` reads `Apple_HFS`/`Apple_HFSX` partitions only. Anything Apple has
shipped for years is `Apple_APFS`, so `hdiutil attach Ghostty.dmg` attaches an empty
volume and every modern `.dmg` fails to install — with a misleading message
(`Error: No suitable partition found` / "the file is corrupt").

## Where the seam is

Read against upstream `9970e16`:

| Location | Today | Change |
|---|---|---|
| `src/DiskImage.cpp:30` | picks the first `Apple_HFS`/`Apple_HFSX` partition | detect `Apple_APFS` too, and pick a volume implementation by type |
| `src/HFSHighLevelVolume.{h,cpp}` | the API the front-ends actually use | factor an interface out of it |
| `src/main-fuse.cpp`, `src/main-hdiutil.cpp` | call `HFSHighLevelVolume` directly | call the interface |
| `src/MountPointName.cpp`, `src/LicenseAgreement.cpp` | HFS-shaped | leave alone for phase 1 |

The whole surface a volume has to provide is five calls (from `HFSHighLevelVolume`):

```cpp
std::map<std::string, struct stat> listDirectory(const std::string& path);
std::shared_ptr<Reader>            openFile(const std::string& path);
struct stat                        stat(const std::string& path);
std::vector<std::string>           listXattr(const std::string& path);
std::vector<uint8_t>               getXattr(const std::string&, const std::string&);
```

Everything above that (UDIF, GPT, decompression, caching, FUSE glue) is filesystem-
agnostic and does not change.

## Which APFS reader

**`libfsapfs`** (libyal) — LGPL-3.0, 439 stars, pushed 2026-12-04, packaged in
Ubuntu 24.04 as `libfsapfs-dev` (`20240429-2ubuntu1`).

Chosen over `apfs-fuse` (GPL-2.0-or-later, 2.2k stars but last push 2024-08-13):
a maintained library with a package beats vendoring a whole FUSE driver, and LGPL
linking keeps this project's GPL-3.0 clean as well as AGPL-3.0 consumers.

Two details that matter:

- `libfsapfs_container_open_file_io_handle()` takes read/seek callbacks, so the APFS
  container can be fed from this project's `Reader` **without extracting the DMG's
  payload to a temporary file**.
- `libfsapfs_container_is_locked()` makes encrypted volumes a clear error instead of
  garbage — phase 1 refuses them explicitly.

Verified on this host:

```
$ apt-get install apfsprogs libfsapfs-dev
$ dd if=/dev/zero of=test.apfs bs=1M count=64 && mkapfs test.apfs
$ file test.apfs
test.apfs: Apple File System (APFS), blocksize 4096
$ ./darling-dmg test.apfs /mnt
... 1) The file is corrupt.    ← the message this plan removes
```

`mkapfs` (from `linux-apfs/apfsprogs`, GPL-2.0, packaged as `apfsprogs`) means **CI can
build APFS fixtures on Linux with no Mac and no committed binaries.**

## Phases

**0 — fork hygiene (done, ~1 h).** `master` tracks upstream untouched; work on `apfs`.
Add CI that at least builds and runs the existing tests (`CacheTest`,
`DMGPartitionNamesTest`, `ReadPathTest`) on Ubuntu 24.04, so the APFS work has a floor.

**1 — detect APFS, fail honestly (~100 lines, upstreamable on its own).**
Recognise GPT type `7C3457EF-0000-11AA-AA11-00306543ECAC` and Apple partition map
`Apple_APFS`; replace "the file is corrupt" with "APFS volume, not supported by this
build". Test: an `mkapfs` image must produce that exact error. This is the first PR to
send upstream: small, obviously correct, independent of everything below.

**2 — read APFS behind the interface (~800–1500 lines).** `HighLevelVolume` interface,
`APFSHighLevelVolume` over `libfsapfs`, extent-backed `Reader` for file contents.
Scope: single volume, read-only, no snapshots, no encryption, case-sensitivity as APFS
reports it. CMake: `-DWITH_APFS=ON` so the dependency stays optional.

**3 — compressed files (~200 lines).** APFS uses `decmpfs` too; the existing
`HFSZlibReader`/decmpfs paths are reusable, which is why this is not phase 2.

**4 — `hdiutil` parity (~150 lines).** `content-hint` `Apple_APFS`, volume name and
`/dev/diskN sM` rows from the APFS volume, `MountPointName`, then `detach`.

**5 — fixtures and CI (~150 lines).** `mkapfs` images built at test time (empty, nested
directories, xattr, one 10 MiB file), plus one real-world sample fetched by URL with a
pinned sha256 (`Ghostty.dmg`, 33 MiB) — never committed to the repository.

## Effort, and what it does not buy

Order of 2k lines total, in 2–3 reviewable PRs. The risk is not the glue, it is that
APFS moves (snapshots, case-insensitivity, `decmpfs`, new volume roles) and this fork
would own that forever.

It buys **installation**, not **execution**. With APFS working, `Ghostty.dmg` mounts and
installs; Ghostty still dies at dyld on `AppIntents`, `SwiftUI`, `Combine` and six Swift
runtime libraries that Darling does not implement. Worth doing only if "user brings a
`.dmg`" is a requirement; irrelevant to "macOS apps run".

## Upstream strategy

Two PRs, in this order, both to `darlinghq/darling-dmg`:

1. Detection + honest error (phase 1). No new dependency, no interface change.
2. APFS reader (phases 2–4) behind `-DWITH_APFS=ON`, with the fixture CI from phase 5.

Then a separate PR bumping the `src/external/darling-dmg` submodule in
`darlinghq/darling` — the change reaches the PoC image only after that lands.
