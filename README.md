# TRADINGAPP

**A C++20 and Qt 6 desktop application for backtesting, live market data and paper trading.**

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![Qt 6](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)
![Build](https://img.shields.io/badge/Build-CMake-064F8C?logo=cmake&logoColor=white)

TRADINGAPP combines historical simulation, streaming market data and fixed-point
portfolio accounting in one event-driven engine. **Version 2.2** adds candlestick
charts, a synchronized BTCUSDT order book and a [unified benchmark suite](benchmarks/README.md).

| Workspace | Instruments | Execution |
|---|---|---|
| Backtesting | SPY, AAPL, AMZN, GOOGL, NVDA, TSLA | Simulated fills at the next eligible bar open |
| Live Trading · Binance Spot | BTCUSDT | Market observation only |
| Live Trading · Finnhub | The six US symbols above | Paper trading with eligible real-time quotes |

The application does not send orders to an exchange or broker.

## Live Trading

### BTCUSDT session results

On **18 December 2026, 23:23:35–23:32:15 UTC**, the application recorded
8 minutes and 40 seconds of Binance Spot trades and best bid/ask updates.
The last trade was **45,699.87 USDT per BTC**. Level 2 was disabled for this
session. No orders were placed and no trading P&L was generated.

| Recorded metric | Result |
|---|---:|
| Trade messages | 9,644 |
| Accepted bid/ask updates | 47,129 |
| Final bid / ask (USDT) | 45,699.86 / 45,699.87 |
| Completed one-minute candles | 8 |
| Trades excluded from bars as late or part of the opening partial minute | 213 |
| Processed events, including timers and connection events | 62,023 of 62,023 |
| Recorded gaps / reconnects | 0 / 0 |
| Core processing time, median / p95 / p99 | 2.66 / 7.63 / 10.40 µs |

The final completed candle covered **23:31–23:32 UTC**. The feed continued
for another 15 seconds, so the last trade differs from the candle close.

| Open (USDT) | High | Low | Close | Volume (BTC) | Trades |
|---:|---:|---:|---:|---:|---:|
| 45,675.38 | 45,712.87 | 45,674.90 | 45,709.62 | 10.04273000 | 1,162 |

These figures come from one completed local recording. The SHA-256 chain
was verified across all three segments and the manifest. Timing percentiles
use nearest rank over all 62,023 recorded processing steps. They exclude
network transit, queue wait, recording and rendering. This sample measures
the local processor with Level 2 off.

### Workspace previews

The screenshots below use synthetic BTCUSDT inputs to illustrate the interface.
The session results above come from the public feed.

![BTCUSDT market workspace with one-minute candles, session VWAP, volume, trade delta and recent trades](docs/images/btcusdt-market.png)

<details>
<summary>Level 2 order book and cumulative depth</summary>

![BTCUSDT bid and ask ladder with cumulative BTC depth and a read-only liquidity estimate](docs/images/btcusdt-depth.png)

</details>

### Connect to BTCUSDT

1. Open **Live Trading** and select **BTCUSDT**. The public Binance Spot feed requires no API key.
2. For depth data, check **Binance Level 2** before connecting. The default snapshot requests 1,000 levels per side.
3. Select **Connect feed**. In **Market**, inspect recent trades and one-minute candles. Choose a price overlay such as **Session VWAP** or a flow panel such as **Delta** or **CVD**.
4. Open **Level 2** to check synchronization, bid and ask sizes, cumulative depth and estimated fills against visible liquidity.
5. Select **Disconnect feed**, then **Review / replay / audit recording** to inspect the saved session.

Recordings default to `recordings/`. Set `LIVE_RECORDING_DIR` in the local
`.env` file to change the destination. Keep the first JSONL file, numbered
segments and manifest together for replay.

### Paper trading with US equities

For an offline walkthrough, select **Run synthetic paper demo**. For live US
market data, set `FINNHUB_API_KEY` in the repository's local `.env` file.
Select a US symbol and enable **Finnhub bid/ask** if your subscription permits
it. Connect the feed, configure the strategy and risk limits, and confirm
real-time data entitlement. Once fresh timestamped quotes and trades are
available, select **Start live paper session**.

Each start creates a new simulated USD account. Paper execution uses whole
shares and assumes full fills with unlimited liquidity. Stopping a session
retains its holdings. The model excludes queue position and market impact.

## Historical backtesting

![Backtesting workspace with price, volume, strategy settings and executions](docs/images/backtesting.png)

Configure capital, fees, slippage and strategy parameters for each symbol.
Historical loading and simulation run on a background worker. Inspect the
completed chart, positions, equity, realized and unrealized P&L, and fills.
The execution table shows the latest 5,000 records.

### Available strategies

| Strategy | Purpose |
|---|---|
| DoNothing | Baseline account behavior without strategy orders. |
| Momentum | Trading decisions based on completed-bar price momentum. |
| VN Momentum | Momentum normalized by estimated return volatility, with configurable threshold and volatility floor. |

A scripted strategy is also available in the core; the GUI does not include a
scripted-decision editor.

## Architecture

The desktop calls the C++ trading library directly. It does not launch a CLI or test executable to obtain results.

| Layer | Responsibility |
|---|---|
| `apps/gui/main.cpp` | Application startup, shared styling, page navigation, and window coordination. |
| `BackTestingPage` | Historical inputs, per-symbol settings, background jobs, and result presentation. |
| `LiveTradingPage` | Streaming prices, indicators, depth, paper controls and session review. |
| `apps/gui/live/LivePipeline.cpp` | Provider input, event dispatch, recording and snapshot publication. |
| `src/live`, `src/marketdata/live` | Bar construction, trade classification, microstructure indicators, depth synchronization and paper sessions. |
| `src/recording` | Segmented recording and integrity checks. |
| `src/marketdata`, `src/storage` | Feed abstraction, CSV validation, and timestamp normalization. |
| `src/strategy`, `src/engine` | Strategy creation and event-driven simulation. |
| `src/execution`, `src/portfolio` | Paper execution, order handling, and fixed-point accounting. |
| `src/simulation`, `src/core`, `src/utils` | Component factories, domain types, logging, and timing helpers. |

The trading library uses namespace `trading_app_cli`; Qt components use
`trading_app_desktop`. BackTestingPage owns its widgets, settings, timer, and
future watcher, and notifies the main window through Qt signals.

## Getting started

### Requirements

- Linux desktop environment.
- C++20-capable compiler.
- CMake 3.16 or newer, subject to the selected Qt kit's requirements.
- Local timezone database, Howard Hinnant date v3.0.3 and Python 3 for CLI tests.
- Live builds use ConcurrentQueue v1.0.4, Qt 6 Core, Network and WebSockets.
  The desktop adds Gui, Widgets and Concurrent. Tested with Qt 6.5.3 and OpenSSL 3.

### Build and launch

From the repository root, acquire missing sources once. Keep existing installations.

```bash
mkdir -p external
test -d external/date || git clone --depth 1 --branch v3.0.3 https://github.com/HowardHinnant/date.git external/date
test -d external/concurrentqueue || git clone --depth 1 --branch v1.0.4 https://github.com/cameron314/concurrentqueue.git external/concurrentqueue
(cd external && sha256sum -c ../cmake/dependencies.sha256)
```

Check every digest before proceeding. Offline copies with matching files work too.
Use CMake cache paths `DATE_SOURCE_DIR` and `CONCURRENTQUEUE_DIR` for alternative locations.

Build the desktop application and CLI from the repository root.

```bash
cmake -S . -B build-app -DBUILD_TESTING=OFF
cmake --build build-app -j2
./build-app/run-gui
```

The regression suites are maintained separately. If you have the matching
`tests/` directory, including `tests/live/`, enable them explicitly.

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-debug -j2
(cd build-debug && ctest -N && ctest --output-on-failure)
./build-debug/run-gui
```

The generated Linux launcher starts in the repository root for local `.env` and
recordings. Set `-DTRADING_OPENSSL_PREFIX="$HOME/.local/openssl-3"` and
`-DQT_ROOT="$HOME/Qt/6.5.3/gcc_64"` at configure time to override the default
locations with your own paths. The QT_ROOT environment variable takes precedence.
With tests enabled, run `(cd build-debug && ctest -V -R OfflineTLS)` to check the plugin offline.

For historical libraries and CLI without Qt, configure a separate tree with
`-DTRADING_BUILD_GUI=OFF -DTRADING_BUILD_LIVE=OFF`. For headless live builds
disable only the GUI. Tests default off. The transport test requires loopback access.

### Performance benchmarks

Benchmark targets are opt-in. The runner uses Python 3.8+ and the standard library.

```bash
cmake -S . -B build-bench -DCMAKE_BUILD_TYPE=Release -DTRADING_BUILD_BENCHMARKS=ON
cmake --build build-bench --target benchmarks -j4
python3 benchmarks/scripts/run.py --list
python3 benchmarks/scripts/run.py --benchmark order-book --size quick
```

See the [benchmark guide](benchmarks/README.md) for workload sizes, seeds,
repetitions, JSON and CSV exports, and timing methodology. The benchmarks
use offline fixtures and run independently of live feeds.

### Run a backtest

1. Open the **Backtesting** page.
2. Choose the directory containing your historical CSV files.
3. Select an instrument and confirm the source timezone.
4. Use **Load History** for preview, or configure the strategy and select
   **Run Strategy** for a fresh simulation.
5. Inspect the completed chart, portfolio values, and execution records.

The instrument list contains **SPY, AAPL, AMZN, GOOGL, NVDA, and TSLA**. Settings are retained separately for each symbol during the application session.

## Historical data

The feed expects a headerless one-minute CSV named `<SYMBOL>_1min.csv`, such as `SPY_1min.csv`, with columns in this order:

**DateTime, Open, High, Low, Close, Volume**

```csv
2026-09-21 04:00:00,764,766.24,764,766.24,7985
2026-09-21 04:01:00,766.12,766.36,764.68,766.3069,3512
```

Timestamps identify the start of each bar in the source timezone. Confirm the
dataset's timezone in the GUI. The default is `America/New_York`, and the
application displays UTC. Prices support up to four decimal places. Volume
must be a nonnegative whole-share quantity.

Fees are a flat USD amount per fill. Slippage uses absolute price units,
with 10,000 units per USD. Historical strategies observe completed bars
and assume full fills at the next eligible bar open. The simulation does
not model corporate actions, partial fills or network latency.

## Author

Developed by [Quang Truc DAM](https://github.com/QuangTrucDam) as a C++ quantitative trading systems portfolio project.