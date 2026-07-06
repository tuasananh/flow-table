# FlowTable

A high-performance network flow management and load-balancing system built on [DPDK](https://www.dpdk.org/) (Data Plane Development Kit). FlowTable simulates the packet processing pipeline found in real-world data-plane systems such as firewalls, load balancers, CGNAT, and 5G UPFs.

## Table of Contents

- [Overview](#overview)
- [Architecture](#architecture)
- [Features](#features)
- [Prerequisites](#prerequisites)
- [Building](#building)
- [Running](#running)
- [Configuration](#configuration)
  - [Command-Line Options](#command-line-options)
  - [SPI Rules File](#spi-rules-file)
- [Traffic Generation](#traffic-generation)
- [Testing](#testing)
- [Project Structure](#project-structure)

---

## Overview

FlowTable receives packets from a NIC (or from a PCAP replay file via DPDK's PCAP PMD), classifies each packet into a **flow** using its IPv4 5-tuple (src IP, dst IP, src port, dst port, protocol), and distributes flows across multiple **worker cores** for parallel processing.

Key design goals:

| Goal | Mechanism |
|---|---|
| **Flow Affinity** | One Flow → One Worker Core (no packet reordering) |
| **Lock-free fast path** | `rte_hash` bulk lookup + RCU reclamation |
| **Zero shared-state on workers** | Per-worker counters, SPSC ring buffers |
| **Cache efficiency** | Cache-aligned structs, NUMA-aware memory allocation |
| **Flow lifecycle management** | Aging thread with configurable timeout |

---

## Architecture

```mermaid
flowchart TD
    NIC["NIC / PCAP"] --> RX["RX Thread\n(rte_eth_rx_burst)"]

    RX -->|"rte_mbuf burst"| DISP

    subgraph DISP["Dispatcher"]
        D1["Extract 5-tuple"] --> D2["Flow Table Lookup\n(bulk, lock-free)"]
        D2 --> D3{"Flow\nexists?"}
        D3 -->|"Yes"| D4["Get pinned Worker ID"]
        D3 -->|"No"| D5["src_ip % N → Worker ID\nInsert new flow entry"]
    end

    DISP -->|"SPSC Ring 0"| W0["Worker 0\n(SPI Engine)"]
    DISP -->|"SPSC Ring 1"| W1["Worker 1\n(SPI Engine)"]
    DISP -->|"SPSC Ring 2"| W2["Worker 2\n(SPI Engine)"]
    DISP -->|"SPSC Ring N"| WN["Worker N\n(SPI Engine)"]

    W0 & W1 & W2 & WN -->|"FORWARD"| TX["TX / NIC Port"]
    W0 & W1 & W2 & WN -->|"DROP"| DROP["rte_pktmbuf_free"]

    W0 -.->|"Local counters"| STATS["Statistics Collector"]
    W1 -.->|"Local counters"| STATS
    W2 -.->|"Local counters"| STATS
    WN -.->|"Local counters"| STATS

    AGING["Aging Thread\n(chunked scan)"] -->|"RCU-safe delete"| FT[("Flow Table\nrte_hash + RCU")]
    DISP <-->|"lookup / insert"| FT

    STATS --> TUI["ncurses TUI\n(real-time dashboard)"]
    FT -.->|"active_flows stats"| STATS
```

### Load Balancing

When the first packet of a new flow arrives, the worker is selected by:

```math
\text{Worker ID} = \text{src\_ip} \bmod N
```

Subsequent packets of the same flow are routed directly to the same worker via a fast Flow Table lookup — no re-hashing required.

### Flow Aging

A background aging thread periodically scans the flow table in configurable **chunks**, deleting entries whose `last_seen` timestamp has exceeded the timeout:

```c
if (current_tsc - entry->last_seen_at_tsc > timeout_cycles)
    // Delete & reclaim via RCU
```

---

## Features

- **DPDK PCAP PMD** — replay any `.pcap` file without physical hardware.
- **Bulk Flow Lookup** — `rte_hash_lookup_bulk_data` with SIMD prefetching.
- **RCU-safe deletion** — `rte_rcu_qsbr` prevents use-after-free in the lock-free fast path.
- **SPI Rule Engine** — shallow packet inspection with per-rule `FORWARD` / `DROP` / `LOG` / `COUNT` actions.
- **ncurses TUI** — live dashboard with per-worker traffic breakdown (HTTP, HTTPS, DNS, TCP, UDP, OTHER) and flow table statistics.
- **Headless mode** — `--headless` flag for scripted benchmarking.
- **NUMA-aware allocation** — memory pools placed on the socket local to the processing cores.
- **Fully unit-tested** — dedicated test binaries for each subsystem.

---

## Prerequisites

| Dependency | Version | Notes |
|---|---|---|
| GCC | ≥ 11 | `gnu11` standard |
| DPDK | 24.11 (LTS) | Bundled under `dpdk-stable-24.11.6/` |
| ncurses | any | TUI rendering |
| pkg-config | any | Dependency discovery |
| Python 3 + scapy | optional | Traffic generation script |
| python3-tqdm | optional | Progress bar in traffic generator |

### Hugepages (required by DPDK)

```bash
# Allocate 512 × 2 MB hugepages (= 1 GB)
echo 512 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
sudo mkdir -p /mnt/huge
sudo mount -t hugetlbfs nodev /mnt/huge
```

---

## Building

```bash
# Build the main application
make

# Build only the unit test binaries
make tests

# Remove all build artefacts
make clean
```

The compiled binary is placed at `build/flowtable`.

---

## Running

FlowTable uses the standard DPDK EAL argument convention: EAL options come first, followed by `--`, then application options.

### PCAP replay (no physical NIC required)

```bash
sudo ./build/flowtable \
    -l 0-4 --vdev="net_pcap0,rx_pcap=traffic.pcap,infinite_rx=1" \
    -- \
    -w 4 -t 5 -r rules.cfg
```

| Part | Meaning |
|---|---|
| `-l 0-4` | Pin EAL to logical cores 0–4 |
| `--vdev="net_pcap0,..."` | DPDK PCAP virtual device |
| `infinite_rx=1` | Loop the PCAP file continuously |
| `-w 4` | Spawn 4 worker threads |
| `-t 5` | Flow timeout = 5 seconds |
| `-r rules.cfg` | SPI rules file |

### Physical NIC

```bash
sudo ./build/flowtable \
    -l 0-4 -a 0000:01:00.0 \
    -- \
    -w 4 -t 5 -r rules.cfg -p 0
```

---

## Configuration

### Command-Line Options

```
flowtable [EAL options] -- [APP options]
```

| Flag | Long form | Default | Description |
|---|---|---|---|
| `-w <num>` | `--workers` | `4` | Number of worker threads (max 64) |
| `-t <sec>` | `--timeout` | `5` | Flow inactivity timeout in seconds |
| `-r <path>` | `--rules` | `rules.cfg` | Path to SPI rules file |
| `-g <path>` | `--log-file` | `flowtable.log` | Redirect DPDK logs to a file |
| `-n` | `--headless` / `--no-tui` | off | Disable the ncurses TUI |
| `-h` | `--human-readable` | off | Human-readable metric formatting in TUI |
| `-p <id>` | `--port` | `0` | DPDK Ethernet port ID |
| | `--ring-size <n>` | `4096` | Worker SPSC ring buffer size (power of 2) |
| `-c <n>` | `--capacity` | `1048576` | Flow table capacity (power of 2, max 16M) |
| | `--pool-size <n>` | `262144` | EAL packet buffer mempool size |
| | `--cache-size <n>` | `128` | Per-lcore mempool cache size |
| | `--aging-chunks <n>` | `64` | Aging scan chunk size per iteration |

### SPI Rules File

Rules are evaluated top-to-bottom; the first match wins. A wildcard `*` matches any value.

```cfg
# Format: Rule_Name,Protocol,Src_IP,Dst_IP,Src_Port,Dst_Port,Action
HTTP_ALLOW,TCP,*,*,*,80,FORWARD
HTTPS_ALLOW,TCP,*,*,*,443,FORWARD
DNS_ALLOW,UDP,*,*,*,53,FORWARD
SSH_BLOCK,TCP,*,*,*,22,DROP
DEFAULT,*,*,*,*,*,FORWARD
```

Supported actions: `FORWARD`, `DROP`, `LOG`, `COUNT`.

---

## Traffic Generation

The [`scripts/generate_traffic.py`](scripts/generate_traffic.py) script generates synthetic PCAP files for testing and benchmarking. Requires `scapy` (and optionally `tqdm`).

```bash
# Install dependencies
pip3 install scapy tqdm

# Generate 1M packets across 50 000 unique flows at 1 Mpps
python3 scripts/generate_traffic.py \
    -n 1000000 \
    -f 50000 \
    --pps 1000000 \
    -o traffic.pcap
```

| Option | Description |
|---|---|
| `-n / --packets` | Total number of packets |
| `-f / --flows` | Number of unique 5-tuple flows |
| `-o / --output` | Output PCAP path |
| `-p / --proto` | Protocol filter: `all`, `tcp`, `udp` |
| `--pps` | Simulated packet rate (affects timestamps) |
| `--seed` | Random seed for reproducible output |

Several pre-generated PCAP files are included in the repository root for quick testing:

| File | Size | Description |
|---|---|---|
| `test_sanity.pcap` | ~58 KB | Small functional test trace |
| `traffic_10k.pcap` | ~694 KB | 10 k-packet benchmark trace |
| `traffic_100k.pcap` | ~11.6 MB | 100 k-packet benchmark trace |
| `pps_stress.pcap` | ~17 MB | High-PPS stress test trace |

---

## Testing

Each major subsystem has an isolated unit test binary. Build and run them with:

```bash
make tests

# Run individual test suites (require DPDK EAL)
sudo ./build/test_flow_table  -l 0 --no-pci --
sudo ./build/test_dispatcher  -l 0 --no-pci --
sudo ./build/test_worker      -l 0 --no-pci --
sudo ./build/test_spi_rules   -l 0 --no-pci --
sudo ./build/test_app_args    -l 0 --no-pci --
sudo ./build/test_eal         -l 0 --no-pci --
```

---

## Project Structure

```
flow-table/
├── src/
│   ├── main.c          # Entry point: EAL init, thread launch
│   ├── app.c           # Application lifecycle orchestration
│   ├── app_args.c      # CLI argument parsing (getopt_long)
│   ├── dispatcher.c    # Flow lookup, load balancing, ring enqueue
│   ├── flow_table.c    # Hash table, mempool, RCU management
│   ├── worker.c        # Per-core packet processing & SPI check
│   ├── aging.c         # Background flow timeout/cleanup thread
│   ├── spi_rules.c     # Rule file parser & pattern matcher
│   ├── tui.c           # ncurses real-time dashboard
│   └── utils.c         # Shared utility functions
├── include/
│   ├── common.h        # Global constants and defaults
│   ├── flow_table.h    # Flow Table API & data structures
│   ├── dispatcher.h    # Dispatcher API
│   ├── worker.h        # Worker API & per-worker stats
│   ├── spi_rules.h     # SPI rule structures & API
│   ├── aging.h         # Aging thread API
│   ├── app.h           # Application context
│   ├── app_args.h      # Parsed CLI arguments struct
│   ├── tui.h           # TUI API
│   └── utils.h         # Utility helpers
├── tests/              # Unit test sources (one file per module)
├── scripts/
│   └── generate_traffic.py  # Synthetic PCAP generator
├── rules.cfg           # Default SPI rules configuration
├── Makefile
└── PROJECT.md          # Original Vietnamese project specification
```
