# SIMD Single Instruction Multiple Data Parser

High-performance C++ market data parsing and research pipeline for ITCH/FIX/MDP3 style feeds, with a real-data-first workflow.

## Why This Is Useful For Quants

- Avoid rebuilding feed parsing from scratch for every research project.
- Convert raw ITCH files into model-ready top-of-book features quickly.
- Use fixed-point prices to avoid floating-point drift in research and PnL logic.
- Validate data quality with deterministic parsing and test coverage.
- Run on both ARM (MacBook) and x86 environments.

## Current Status

- Build and tests are working (`296/296` tests passing).
- Real dataset replay validated:
  - `20190830.BX_ITCH_50.gz`
  - 33,966,990 messages parsed
  - 0 parser errors

## Repository Layout

- `simd_utils.hpp`: SIMD helpers + portable scalar fallbacks.
- `message_types.hpp`: canonical internal message types.
- `itch_parser.hpp`: ITCH message parser.
- `fix_parser.hpp`: FIX parser.
- `mdp3_parser.hpp`: MDP3 parser scaffolding.
- `mdp3_session.hpp`: channel-aware MDP3 session/recovery manager.
- `order_book.hpp`: in-memory order-book builder.
- `ring_buffer.hpp`: SPSC + MPMC bounded queues.
- `moldudp64.hpp`: MoldUDP64 decode + gap detection.
- `pcap_reader.hpp`: classic PCAP UDP payload reader.
- `live_transport.hpp`: UDP multicast and TCP FIX transport.
- `risk_controls.hpp`: risk guardrails.
- `observability.hpp`: runtime metrics snapshots.
- `ha_controls.hpp`: active/passive feed arbiter.
- `feed_event.hpp`: normalized runtime event envelope.
- `unified_parser.hpp`: protocol routing wrapper.
- `test_parsers.cpp`: correctness tests.
- `tools/itch_replay.cpp`: replay and parser diagnostics.
- `tools/itch_research.cpp`: feature export (CSV) from ITCH files.
- `tools/simd_user_app.cpp`: one-command PM/quant report generator.
- `tools/simd_gateway.cpp`: production ingest runtime.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

## Run Tests

```bash
./build/simd_tests
```

## User-Facing One-Command Workflow (PM / Quant Researcher)

Generate a complete analysis bundle (features + symbol stats + plain-English summary):

```bash
./build/simd_user_app \
  --input /absolute/path/to/20190830.BX_ITCH_50.gz \
  --out-dir /tmp/simd_report \
  --emit-every 200
```

This produces:

- `/tmp/simd_report/features.csv`
- `/tmp/simd_report/symbol_stats.csv`
- `/tmp/simd_report/summary.txt`

## Production Runtime (Server-Side)

`simd_gateway` provides ingestion/runtime plumbing with:

- live UDP multicast ingest (`udp_mold`)
- PCAP + MoldUDP64 replay (`pcap_mold`)
- TCP FIX session ingest (`fix_tcp`)
- SPSC queue handoff
- Mold sequence-gap detection + recovery request logging
- risk guardrails + observability metrics JSON
- active/passive feed arbiter hooks

Examples:

```bash
# Historical PCAP + MoldUDP64 pipeline
./build/simd_gateway --mode pcap_mold --input /path/feed.pcap --out-dir /tmp/ops

# Live multicast pipeline
./build/simd_gateway --mode udp_mold --group 239.0.0.1 --port 9000 --iface 0.0.0.0 --out-dir /tmp/ops

# FIX TCP session pipeline
./build/simd_gateway --mode fix_tcp --fix-host 127.0.0.1 --fix-port 9876 --out-dir /tmp/ops
```

## Replay Real ITCH Data

```bash
./build/itch_replay /absolute/path/to/file.ITCH_50.gz [max_messages]
```

Example:

```bash
./build/itch_replay /Users/sohammirajkar/Developer/SIMD/20190830.BX_ITCH_50.gz
```

## Export Research Features (CSV)

```bash
./build/itch_research /absolute/path/to/input.gz /absolute/path/to/output.csv [max_messages] [emit_every_n]
```

Example:

```bash
./build/itch_research \
  /Users/sohammirajkar/Developer/SIMD/20190830.BX_ITCH_50.gz \
  /tmp/itch_features_full.csv \
  0 \
  500
```

Parameters:

- `max_messages`: `0` means process full file.
- `emit_every_n`: emit one feature row every N parsed events.

## CSV Output Schema

`itch_research` writes:

- `event_index`
- `timestamp_ns`
- `symbol_id`
- `event_type`
- `best_bid_px`
- `best_bid_qty`
- `best_ask_px`
- `best_ask_qty`
- `spread_px`
- `mid_px`
- `imbalance`
- `last_trade_px`
- `last_trade_qty`

All prices are fixed-point integers scaled by `1e8`.

## Typical Quant Workflow

1. Replay exchange files to validate parser/data quality.
2. Run `simd_user_app` to generate PM/quant-consumable outputs.
3. Load CSV in Python/R and build alpha/microstructure features.
4. Backtest and iterate without reimplementing feed plumbing.

## Known Limitations

- `tvagg.gz` style aggregated/variant files are not standard ITCH 5.0 and need a dedicated adapter.
- MDP3 schema coverage is still focused on core templates (not every CME template variant).
- `pcapng` is not yet supported (classic `pcap` is supported).
- Production persistence (Kafka/DB sinks) is not included in this repository.

## Roadmap

- Add `pcapng` parser.
- Add aggregated-format adapter (`tvagg` style).
- Add Parquet export and richer depth/queue-position features.
- Add CI replay regression on reference exchange sessions.
