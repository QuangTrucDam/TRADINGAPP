# TRADINGAPP

**An event-driven C++20 backtesting engine with a Qt desktop interface.**

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![Qt 6](https://img.shields.io/badge/Qt-6-41CD52?logo=qt&logoColor=white)
![Build](https://img.shields.io/badge/Build-CMake-064F8C?logo=cmake&logoColor=white)

TRADINGAPP brings historical market data, trading strategies, simulated execution, and portfolio accounting into one desktop application. Select an instrument, configure a strategy, run a backtest, and inspect the price chart, executions, and final account values.

Built as a quantitative development portfolio project, it focuses on explicit
execution assumptions, exact monetary arithmetic, and separation between the
trading engine and its user interface.

**Current release:** historical backtesting is implemented. A separate Live Trading
workspace is available as a UI foundation; streaming data and live paper execution
are planned and are not connected yet.

## Preview

### Historical backtesting

![Backtesting workspace with price, volume, strategy settings and executions](docs/images/backtesting.png)

<!-- <details>
<summary>Live Trading workspace — interface foundation</summary>

![Live Trading workspace with connection status and indicator settings](docs/images/live-trading.png)

The live page has independent instrument and indicator settings. Prices and
account values remain unavailable until a streaming feed and paper session are
implemented.

</details> -->

## Features

- **Interactive backtests:** choose a historical dataset and configure initial capital, strategy parameters, flat fees, and slippage.
- **Exact accounting:** cash and prices use signed 64-bit fixed-point values at USD 0.0001 precision; quantities are whole shares.
- **Explicit event timing:** strategies observe completed bars; historical orders use the next eligible bar-open fill model.
- **Market visualization:** closing-price line, aligned share-volume histogram, zoom, pan, and OHLCV tooltips.
- **Result inspection:** cash, positions, equity, realized/unrealized PnL, fees, and an execution table.
- **Background processing:** historical loading and simulation run outside the GUIt thread, with a processed-bar counter during execution.
- **Independent workspaces:** switch between Backtesting and Live Trading while preserving the backtest page's state.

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
| `LiveTradingPage` | Independent workspace for future streaming data, indicators, and paper execution. |
| Trading API adapter | Adapter between the desktop and the existing engine. |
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
With testing enabled, run `./build-debug/M3PerformanceBench` separately from CTest.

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

Timestamps are source-local bar starts. Declare the timezone explicitly in theGUI; results display UTC. The default is `America/New_York`, but the actual sourceconvention must be confirmed for each dataset. Prices support up to four decimalplaces; volume is a nonnegative whole-share quantity. The parser validates fields,OHLC relationships, and the feed's ordering/time requirements.

The GUI's fee field is a **flat USD amount per fill**, not a percentage. Slippageis expressed in absolute price units: 10,000 units equal USD 1.

## Current scope

| Capability | Status |
|---|---|
| Historical preview and strategy execution | Implemented |
| Interactive price/volume chart and account inspection | Implemented |
| Separate Backtesting and Live Trading pages | Implemented |
| Live-page RSI/SMA/EMA and period selection | UI only; calculations not connected |
| Streaming market-data connection | Planned |
| Live paper execution and session recording | Planned |
| Cooperative strategy Stop | Planned; current button is disabled |

Charts and account values update after the historical job finishes. Closing thewindow during a job waits for completion. The desktop currently limits jobs to 100,000 bars and displays the latest 5,000 execution records. Inputs are not persisted between launches.

Backtest execution assumes full fills under the configured next-bar-open model. It does not reproduce order-book queue position, partial fills, or real network latency. Corporate-action handling is not implemented. Results are simulations, not evidence of executable profits.

## Author

Developed by [Quang Truc DAM](https://github.com/QuangTrucDam) as a C++ quantitative trading systems portfolio project.