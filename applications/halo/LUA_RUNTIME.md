# Lua Runtime Documentation

## Architecture

### Component Overview

```
┌────────────────────────────────────────────────────────────────────┐
│                        Lua Runtime System                          │
└────────────────────────────────────────────────────────────────────┘

                              ┌──────────────┐
                              │  main.c      │
                              └──────┬───────┘
                                     │
                                     ▼
                    ┌────────────────────────────────┐
                    │     Lua Runtime Core           │
                    │     (lua_runtime.c)            │
                    │                                │
                    │  • VM lifecycle                │
                    │  • REPL thread                 │
                    │  • Memory allocator            │
                    │  • Service event dispatcher    │
                    │  • Async event hook            │
                    └────────────┬───────────────────┘
                                 │
           ┌─────────────────────┼─────────────────────┐
           │                     │                     │
           ▼                     ▼                     ▼
  ┌────────────────┐   ┌────────────────┐   ┌────────────────┐
  │  REPL Thread   │   │ Event sources  │   │ Lua Services   │
  │  (Priority 7)  │   │ (other threads)│   │  (Lifecycle)   │
  ├────────────────┤   ├────────────────┤   ├────────────────┤
  │ • Execute Lua  │   │ • BLE data     │   │ • INIT         │
  │ • REPL loop    │   │ • Button       │   │ • DEINIT       │
  │ • Drains async │   │ • IMU tap      │   │ • INTERRUPT    │
  │   events via   │   │ • Mic AAD      │   │ • SUSPEND      │
  │   shared hook  │   │ • ANCS         │   │ • RESUME       │
  │ • 64KB stack   │   │ (queue+signal) │   └────────────────┘
  └────────┬───────┘   └────────┬───────┘             │
           │                    │                     │
           └────────────────────┴─────────────────────┘
                                     │
                                     ▼
                              ┌────────────────┐
                              │  BLE Lua       │
                              │  Service       │
                              │  (ble_lua.c)   │
                              ├────────────────┤
                              │ • REPL channel │
                              │ • Data channel │
                              │   (framed queue)│
                              │ • Video        │
                              │ • Audio        │
                              └────────────────┘
```

### Asynchronous callbacks (the shared hook)

The Lua VM is single-threaded: every call into it - including every
`frame.*` callback - runs on the REPL thread. Events originate elsewhere
(the BLE host thread for data and ANCS, the button driver thread, the
sensor work thread for taps, the T5838 work thread for AAD), so each module
keeps its own small queue and asks the runtime to run its *drain* on the
REPL thread:

```
producer thread                       REPL thread
---------------                       -----------
module queue.push(event)
halo_lua_event_signal(SRC)  ─────▶    (next VM instruction)
  • sets pending bit                  lua_hook_dispatch()
  • lua_sethook(dispatch)               • break requested?  → error("interrupted")
                                        • standby hold?     → sleep until wake
                                        • for each pending SRC: module drain(L)
                                            drain pops every queued event and
                                            lua_pcall()s the Lua callback
```

`lua_sethook()` is the one VM entry point Lua documents as safe to call
asynchronously, and Lua has exactly **one** hook slot per state - which is why
the runtime owns it. Modules never call `lua_sethook()` themselves; they
register a drain with `halo_lua_event_drain_set()` on `HALO_LUA_EVENT_INIT`
and call `halo_lua_event_signal()` from the producing thread. Ctrl+C /
restart / exit and the standby pause go through the same handler, so a data
burst can never displace a pending break (or vice versa).

Consequences worth knowing:

- Callbacks run only when the VM executes an instruction. While a script is
  blocked inside a C call (`frame.sleep()`, a display write, ...) events queue
  and are delivered, in order, as soon as it returns. The idle REPL runs a
  trivial chunk every 20 ms so callbacks still fire with no script running.
- BLE data frames are queued in `ble_lua.c` as `[len16][payload]` records in a
  ring of `CONFIG_HALO_LUA_MAX_DATA_SIZE` bytes, which
  `frame.bluetooth.receive_buffer_size()` can resize. **One client write is
  one callback**, whatever the script was doing. If the ring is full the
  write is refused with `ATT_ERR_INSUFF_RESOURCE`: a write request sees the
  error, but a write command (without response) is lost silently, so such a
  client must window on acknowledgements from the callback.
- Holding back the ATT confirm until the ring drains is **not** flow control
  for write commands: the Alif host keeps accepting them and queues PDUs in
  its own heap until `ALIF_BLE_HOST_ADDL_PRF_HEAPSIZE` runs out and asserts.
