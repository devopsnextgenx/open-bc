# OpenBC Architecture

> Generated from the GitNexus knowledge graph (`gitnexus analyze --index-only`):
> 425 files · 12,121 symbols · 29,564 edges · 554 communities · 300 execution flows.
> Crate dependencies verified against each `Cargo.toml`.

## Overview

OpenBC is a native, multi-format comparison application: folder, text, hex,
image, binary (PE/ELF/Mach-O), audio/media, 3D model, table/CSV, and Windows
registry comparison. It is organized as a dependency-directed Cargo workspace:
a Qt/C++ front end (`openbc-ui-qt`) sits at the edge, while domain logic
(`openbc-core`), filesystem/remote transport (`openbc-vfs`), and CPU/GPU
execution (`openbc-compute`) remain independently testable crates. Asynchronous
orchestration lives in `openbc-engine` (Tokio actors + Rayon workers), with
cross-cutting tracing in `openbc-observability` and build tooling in `xtask`.

The UI never scans anything itself: it calls into Rust through a C ABI/FFI
layer, receives owned, serializable events over bounded `tokio::sync::mpsc`
channels, and re-posts them onto the Qt GUI thread.

## Crate dependency graph

```mermaid
flowchart TD
    subgraph UI["openbc-ui-qt — Qt front end (only crate allowed to contain Qt/CXX-Qt)"]
        CPP["C++ app shell, viewers, backend bridge (cpp/)"]
        FFI["Rust C-ABI bridge (src/ffi/*.rs)"]
        CPP --> FFI
    end

    subgraph ENGINE["openbc-engine — async orchestration"]
        ACTORS["Per-feature actors & pipelines (Tokio)"]
        RUNTIME["Blocking runtime (common/runtime.rs)"]
        ACTORS --> RUNTIME
    end

    subgraph VFS["openbc-vfs — filesystem & remote adapters"]
        ADAPTERS["AsyncVfs: local, archive, FTP, SFTP, network"]
    end

    subgraph COMPUTE["openbc-compute — execution policy & backends"]
        DISP["Dispatcher + GPU policy"]
        BACKENDS["Rayon CPU backends · wgpu GPU backends"]
        DISP --> BACKENDS
    end

    subgraph CORE["openbc-core — domain types & algorithms (no Qt/Tokio/Rayon/wgpu)"]
        DOMAIN["Diff models, hash policy, per-format compare logic, text engine"]
    end

    OBS["openbc-observability — tracing & logging"]
    XTASK["xtask — build driver (not a runtime dependency)"]

    FFI -->|"FFI calls (engine default-features = false)"| ACTORS
    FFI -->|"remote adapters (sftp/ftp/network features)"| ADAPTERS
    ACTORS --> ADAPTERS
    ACTORS --> DISP
    ACTORS --> DOMAIN
    ADAPTERS --> DOMAIN
    DISP --> DOMAIN
    CPP --> DOMAIN
    CORE -.-> OBS
    VFS -.-> OBS
    COMPUTE -.-> OBS
    ENGINE -.-> OBS
    UI -.-> OBS
```

Dependency rules enforced by the workspace:

| Crate | Depends on | Never depends on |
| --- | --- | --- |
| `openbc-core` | `openbc-observability` | Qt, Tokio, Rayon, wgpu, concrete VFS |
| `openbc-vfs` | core, observability | UI crates |
| `openbc-compute` | core, observability (+ wgpu per target) | Qt bindings, `openbc-ui-qt` |
| `openbc-engine` | core, vfs, compute, observability | — |
| `openbc-ui-qt` | core, engine (`default-features = false`), vfs (`sftp`/`ftp`/`network`), observability | — (sole Qt owner) |

## Functional areas

The graph's 554 Leiden communities group into these principal areas (symbol
counts from the index):

### UI layer (`openbc-ui-qt`)

| Area | Symbols | Responsibility |
| --- | --- | --- |
| **App** (144) | `cpp/app/`, `cpp/home/` | Qt app shell: `qt_app` → `main_window`, CLI options, single-instance, session history, home view, update notices, dependency check, options/about dialogs |
| **Backend** (159) | `cpp/backend/`, `src/ffi/` (299) | C++↔Rust boundary: `backend_api`, `compare_backend_api`, `backend_channel` (GUI-thread re-posting) and the FFI modules `vfs_bridge`, `picture_compare`, `binary_compare`, `media_compare`, `model3d_compare`, `registry_compare`, `hex_compare`, `table_compare`, `text_engine`, `resource_watch`, `match_policy` |
| **Viewers** | `cpp/viewers/*` | One viewer per comparison kind: folder, text (incl. virtual editor + syntax highlight), hex, picture, binary, media (audio waveform/spectral), table, registry, model3d |
| **Style / Options / Remote / i18n** | 108 / 97 / 128 / — | Theming & fonts, preferences (match policy, syntax mappings, fonts), remote profiles & VFS bridge dialogs, localization |

