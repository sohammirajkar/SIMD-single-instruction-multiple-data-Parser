# Real Data Integration Plan

This project now includes an ITCH replay executable for historical feed validation:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
./build/itch_replay /absolute/path/to/ITCH_binary_file [max_messages]
./build/itch_research /absolute/path/to/ITCH_binary_or_gz /absolute/path/to/features.csv [max_messages] [emit_every_n]
```

## Phase 1 (already enabled): historical ITCH replay

- Parse native ITCH binary capture files in sequence.
- Emit parser event counts and throughput.
- Track parse errors and partial trailing bytes.
- Export top-of-book research features as CSV using `itch_research`.

## Phase 2 (next): pcap-to-ITCH packet extraction

- Add MoldUDP64 packet decoding for Nasdaq multicast pcaps.
- Reconstruct ordered message stream per channel/session.
- Detect drops/gaps and trigger retransmission/recovery workflow.

## What I need from you for Nasdaq historical ITCH

1. Dataset choice:
   - Native ITCH binary files, or
   - PCAP captures with MoldUDP64 payloads.
2. Access method and credentials:
   - SFTP host, username, authentication method (password/key), and approved IP.
3. Feed scope:
   - Date range and venue (e.g., TotalView-ITCH).
   - Target symbols or full-universe.
4. File format details:
   - Compression type (`.gz`, `.zip`, none).
   - Naming convention and directory layout.
5. Validation target:
   - Expected message counts/checksums or a reference decoder output to compare against.
6. Environment constraints:
   - Storage budget and where files should be stored.
   - Whether network/download commands are approved in this workspace.

## Minimum data onboarding checklist

1. Pull one full trading day + one half-day/special-session file.
2. Run replay over the full file and first 10M messages.
3. Verify:
   - Zero parser crashes.
   - Parse error rate near zero.
   - Stable throughput and deterministic message counts across runs.