- Frames that arrive with no `receive_callback` registered are discarded.
- `frame.compression.decompress()` calls its `process_function` synchronously,
  once per block, from inside the decompress call - it needs no hook at all.

### Memory Management

The Lua runtime's allocator (`lua_halo_alloc()` in `lua_runtime.c`) routes every
allocation through the Halo memory manager (`mem_manager.c`) with
`HALO_MEM_REGION_AUTO`:

```
Lua VM allocation
        │
        ▼
lua_halo_alloc()
        │
        ▼
halo_malloc() / halo_realloc() / halo_free()   (HALO_MEM_REGION_AUTO)
        │
        ├── 1st: internal heap   344 KB  static pool in DTCM
        │                                (CONFIG_HALO_MEM_INTERNAL_SIZE)
        │
        └── 2nd: "external" heap 448 KB  ITCM at 0x10000-0x7FFFF
                                         (CONFIG_HALO_MEM_EXTERNAL_SRAM_*)
```

- **Lua sees one heap.** No Lua API picks a region. `AUTO` tries the internal
  heap first and falls back to the second heap when internal can't fit the
  request.
- **The second heap is on-chip.** The Kconfig names say "external SRAM", but
  base 0x0 is the M55's 512 KB ITCM. The first 64 KB of ITCM holds the AEC
  FDAF state (`CONFIG_HALO_MEM_EXTERNAL_SRAM_OFFSET`), and the heap is the
  448 KB above it. Both heaps are the M55's tightly coupled memories (the
  internal pool is a static array in DTCM), and no external chip is involved.
- **Reallocation can move a block between heaps.** A growing block is grown
  in place when it lives in the internal heap. Otherwise, it is allocated
  again with `AUTO` (internal first), copied, and the old block is freed. So
  a block that had spilled into the second heap can come back to internal.
- **One allocation never spans both heaps.** A single string, table array or
  buffer must fit in the largest free block of one heap. That limit is far
  below the 792 KB pool.
- **Firmware shares the pool.** Firmware modules allocate from the same two
  heaps, mostly with `AUTO`. The microphone ring buffer
  (`CONFIG_HALO_LUA_MICROPHONE_RING_BUFFER_SIZE`, 64 KB) is always placed in the
  second heap while the mic runs, and the SE firmware buffer is always internal.

Measured on a Halo Dev Kit with no app running:

| What | Idle | Microphone running |
|---|---|---|
| Free, both heaps | 764,800 B | 673,368 B |
| Largest free block (the ITCM heap) | 458,640 B | 393,096 B |
| Largest free block, internal heap | 273,600 B | 248,192 B |
| Largest `string.rep` result | 273,800 B | 248,192 B |
| Total that Lua could fill with 16 KB strings | about 689 KB | |

`string.rep`, `table.concat` and `string.format` build their result in a
`luaL_Buffer` and then copy it into the new string, so both blocks are live
at once. The largest string they can build is therefore about the internal
heap's largest block, not the ITCM heap's. `..` creates the result string
directly, with no separate buffer.

Running out of memory raises an ordinary Lua `not enough memory` error, which
`pcall` catches. The VM keeps running.

`frame.memory()` (`lua_system.c`) gives Lua the free bytes, the largest
allocation that would succeed, and the peak, for both heaps together and for
each, from `halo_mem_get_stats()`. sys_heap has no largest-free-block query,
so `heap_largest_free()` in `mem_manager.c` finds it by binary search with
trial allocations, each under its own short lock (about 0.5 ms per
`frame.memory()` call). Peaks are tracked by the memory manager on every
allocation rather than read from sys_heap's `max_allocated_bytes`, which those
trial allocations would raise. `collectgarbage("count")` remains the VM's own
usage (in KB).

The camera's JPEG buffer (`CONFIG_HALO_LUA_CAMERA_JPEG_BUFFER_SIZE`, 128 KB)
is a static array outside both heaps. A capture doesn't take Lua heap until
`frame.camera.read()` returns chunks as Lua strings.

---

## Control Commands

Control commands are sent via BLE Lua service:

| Command | Code | Action | Usage |
|---------|------|--------|-------|
| Ctrl+B | 0x02 | Reboot device | System reboot |
| Ctrl+C | 0x03 | Interrupt script | Stop running script |
| Ctrl+D | 0x04 | Restart runtime | Reload Lua VM |
| Ctrl+E | 0x05 | Remove main.lua + restart | Factory reset script |
| Ctrl+F | 0x06 | Exit runtime | Shutdown Lua VM |

---

## Lua Service System

The Lua service system provides lifecycle event management for all Lua modules.

### Service Events

