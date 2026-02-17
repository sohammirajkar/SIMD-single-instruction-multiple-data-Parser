# SIMD Single Instruction Multiple Data Parser

High-performance C++ market data parsing and research pipeline for ITCH/FIX/MDP3 style feeds, with a real-data-first workflow.

## Why This Is Useful For Quants

- Avoid rebuilding feed parsing from scratch for every research project.
- Convert raw ITCH files into model-ready top-of-book features quickly.
- Use fixed-point prices to avoid floating-point drift in research and PnL logic.
- Validate data quality with deterministic parsing and test coverage.
- Run on both ARM (MacBook) and x86 environments.

## Current Status

- Build and tests are working (`65/65` tests passing).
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
- `order_book.hpp`: in-memory order-book builder.
- `unified_parser.hpp`: protocol routing wrapper.
- `test_parsers.cpp`: correctness tests.
- `tools/itch_replay.cpp`: replay and parser diagnostics.
- `tools/itch_research.cpp`: feature export (CSV) from ITCH files.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

## Run Tests

```bash
./build/simd_tests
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
2. Export top-of-book feature datasets.
3. Load CSV in Python/R and build alpha/microstructure features.
4. Backtest and iterate without reimplementing feed plumbing.

## Known Limitations

- `tvagg.gz` style aggregated/variant files are not standard ITCH 5.0 and need a dedicated adapter.
- MDP3 support is partial and not yet a production CME decoder.
- PCAP/MoldUDP packet reconstruction is not yet implemented in this repo.

## Roadmap

- Add PCAP + MoldUDP64 decoder path.
- Add aggregated-format adapter (`tvagg` style).
- Add Parquet export and richer book-depth features.
- Add CI pipeline for automated replay regression checks.