### Engine & domain layer

| Area | Symbols | Responsibility |
| --- | --- | --- |
| **Engine** (315) | `openbc-engine/src` | Tokio orchestration: `scan.rs`, `folder_compare.rs`, `text_runner.rs`, `fs_ops.rs`, `resource_watch.rs`, per-feature actors (`image_compare/`, `media_compare/`, `binary_compare.rs`, `registry_compare.rs`, `hex_compare.rs`, `table_compare.rs`, `model3d_compare.rs`), metrics, and the blocking-task runtime (`common/runtime.rs`) |
| **Folder / Binary / Text / Media_compare** (137 / 137 / 163 / 71) | — | Per-format compare pipelines spanning core algorithms and engine actors |
| **Core domain** | `openbc-core/src` | `hash_policy::MatchPolicy`, diff utilities, encoding detection, per-format models (`image_compare`, `binary_compare`, `table_compare`, `registry_compare`, `meta_compare`, `hex_compare`, `model3d`), the text engine (line index, diff, highlight, rules), telemetry |
| **VFS / Remote / Archive** (128 / 53) | `openbc-vfs/src` | `AsyncVfs` trait, lazy directory levels, local FS, archive listing, FTP/SFTP/network adapters, path resolution, observe hooks |
| **Compute / Model3d / Binary / Picture** (159 / 272 / 137 / 103) | `openbc-compute/src` | Dispatcher + GPU eligibility policy, Rayon CPU backends, wgpu GPU backends (image, model3d), LIEF-based binary extraction, audio decode & spectral diff, digests |
| **Observability** | `openbc-observability/src` | Tracing setup used by every crate |

## Key execution flows

Traces below are the most important cross-layer flows recovered from the graph
(each step is a real `STEP_IN_PROCESS` edge in the index).

### 1. File/folder content comparison — `Openbc_engine_compare_files → New` (7 steps, cross-community)

The primary FFI entry for comparing file content (folder compare builds on it):

1. `openbc_engine_compare_files` — `openbc-ui-qt/src/ffi/vfs_bridge.rs`
2. `compare_files_inner` — `openbc-ui-qt/src/ffi/vfs_bridge.rs`
3. `compare_file_content_by_hash` — `openbc-engine/src/scan.rs`
4. `compare_file_content_with` — `openbc-engine/src/scan.rs`
5. `digest_of` — `openbc-engine/src/scan.rs`
6. `read_small_file` — `openbc-vfs/src/lib.rs`
7. `new` — `openbc-vfs/src/lib.rs`

UI → FFI → engine scan → VFS read → hash. Related variants route through the
shared dispatcher (`Openbc_engine_compare_files → Shared_dispatcher`) and
session tables (`→ SessionTable`).

### 2. Registry compare session — `Openbc_registry_session_create → Run_batched` (4 steps)

1. `openbc_registry_session_create` — `openbc-ui-qt/src/ffi/registry_compare.rs`
2. `spawn_registry_compare` — `openbc-engine/src/registry_compare.rs`
3. `spawn_batched` — `openbc-engine/src/common/runtime.rs`
4. `run_batched` — `openbc-engine/src/common/runtime.rs`

Engine hands blocking registry work to the bounded batched runtime rather than
a Tokio worker.

### 3. 3D model compare with GPU — `Openbc_model3d_create → With_gpu` (4 steps)

1. `openbc_model3d_create` — `openbc-ui-qt/src/ffi/model3d_compare.rs`
2. `shared` — `openbc-engine/src/model3d_compare.rs`
3. `detect` — `openbc-compute/src/model3d/backend.rs`
4. `with_gpu` — `openbc-compute/src/model3d/backend.rs`

Backend detection chooses GPU when the workload meets the eligibility policy,
with a CPU (`Default`) fallback variant of the same flow.

### 4. Binary extraction & digest — `Extract → Digest_bytes` (4 steps)

1. `extract` — `openbc-compute/src/binary/elf.rs`
2. `section_info` — `openbc-compute/src/binary/common.rs`
3. `hex_digest` — `openbc-compute/src/digest.rs`
4. `digest_bytes` — `openbc-compute/src/digest.rs`

LIEF-based extraction of sections/symbols on Rayon; each section's bytes are
hashed for change classification (identity-based, never address-based). The
sibling flow `Extract → To_hex` serves the hex viewer.

### 5. Image compare session — `Openbc_image_compare_create → OpenbcStr` (5 steps)