| Event | Trigger | Purpose |
|-------|---------|---------|
| `INIT` | VM initialized | Initialize resources |
| `DEINIT` | VM shutting down | Cleanup resources |
| `INTERRUPT` | Ctrl+C pressed | Reset state |
| `SUSPEND` | System suspend | Prepare for sleep |
| `RESUME` | System resume | Restore after sleep |

### Service Definition

```c
// Define a service
static int my_service_event_handler(halo_lua_event_t event, void *user_data)
{
    switch (event) {
    case HALO_LUA_EVENT_INIT:
        // Initialize resources
        break;
    case HALO_LUA_EVENT_DEINIT:
        // Cleanup resources
        break;
    case HALO_LUA_EVENT_INTERRUPT:
        // Handle Ctrl+C
        break;
    default:
        break;
    }
    return 0;
}

// Register service (always-on = false)
HALO_LUA_SERVICE_DEFINE(my_service,
                        my_service_event_handler,
                        NULL,
                        false);
```

### Registered Services

| Service | File | Purpose |
|---------|------|---------|
| system | `lua_system.c` | System API, battery, PM integration |
| button | `lua_button.c` | Button event callbacks |
| bluetooth | `lua_bluetooth.c` | BLE data transmission |
| imu | `lua_imu.c` | IMU sensor data |
| display | `lua_display.c` | Display control |
| camera | `lua_camera.c` | Camera capture |
| microphone | `lua_microphone.c` | Audio recording |
| speaker | `lua_speaker.c` | Audio playback |
| time | `lua_time.c` | Time/date functions |
| file | `lua_file.c` | File system operations |
| compression | `lua_compression.c` | LZ4 decompression |

---

## API Modules

> **`halo` alias:** The entire API is also exposed under a `halo` global that
> references the same table as `frame` — `halo.standby()`, `halo.display.text()`,
> etc. are identical to their `frame.*` counterparts (`halo == frame` is `true`).
> All namespaces below are reachable through either name.

### System (`frame`)

```lua
-- Execution control
frame.sleep([seconds])
frame.yield()
frame.reboot()

-- Battery
frame.battery_level()        -- 0-100
frame.battery_voltage()      -- millivolts
frame.battery_charging()     -- true/false
frame.charge(enable)         -- Enable/disable charging

-- Device info
frame.get_eui()              -- EUI-64 hex string
frame.get_se_revision()      -- Secure Enclave revision

-- Power management
frame.stay_awake([enabled])  -- No-op (Frame SDK compatibility)
frame.light_sleep([seconds])
frame.standby([seconds])
frame.wakeup_source()
frame.ship_mode()
```

### Time (`frame.time`)

```lua
frame.time.utc()             -- UTC timestamp
frame.time.zone(offset)      -- Set timezone
frame.time.date()            -- Date table
```

### File (`frame.file`)

```lua
frame.file.open(path, mode)
frame.file.listdir(path)
frame.file.remove(path)
```

### Bluetooth (`frame.bluetooth`)

```lua
frame.bluetooth.send(data)
frame.bluetooth.receive_callback(callback)
frame.bluetooth.receive_buffer_size([bytes])
frame.bluetooth.connection_interval([ms])
frame.bluetooth.le_audio([on | {speaker=bool, mic=bool}])
```

`le_audio()` makes standard LE Audio (a phone streaming media or a call to
the speaker, or capturing the microphone) available or not, without
disconnecting. A boolean sets both directions; a table sets only the ones it
names. An unavailable direction publishes no available audio contexts (PACS)
and refuses new streams. A stream that is already running is not stopped:
the phone decides. The setting lasts until reboot. It always returns
`{speaker=, mic=, speaker_active=, mic_active=}`, where `*_active` means LE
Audio holds that hardware right now, so `frame.speaker` or
`frame.microphone` can't have it.

### Display (`frame.display`)

```lua
frame.display.text(text, x, y, color)
frame.display.clear(color)
frame.display.brightness(0-100)
```

### Camera (`frame.camera`)

```lua
frame.camera.power_save(false)   -- returns at once; the camera wakes in the background
local awake = frame.camera.is_awake()
frame.camera.capture({resolution = 640, quality = "HIGH"})  -- waits for a wake still running
local ready = frame.camera.image_ready()
local jpeg = frame.camera.read(1024)
```

### IMU (`frame.imu`)

```lua
frame.imu.accelerometer_callback(callback)
frame.imu.gyroscope_callback(callback)
```

### Microphone (`frame.microphone`)