1. `openbc_image_compare_create` — `openbc-ui-qt/src/ffi/picture_compare.rs`
2. `with_c_event` — `openbc-ui-qt/src/ffi/picture_compare.rs`
3. `info_of` — `openbc-ui-qt/src/ffi/picture_compare.rs`
4. `str_of` — `openbc-ui-qt/src/ffi/picture_compare.rs`
5. `OpenbcStr` — `openbc-ui-qt/src/ffi/picture_compare.rs`

Session creation marshals options and results across the C ABI; the actual
decode/compare actor lives in `openbc-engine/src/image_compare/` and emits
`ImageCompareEvent`s over a bounded channel (option changes ride a
latest-wins `watch` channel).

### App shell (supporting flow)

`cpp/main.cpp` → `qt_app` → `main_window` wires every viewer
(folder/text/hex/picture/binary/media/table/registry/model3d) to the backend
API; `drop_router`/`content_sniff` route dropped files to the right viewer
kind, and session history persists recent comparisons.

## Architecture diagram

Major areas and their connections (FFI/data-flow view):

```mermaid
flowchart LR
    subgraph QT["openbc-ui-qt (Qt GUI thread only)"]
        APP["App shell<br/>qt_app · main_window · home · options"]
        VIEW["Viewers<br/>folder · text · hex · picture · binary<br/>media · table · registry · model3d"]
        CH["Backend channel<br/>backend_api · GUI-thread re-post"]
        FFI["C-ABI bridge (Rust)<br/>src/ffi/*.rs"]
        APP --> VIEW --> CH --> FFI
    end

    subgraph ENG["openbc-engine (Tokio orchestration)"]
        SCAN["scan / folder_compare<br/>lazy level-by-level traversal"]
        ACT["Per-feature actors<br/>image · media · binary · registry<br/>hex · table · model3d · text"]
        RT["Blocking runtime<br/>common/runtime.rs (batched)"]
        SCAN --> ACT
        ACT --> RT
    end

    subgraph VF["openbc-vfs"]
        VFS["AsyncVfs adapters<br/>local · archive · FTP · SFTP · network"]
    end

    subgraph CMP["openbc-compute"]
        POL["Dispatcher · gpu_policy<br/>4 MiB GPU threshold, 1 MiB floor"]
        CPU["Rayon CPU backends"]
        GPU["wgpu GPU backends"]
        POL --> CPU
        POL --> GPU
    end

    CORE["openbc-core<br/>domain types · MatchPolicy · diff algorithms<br/>text engine · per-format models"]
    OBS["openbc-observability<br/>tracing"]

    FFI -->|"compare requests / events"| SCAN
    FFI -->|"actor sessions"| ACT
    SCAN -->|"directory levels, file bytes"| VFS
    ACT -->|"hashing, decode, extraction"| POL
    ACT -->|"registry / blocking I/O"| RT
    RT --> VFS
    CH -.->|"bounded mpsc events<br/>ScanEvent / ImageCompareEvent"| VIEW
    CORE -.-> SCAN
    CORE -.-> ACT
    CORE -.-> VFS
    CORE -.-> POL
    CORE -.-> OBS
```

## Design constraints (carried forward)

- **Threading:** Qt model methods run only on the GUI thread; Tokio tasks do
  async I/O and channel coordination only; Rayon owns CPU-bound work; GPU
  objects never cross into the UI crate; blocking FS/SSH/SMB/GPU mapping stays
  off Tokio workers.
- **Laziness:** directory traversal is level-by-level and lazy — never an
  upfront recursive scan; expansion controls visibility, not comparison.
- **Compare order:** metadata (size + mtime) first, content hash second;
  `MatchPolicy` decides per extension (MD5 default for binaries/archives/media;
  size+timestamp for text/source).
- **GPU policy:** eligibility threshold 4 MiB; files below 1 MiB never go to a
  GPU; transfers are chunked and bounded; CPU fallback on any failure.
- **Memory:** memory mapping is an optimization, not a correctness
  requirement; remote/unbounded files stream through bounded buffers; event
  channels are bounded so a full channel pauses producers.
- **Failure model:** VFS failures attach to the affected path and are emitted
  as scan events; one unreadable file must not kill sibling work; fatal
  config/channel-closure errors terminate the scan explicitly.
- **Bit-exactness:** reference implementations in `openbc-core` (e.g. the
  integer-only `PixelRenderer`, MD5/SHA digests) define correctness; all
  backends must match them for identical input.

## References

- `CLAUDE.md` — boundary, concurrency, and change-discipline rules.
- `docs/CODING_GUIDELINES.md`, `docs/LARGE_TEXT_COMPARE.md`,
  `docs/REFACTOR_SAVEPOINT.md`.
- Knowledge graph: `gitnexus://repo/open-bc/context`, `/clusters`,
  `/processes`, `/process/{name}` (run `gitnexus analyze` to refresh).