```lua
frame.microphone.start({encoder = "pcm", sample_rate = 8000, channels = 2, gain = 0, aec = false, voice = false})
frame.microphone.stop()
frame.microphone.read(size)   -- non-blocking; partial OK (see below)
frame.microphone.gain([value])
frame.microphone.le_audio([{gain = dB, aec = bool}])  -- pre-gain and echo cancellation for LE Audio mic streams (phone calls), saved
frame.microphone.aad_callback(func, [threshold], [silent_period])

-- Halo only (no-op on hardware without the AEC); getters with no arg, setters with a bool:
frame.microphone.aec([enable])    -- echo cancellation on/off (toggle live)
frame.microphone.voice([enable])  -- voice-band mode: band-pass the mic output to ~300-3400Hz
frame.microphone.diag(cmd)        -- diagnostics: 'stats' -> table, 'zero' -> reset counters
frame.microphone.aec_tune([t])    -- AEC barge-in tunables: get table, set {k=v}, or 'defaults' (not persisted)
```

**Gain:** `start{gain=}` (-10 to 10) applies to that stream only and is not saved. Without it, the stream uses the gain saved by `gain(value)` (or by a phone over AICS), else 1. While a stream runs, `gain()` returns its gain; otherwise it returns the gain a `start{}` without `gain=` would use.

**LE Audio pre-gain:** when a phone captures the microphone over LE Audio (a call), the stream gets a digital pre-gain (default 18 dB, `le_audio({gain=})`, saved) on top of the gain step, because the PDM front-end delivers speech about 20 dB below what a phone expects from a headset microphone and a call uplink treats that as silence.

**LE Audio echo cancellation:** the same stream runs the echo canceller (`aec()` below) by default (`le_audio({aec=})`, saved), because the bone-conduction speakers leak the far end's voice into the microphone and a phone does not cancel echo on a Bluetooth headset's microphone; without it the other party hears themselves back. The canceller runs ahead of the pre-gain, on the mono 16 kHz streams a call uses, and the stream is band-passed to its working band (300–3400 Hz, like `voice()`) so the uncancelled echo above 3.8 kHz does not reach the far end.

**8 kHz capture:** an 8 kHz stream runs the PDM at 16 kHz and is low-passed and decimated in firmware, because the PDM decimator has no anti-alias filter of its own (4–8 kHz content would fold into the voice band).

**Start-up:** the mic's DC level settles for about 200 ms after `start{}`. The firmware's DC blocker tracks it at 80 Hz for the first 100 ms and then slows to its usual corner over the next 100 ms, so the first samples read are centred near zero instead of starting with a pop. LE Audio mic streams use the same DC blocker. At high gain the PDM output can clip for the first ~20 ms while the DC level is far off; those samples read as 0.

**AEC / voice mode (Halo only):** `aec()` cancels speaker echo from the mic feed; `voice()` band-passes the mic output to a speech band (~300–3400 Hz). They are two **independent, opt-in** stages on the mic path (`mic → [aec] → [voice] → encode`), **both off by default** — pair them so out-of-band echo can't reach a server VAD (the self-interruption fix); `voice` alone just band-limits the raw mic. Set the initial state declaratively at `start{aec=, voice=}` (the reset point each session) or toggle live via the setters, which mirror `gain()`. `diag('stats'|'zero')` exposes canceller instrumentation for test scripts. `aec_tune()` reads and sets the canceller's barge-in tunables at runtime (keys, ranges and tradeoffs in PROTOCOL.md); values are device-global and reset at boot.

**Startup latency:** After `start()`, the first useful `read()` may return `""` while PDM/DMIC settles and the first DMA block is captured. This applies after standby resume too (mic is stopped and the ring buffer is cleared). `read()` is **non-blocking**: no data yet → `""`; partial data → returns up to `size` bytes (LC3 is byte-accurate FIFO). Scripts should poll in the main loop or use a one-off delay/pump where first-packet timing matters.

**UART timing logs:** `Mic Lua start`, `Mic first ring put`, and `Mic first Lua read` (see firmware log) correlate with Lua `MIC_LAT` on the phone.

---

## File Index

| File | Description |
|------|-------------|
| `modules/halo/src/lua_runtime.c` | Core runtime (threads, VM lifecycle) |
| `modules/halo/src/lua_service.c` | Service lifecycle management |
| `modules/halo/include/halo/lua_runtime.h` | Runtime API header |
| `modules/halo/include/halo/lua_service.h` | Service API header |
| `modules/halo/src/ble_lua.c` | BLE Lua service (transport) |
| `modules/halo/src/lua_*.c` | API bindings |
| `applications/halo/PROTOCOL.md` | Full API documentation |
