# Changelog

All notable changes to the Halo firmware are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Versions are tagged `MAJOR.MINOR.PATCH` (no `v` prefix) and each release
carries the signed OTA images (`X.Y.Z.bin` release build, `X.Y.Z-debug.bin`
debug build). Versions before 0.8.0 predate this changelog, and releases up
to and including 0.8.8 were cut in a private development repository — their
release pages and tags are not publicly reachable.

## [Unreleased]

## [0.8.36] - 2026-12-17

### Changed

- The Bluetooth Battery Level characteristic no longer reports a placeholder
  0 % or 100 % before the first good battery reading. Until then a read
  returns an ATT error, and notifications start with the first good value.
  Notifications are coalesced and no longer delay charger handling (#157).

### Fixed

- The charging light stays on while Halo charges in standby. Every standby
  used to switch the light off and restore an old saved state on wake, so
  with an app that keeps Halo in standby on the charger the light looked
  dead. The light is now worked out from the live charger state on suspend,
  on charger edges and on resume: dim when a charger is attached, bright
  once the charger reports charging, breathing when nearly full. Light
  sleep, deep sleep and a powered-off Halo stay dark (#157).
- `frame.ship_mode()` and the 15 s hold check the charger input twice before
  cutting power, and `frame.ship_mode()` reports a refusal (`false` and a
  reason) instead of success while a charger is attached. After the cut-off
  request the ship pin is released again if power stays up (#157).
- A battery reading whose ADC conversion never completes no longer blocks
  startup or the battery service. The read gives up after 100 ms and the
  next one starts clean (#157).
- A charger plug or unplug during a battery reading is no longer missed, and
  a failed reading no longer leaves the charger interrupt switched off (#157).

## [0.8.35] - 2026-12-13

### Added

- `frame.watchdog.last_reset()` reports where Halo was stuck or faulted
  before its last reset that kept RAM: a watchdog reset, a reset after a
  CPU fault, or a CPU lockup. The watchdog's interrupt now records the code
  address, interrupt or thread that was running, and every CPU fault is
  recorded on entry to the fault handler, so a fault that locks the core up
  (which resets it at once, without the watchdog) still leaves the fault
  that started it. The boot after the reset saves the record to flash
  before Halo's full reset and the next boot logs it once on the console
  (#153).

### Changed

- The watchdog now starts right after its driver, before the other drivers
  start, instead of in `main()`. A hang while drivers start, or in `main()`
  before the watchdog manager takes over, now resets Halo (the watchdog
  interrupt comes after 10 s and the reset after 20 s,
  `CONFIG_HALO_WATCHDOG_BOOT_TIMEOUT_MS`), and a newly flashed image that
  hangs there is rolled back to the previous firmware (#153).
- The startup sound now starts once the boot logo is up, instead of at the
  same moment, so the speaker amp and the display no longer power up
  together (#147).
- The camera driver uses its JPEG buffer directly instead of through a
  constant pointer. The camera state is now all zero at startup and moves
  from `.data` to `.bss`, so the image is about 17 KB smaller and that
  block is no longer copied into RAM at every boot (#154).

### Fixed

- The device tests (`applications/halo/tests`) all connect through
  `connect_and_break()`, which waits for the link to settle, breaks the
  running `main.lua` and drains its banner before the test sends anything.
  Twelve tests used to send Lua straight after connecting, so on a Halo whose
  installed app runs a main loop they failed with "device didn't respond"
  (#152).
- When one channel of a Lua LC3 frame fails to decode, that channel plays
  silence for the frame instead of repeating the previous one (#147).
- Powering off while a Lua app is in `frame.sleep()` no longer waits 3 s
  and then force-stops the Lua thread. The sleep now ends as soon as the
  runtime starts shutting down (power-off or Ctrl+D), so Lua exits cleanly
  and the power-off finishes 3 s sooner (#148).
- `frame.display.bitmap()` stops at the screen edge instead of visiting
  every scaled pixel, so a large, scaled or partly off-screen bitmap no
  longer keeps Lua busy (a 128x128 bitmap at scale 32 took 2.7 s and now
  takes 15 ms) or delays Ctrl+C. What is drawn on screen is unchanged
  (#155).

## [0.8.34] - 2026-12-08

### Added

- `frame.memory()` reports the memory left for Lua apps: free bytes and the
  largest single allocation that would succeed, across both heaps and per
  heap, plus peak use since boot and the Lua VM's own usage (#137).

### Changed

- The display bias supply (TPS65132) keeps the configuration register it
  loads at power-up. A mismatch check that could only set bits never
  matched on some chips, so the register was written and stored to the
  chip's EEPROM, which is rated for a limited number of stores, on the
  first display use of every boot. The output voltages are still checked
  and set as before (#135).

### Fixed

- Lua API calls that failed silently or with the wrong error now fail
  clearly (#140):
  - `frame.speaker.start{}` and `frame.microphone.start{}` raise
    `Encoder must be "pcm" or "lc3"` for any other encoder name instead of
    streaming PCM; the microphone also checks `channels` (1 or 2) up front.
  - Errors for table fields and list entries name the field or entry, for
    example `bad field 'quality' (string expected, got table)`, instead of
    `bad argument #-1` (camera `capture{}`, display `polygon`, sound
    options, `tap_config{}`).
  - ANCS `get_notification_attributes()` and `get_app_attributes()` return
    `false, "not_subscribed"` at once without a subscription, instead of
    `true` and a `"timeout"` 15 s later. A request iOS refuses because
    notification sharing is not allowed reports `"not_permitted"`.
  - `frame.display.set_pan()` clamps to -50..50 before storing, so
    `set_pan(200, 0)` no longer reads back -56.
  - `frame.sound.play_async()` returns `nil, "speaker is busy", -16` when
    the speaker is in use, as `play()` does, and both check the preset name
    first.
  - `frame.time.zone()` accepts only `+HH:MM` / `-HH:MM`.
  - `frame.compression.decompress()` decodes stored (uncompressed) blocks,
    block and content checksums, linked blocks and concatenated frames, and
    reports a truncated frame (-20) instead of success.
  - `frame.microphone.read()` rejects a negative count with the right
    error, and `aad_callback()` keeps the registered callback when its
    arguments are wrong.
  - `frame.imu.config{magnetometer={full_scale=N}}` works, and magnetometer
    readings are scaled by the range in use.
- `frame.camera.mpix` no longer writes past its arrays: `set_ctrl()` rejects
  a control id equal to the number of controls, and `set_pipeline()` takes
  at most 31 values and checks them all before writing. Its error messages
  print the real values and limits, and the pipeline and statistics
  buffers alternate as intended (#139).
- A display whose setup was cut short no longer stays black or garbled
  until the next sleep. Only the panel's first setup write was checked; if
  any later one failed (the I2C bus is shared with the camera and the
  display bias supply), the panel was still marked ready. Every setup write
  is now checked, and a failed setup powers the panel down so the next wake
  sets it up again. A missed brightness write at setup is only logged; the
  display service sets brightness again right after the wake (#144).
- After a display wake whose setup failed, the display no longer stays stuck
  "on" with a dark panel until the Lua VM restarts. Putting it back into
  power save tried to blank a panel that was held in reset, failed, and left
  `frame.display.power_save(false)` with nothing to do; it now skips a panel
  that is not up, so the next wake or `power_save(false)` retries the setup
  (#144).
- A display power-off that fails part way no longer leaves the screen black
  until reboot. It stopped at the first rail that would not switch off,
  kept the panel marked ready and reported the suspend as failed, so the
  next wake skipped the setup. It now tries every rail, always sets the
  panel up again on the next wake, and never enables a rail that is still
  on a second time (#144).
- The display bias supply (TPS65132) switches off again after an output
  enable that went wrong. A failed enable was still counted as on, so the
  chip stayed powered for good after one. If the output voltage cannot be
  read or set, the output is switched off again and the enable reports the
  failure, instead of running the panel at an unchecked voltage; a voltage
  that was set but could not be stored to the chip's EEPROM is only logged
  (#144).
- Camera stream start and stop now hold the shared I2C bus guard, like the
  sensor's init, so a display wake during a photo no longer fails the
  sensor write. A failed stop write is logged instead of dropped (#144).
- A failed setup of the display's video link (D-PHY) is retried on the next
  wake instead of leaving the screen black until reboot. The link was marked
  set up before its setup ran, so a failed setup was never tried again. It
  is now marked only after the PLL and lanes are locked, and a wake that
  finds the link unlocked reports an error and powers the panel off, so the
  next wake sets both up from scratch (#145).
- Stopping the camera in the middle of a capture (camera sleep, a Lua
  interrupt or restart, a capture error) no longer writes past the end of
  the image buffer. The stop made the camera interface run on to the
  sensor's own end of frame, and the extra lines (16 KB or more) went past
  the buffer, which crashed Halo when the buffer was next freed. A frame in
  progress now ends on its row count before the interface is stopped, and a
  camera capture error stops the frame at once (#146).
- Halo no longer freezes for good when the display's video link goes down
  while the screen is on. The display interface then reported an error for
  every pixel it could not send, tens of thousands of times a second, which
  starved everything else. A watchdog reset did not help: it leaves the
  display interface as it was, so the errors started again during boot,
  before the watchdog was armed, and only a flat battery ended it. A burst
  of these errors now turns them off until the display's next wake, which
  sets the link up again, and the interface is reset at boot (#146).
- Halo no longer hangs after a Lua restart followed by standby. The
  accelerometer driver created its interrupt thread again every time the
  sensor woke from suspend, while the first thread was still running. That
  put the thread into the kernel's thread list twice and looped the list,
  so anything walking it next never finished. The thread is now started
  once (#149).
- Halo now always comes back cleanly from a watchdog reset. That reset keeps
  memory and leaves some hardware as it was, so Halo follows it with a full
  reset, but only when the watchdog's warning interrupt had run first and
  left a mark. A reset without the mark booted on top of the stale Bluetooth
  state, and Halo could stay up but never advertise again until the battery
  ran flat. Halo now also does the full reset when the chip reports a reset
  of its own core outside a wake from deep sleep, or when Bluetooth was left
  running by the previous boot. The watchdog is armed before the full reset
  is requested, so a request that fails ends in another watchdog reset and a
  retry, not a hang (#150).

### Documentation

- `PROTOCOL.md` lists the memory and storage available to Lua apps: about
  121 KB of `/lfs`, about 690 KB of Lua heap with up to about 448 KB for one
  allocation (about 267 KB for a string built by `string.rep` or
  `table.concat`), and the separate 128 KB camera buffer. `LUA_RUNTIME.md`
  now describes the two heaps Lua allocates from; its old 1.5 MB / 7.5 MB
  figures were wrong (#136).
- `PROTOCOL.md` no longer lists `frame.SE_REVISION`, which firmware stopped
  setting; use `frame.get_se_revision()` (#138).
- The repository has a security policy with a private reporting link and a
  bug report issue template (#141, #142, #143).

## [0.8.33] - 2026-11-22

### Fixed

- A deep-sleep entry that never completes now ends in a hardware watchdog
  reset instead of leaving the device dark but awake until the battery runs
  down. The previous failsafe ran on the shared system workqueue and
  rebooted through the Secure Enclave, so a stall that also blocked the
  workqueue or held the Secure Enclave kept it from ever running. The
  watchdog now stays armed through the whole entry and stops being fed
  15 s after entry starts; the entry records the stage it reached (and the
  suspend callback it was in) in RAM that survives the reset, and the next
  boot logs it (#130).
- ANCS notifications keep working after a reset that restarts only the
  application core. The BLE host keeps its GATT user table across such a
  reset, and the ANCS client registered a new user on every one of those
  boots until the table was full; it now reuses the user the host kept
  (#131).
- On a phone call over LE Audio the far end can hear the wearer. The
  microphone reached the phone about 20 dB quieter than a headset
  microphone is expected to (speech at the glasses measures around
  −40 dBFS RMS at the default gain step), and a phone's call uplink can
  treat a stream that quiet as silence. LE Audio microphone streams now
  get an 18 dB digital pre-gain before LC3 encoding, on top of the saved
  `frame.microphone.gain()` step. `frame.microphone.le_audio({gain=})`
  changes it (0–30 dB) and saves it on the device (#132).
- On a phone call over LE Audio the far end no longer hears their own
  voice back as a scratchy echo. The bone-conduction speakers leak the
  far end's audio into the microphone, and a phone does not cancel echo
  on a Bluetooth headset's microphone, so the microphone stream now
  runs the acoustic echo canceller (the one `frame.microphone.aec()`
  controls for Lua capture) ahead of the pre-gain and band-passes the
  result to the canceller's 300–3400 Hz working band (the uncancelled
  echo above 3.8 kHz otherwise arrives as a thin, high-pitched echo), on
  by default (`CONFIG_HALO_BLE_AUDIO_SOURCE_AEC`).
  `frame.microphone.le_audio({aec=})` turns it off or on and saves the
  choice (#133).

## [0.8.32] - 2026-11-19

### Fixed

- The camera's captures and the display's first power-up are reliable after
  a wake from the powered-off core state. The camera sensor's reset is now
  held low from before its supplies come up and released only once the
  sensor has let go of the shared I2C bus, both camera supplies are switched
  off at entry to the powered-off core state so every wake starts the
  sensor from a defined power state, and the sensor's system clock is
  supplied from the SoC's camera pixel clock output; it was never enabled
  before, so the sensor ran on an internal fallback and could stream frames
  the capture controller never completed (#125).
- A capture that is aborted or interrupted no longer frees or re-queues a
  raw video buffer the video driver still owns, and a resolution change is
  refused while a capture is in flight instead of replacing the queued
  buffer under the hardware (#126).
- The startup sound and the splash hold no longer depend on the splash
  drawing; the startup sound is no longer skipped on a wake while the
  battery gauge has not produced its first reading; and entering deep sleep
  no longer writes to flash for the shutdown sound's settle flag, which is
  kept in retained RAM instead (#127).
- The Lua and LE Audio BLE services no longer trust service state kept in
  RAM across a reset. After a watchdog or fault reset the Lua service kept
  its receive buffers pointing into the previous boot's heap, so REPL
  traffic overwrote memory the new Lua VM owned and the device stayed in a
  crash loop until a cold reset; stale state is now discarded and rebuilt
  on the next boot (#128).

## [0.8.31] - 2026-11-17

### Fixed

- The display and the camera come up after a wake from deep sleep. The
  camera sensor stays powered while the core is off and could hold the
  shared I2C bus after the wake until its reset line was released, which
  did not happen until the app first used the camera; the display, whose
  power-up runs first, then failed to initialise. The camera driver now
  pulses the sensor's reset at init, before any other user of the bus, so
  the bus is free from the first transfer (#123).
- A display wake that fails while a bias rail is coming up no longer leaves
  the panel unusable for the rest of the session. The panel driver did not
  check whether the VDD, VPOS and VENG regulators had actually switched on
  and released all three on failure, which drove the regulator core's
  reference count below zero for the ones that had not; every later enable
  then returned success without touching the hardware. The driver now stops
  at the first regulator that fails and releases only the ones that came up,
  so the next wake retries the full power-up sequence (#122).

## [0.8.30] - 2026-11-17

### Changed

- The charging LED is solid while charging and breathes once the battery is
  full (97% or more); it was the other way round, and the dim end of the
  breath made a charging device look off. The breathing ramp follows
  perceived lightness (a raised cosine from CIE L* 50 to 100) rather than a
  linear PWM duty from 5% to 90%, so the dim end stays visibly lit and the
  peak reaches full brightness (#118).

### Fixed

- LE Audio microphone streams no longer start with a pop, and no longer carry
  the mic's DC bias. The DC blocker 0.8.29 added for Lua capture (fast
  start-up corner, then below 20 Hz) now also runs on the LE Audio source
  path before LC3 encoding (#117).
- The charging LED lights when the device boots with the charger already
  connected, including a wake from ship mode on the charger. Full brightness
  mapped to a PWM pulse of zero, which the PWM driver treats as "output
  off", so the first LED request after boot left the pin undriven; the duty
  is now capped one step short of 100%, which is not visible (#119).
- The camera's reset line now reaches the sensor. P1_4, the camera reset
  pin, was also listed as I2S0 SDI (unused on Halo) in the I2S0 pin group,
  which took the pad over after GPIO1 had set it up, so the sensor only ever
  saw its own power-on reset. Every camera wake now resets the sensor as the
  driver intends; a sensor that did not answer after a cold boot or a
  hardware reset until the device was rebooted comes up on the first wake
  (#120).

## [0.8.29] - 2026-11-11

### Fixed

- 8 kHz microphone capture no longer folds 4-8 kHz sound into the voice band.
  The PDM decimator has no anti-alias filter, so 8 kHz streams now run it at
  16 kHz and low-pass and decimate in firmware (#115).
- Lua microphone capture no longer starts with a pop (LE Audio streams were
  not covered until the next release). The mic's DC level takes about
  200 ms to settle after a start, and the DC blocker followed it slowly; it now
  starts at 80 Hz and slows to its usual corner (below 20 Hz) over the first
  200 ms (#115).

## [0.8.28] - 2026-11-11

### Added

- `frame.bluetooth.le_audio([on | {speaker=, mic=}])` makes LE Audio
  available or unavailable per direction at runtime, without disconnecting.
  It sets the PACS Available Audio Contexts (notified to the client) and
  refuses an ASE Enable for a direction that is off; running streams are left
  alone. It returns the state plus whether LE Audio holds the speaker or mic
  right now. Not persisted (#111).
- `frame.sound.play()` and `frame.sound.play_async()` take `budget=` (10-100)
  and `gain=` (0-12 dB) options for that sound, as `frame.speaker.start{}`
  does (#112).

### Changed

- The main-board factory test (`tests/halo_mainboard`) tells an I2C bus fault
  from an absent part. `i2c1` reports each address as `ack`, `nak(-5)` or
  `err(<errno>)` with the bus line levels, and fails on a stuck line or a
  transfer that never ran (busy, timeout) instead of reporting a SKIP. A new
  `i2c0` test checks that the sensor bus lines come up with `sen_1v8`
  (#110).
- `frame.microphone.start{gain=}` sets the gain for that stream even when a
  gain has been saved with `frame.microphone.gain()`; the saved gain applies
  only when `gain=` is omitted. `frame.microphone.gain()` returns the running
  stream's gain while one runs (#113).

### Documentation

- The flash skill notes that the dev-kit reset over SE-UART cannot reach a
  dev kit in deep sleep (#109).

## [0.8.27] - 2026-11-09

### Fixed

- LE Audio takes the speaker and microphone only while the phone has a stream
  enabled. It took them as soon as the phone configured a stream, and kept
  them until the phone released it. A phone can configure a stream and leave
  it idle (Android does this for its active device, and after a call), and
  then `frame.speaker`, `frame.microphone` and system sounds failed with "may
  be occupied by LE Audio" although nothing was playing (#107).

## [0.8.26] - 2026-11-08

### Added

- `frame.speaker.invert()` sets the polarity of each speaker, for a unit
  assembled with one speaker wired backwards (its speakers play out of phase,
  so it sounds quieter and off-centre). It applies to everything the speakers
  play, mono and stereo, and can be changed mid-sound for listening tests.
  The saved setting is restored at boot. The default stays normal polarity
  (#105).

### Changed

- The factory reset when entering ship mode (15 s hold) keeps the per-unit
  calibration: the display pan (`frame.display.set_pan()`) and the speaker
  polarity. Everything else on the filesystem is still erased (#105).
- Camera capture errors now name the capture stage and errno (enqueue, stream
  start or dequeue timeout) instead of "Capture error occurred". A failed
  microphone ring-buffer allocation reports the request size and the external
  heap's used and free bytes (#104).

### Documentation

- The release process requires the firmware and Python SDK device test
  suites before tagging (#103).

## [0.8.25] - 2026-11-04

### Added

- The app maps the MRAM boot partition (the bootloader at `0x80000000`) and
  the Secure Enclave's reserved area read-only to the application core. A
  stray write there now raises an MPU fault instead of changing MRAM. OTA
  updates can no longer write the bootloader; writing it at the station over
  the Secure Enclave is unaffected. `CONFIG_HALO_MRAM_GUARD`, on by default;
  not yet applied in MCUboot (#101).

### Fixed

- `frame.microphone.start{channels=2}` returned two identical channels. Stereo
  capture uses the interrupt-driven drain again; mono capture keeps the DMA
  drain (#99).
- Stereo playback played as mono on both speakers. `frame.speaker` streams
  with `channels=2` now play left and right on their own sides, and the LE
  Audio sink routes each channel to the side its audio location names,
  pairing the two channels by SDU timestamp. Mono playback is unchanged (#100).

## [0.8.24] - 2026-11-03

### Changed

- Documented `frame.stay_awake()` as a no-op kept for Frame SDK compatibility.
  It never prevented sleep on Halo; the docs said it did.

### Fixed

- `frame.imu.raw()` could fail with `Failed to fetch magnetometer data: -5`
  or `Failed to fetch accelerometer data: -2` while the BLE link was busy.
  A sensor register read is a write of the register address without a STOP,
  then a read, and the I2C controller ends the transfer with a STOP if its
  command FIFO runs dry between the two. The driver queued the read from a
  thread, which BLE work could hold off for longer than the last byte takes
  on the bus. The Zephyr I2C driver now queues the read from the interrupt
  handler, so a late wake-up no longer ends the transfer early. A unit that
  failed 3 reads in 840 over BLE ran 12,000 with none (#97,
  brilliantlabsAR/halo-zephyr-alif#3).

## [0.8.23] - 2026-10-28

### Fixed

- A camera wake that overlapped a display wake could fail (`camera failed to
  wake: -5` or `-19`): the display bias supply's power-up glitches the I2C bus
  it shares with the camera sensor. The two sequences are now serialized, and
  a failed sensor init recovers the bus and retries once (#93).

## [0.8.22] - 2026-10-26

### Added

- `frame.camera.is_awake()` reports whether the camera has finished waking (#89).

### Changed

- The I2C bus shared by the camera, display and display bias supply runs at
  400 kHz (was the 100 kHz default), the fastest all three support. Waking
  the camera writes 48 sensor registers, which now takes 17 ms instead of
  46 ms (#86).
- `frame.camera.power_save(false)` returns at once and the camera wakes in
  the background; it used to block the Lua script until the camera was
  ready. `capture()` waits for a wake still in progress, so scripts that
  wake and capture straight away work as before. `power_save(true)` during
  a wake cancels it without waiting (#89).
- Waking the camera (`frame.camera.power_save(false)`) takes about 60 ms,
  down from about 380 ms. The sensor driver held reset for 150 ms and then
  waited 200 ms; the sensor's datasheet asks for at least 100 µs and 30 ms (#91).

### Fixed

- A photo taken within about a second of an acoustic (AAD) wake from
  `frame.standby()` could fail with a capture error (`Capture error
  occurred`, console `Frame Capture Error. int_st - 0x00000010`). The
  microphone driver re-armed its wake interrupt a silent period after the
  wake, and that register write (the pin block sits in a slow power domain)
  made the camera controller's input FIFO overrun when a frame was being
  transferred at that moment. The re-arm is skipped once
  `frame.microphone.aad_callback(nil)` has cleared the callback; the next
  standby arms it again (#90).

- A camera capture no longer freezes the Lua loop while the image is
  processed. The capture thread and the Lua REPL share a priority, and with
  time slicing off the ~0.5 s debayer/JPEG pass ran to completion before Lua
  got the CPU back, so an app streaming the microphone while taking a photo
  stopped sending audio for ~0.5 s per photo (the audio was buffered, not
  lost). Threads at priority 7 and below now share the CPU in 5 ms slices.
  On a dev kit the longest mic gap during a 640px photo went from ~0.5 s to
  under 80 ms, and capture time was unchanged within 0.05 s (#85).
- `file:close()` raises an error when closing fails. Closing commits a
  written file (littlefs keeps the previous contents until then), and the
  error was only logged, so a write that could not be committed, for
  example for lack of space, looked successful while the old file stayed.
  A file closed by the garbage collector still only logs the error (#87).
- After the camera was put to sleep (`frame.camera.power_save(true)`), or
  Halo went to standby, during a capture, the next capture could fail. A
  capture that is stopped part-way now leaves the camera ready for the
  next one (#88).

### Documentation

- Skills/agent notes: reset the dev kit over SE-UART and capture the console
  UART (#84).

## [0.8.21] - 2026-10-24

### Added

- `frame.bluetooth.connection_interval([ms])` returns the current
  connection interval, or asks the central for a new one (7.5–1000 ms).
  macOS and iOS grant 15 ms (not 7.5 ms), Android 7.5 ms. With the
  brilliant_sdk change that streams `sendMessage()` on Halo, a 128x128
  4bpp image takes about 0.17 s at 15 ms, down from 0.3 s at the 30 ms
  macOS and iOS pick by default (#78).
- `frame.bluetooth.receive_buffer_size([bytes])` returns or resizes the
  data receive buffer (1024–65536 bytes, default 4096). It returns to the
  default when the Lua VM restarts (#78).

### Fixed

- `halo_ble_update_conn_params()` never sent a request (it passed no
  completion callback) and called the Bluetooth host without its lock. From
  another thread it could lose a write response, after which macOS dropped
  the link and Halo stopped advertising until power-cycled. It now takes
  the lock, and retries requests macOS refuses for a few seconds after
  some connects (#78).
- Several calls into the Bluetooth host stack from other threads now take
  its lock, as the parameter request fix above does: disconnecting (from
  the 5 s button hold and from deep sleep), starting and stopping
  advertising, buffer handling for battery and ANCS notifications, LE Audio
  datapath setup and teardown, and the pairing API. None was seen to fail,
  but each could race the Bluetooth thread (#79).
- Bluetooth startup (stack configuration, device name, and the battery,
  Lua, OTA, LE Audio and ANCS service registrations) now takes the host
  stack lock too. The Bluetooth thread is already running by then, and
  the main thread preempts it when the stack reports configuration done
  (#80).
- Stopping an LE Audio stream waits for the decoder or encoder thread to
  exit while the Bluetooth thread holds the host stack lock. If that thread
  was itself waiting for the lock to hand the next buffer to the stack, the
  wait ran to its 0.5 s (decoder) or 1 s (encoder) timeout and the stream
  was freed while the thread was still using it. The datapaths are now
  stopped first, and a thread waiting for the lock gives up (#81).
- iPhone notifications (ANCS) could stay unavailable for a whole
  connection. On a bonded reconnect, Halo searches for the service as soon
  as the phone connects, and an iPhone could answer that search before the
  link was encrypted without listing the service. A search that ran before
  encryption and found nothing is now repeated once the link encrypts
  (#82).
- `PROTOCOL.md` said a full data receive buffer never loses data. A write
  without response that doesn't fit is dropped without the client knowing;
  the docs now give the pacing rule that avoids it (#78).

## [0.8.20] - 2026-10-16

### Added

- LE Audio system audio (music or video a phone plays through Halo) gets a
  6 dB pre-gain into the speaker limiter, like app streams that pass `gain`
  to `frame.speaker.start()`. It used to play with no pre-gain, and because
  the phone's volume slider scales the stream linearly, a quarter of the way
  up was 12 dB below full volume. Measured on a Pixel 7 Pro, low and mid
  phone volumes are about 6 dB louder; loud content at full volume is
  unchanged, because the speaker budget still sets the ceiling.
  `frame.speaker.le_audio({budget=, gain=})` changes both levels and saves
  them on the device (#73).

### Changed

- Echo cancellation removes more of the 1.6–3.4 kHz echo. While a reply
  plays and the gate hears no wearer, that band's ceiling
  (`cap_hi_gcap` in `frame.microphone.aec_tune`) is now 0.051 (about
  −26 dB), down from 0.1 (−20 dB). On two units on the desk, about 5 dB
  more of the echo in that band was removed, the gate stayed shut on echo,
  and the talker, alone and during double talk, was unchanged. Replays of
  every worn and desk calibration capture (two units, microphone gains 1
  and 4) agree: 0.1 to 2.5 dB more echo removed overall, with the wearer's
  speech and the time to interrupt unchanged. `aec_tune{cap_hi_gcap=0.1}`
  restores the old ceiling (#75).

### Fixed

- The display and camera could stop responding after a wake from standby
  until the next reboot (`frame.display.power_save(false)` failing with -11,
  `frame.camera.power_save(false)` with -19). Powering up the display's bias
  supply can glitch the I2C bus it shares with the display and camera, and
  the I2C controller then held every later transfer on that bus. The Zephyr
  I2C driver now recovers the controller when a transfer times out, and the
  bias supply driver resets the bus once its output is on, so the display's
  first write does not have to wait for that timeout. In 1000 standby and
  wake cycles on a unit that had failed within 3 to 35, none failed and
  every display wake took 0.40 s (#74).
- If the camera sensor failed to resume, the next
  `frame.camera.power_save(false)` reported the camera as already active and
  every capture timed out until a reboot. The camera now stays in power save
  until a resume succeeds, so the next call retries it, and a sensor whose
  setup fails is powered off so the retry starts from reset (#74).

## [0.8.19] - 2026-10-07

### Added

- Echo cancellation: the near-end gate also allows for speaker distortion
  (`gate_kappa_hf`, `gate_hf_hz`, `gate_hf_ratio` in
  `frame.microphone.aec_tune`). Some speakers turn a loud sibilant into
  broadband sound at the microphone, and where a reply restarted on one the
  gate took it for the wearer and let the echo through for over a second. In
  a replay of a worn unit with such a speaker, at microphone gain 4, the gate
  was open on echo 2% of the time instead of 27%, and 10.4 dB of echo was
  removed instead of 6.8 (#70).
- Echo cancellation: the double-talk test that pauses filter adaptation
  follows each unit's own echo level (`dtd_mult`, `dtd_init`;
  `diag('stats').dtd_thr`). It used to wait until the wearer was about 50
  times louder than the echo, so the filter kept adapting to the wearer's
  voice and the suppressor then removed more of it. Across the worn and desk
  replays the wearer's voice is kept 0.1 to 0.9 dB better, and real double
  talk 0.4 to 0.8 dB better on worn units, with no loss of echo removal
  beyond 0.2 dB. A strongly coupled unit still converges from a cold start,
  and when the echo path changes mid-reply (the glasses re-seated, a
  stronger coupling) the threshold falls back to the old one until the
  filter has re-adapted, within about 2 s (`diag('stats').dtd_escapes`
  counts these) (#70).

### Changed

- The microphone's default gain is 1 (was 0): `frame.microphone.start{}`
  without `gain=`, the LE Audio source and the AICS gain's initial value. A
  saved gain (`frame.microphone.gain()` or AICS) still takes precedence.
  Gain 1 is the echo canceller's reference gain (#70).
- With echo cancellation on, every near-end gate threshold
  (`gate_kappa`, `gate_kappa_hf`, `gate_absfloor`, `gate_edge_abs` in
  `frame.microphone.aec_tune`) is expressed at microphone gain 1, and the
  firmware scales it by the effective gain over gain 1 (x2.0 at gain 3,
  x2.5 at gain 4). The canceller's internal mic-versus-speaker power
  thresholds (the double-talk test and the divergence guard) scale with the
  square of that factor. So the canceller decides the same at any gain, a
  value set with `aec_tune` means the same at every gain, and the gain only
  matters through clipping. This follows the gain actually applied
  (`start{gain=}`, a saved gain, `frame.microphone.gain()` or the LE Audio
  gain control), and `diag('stats').mic_gain_scale` reports the factor.
  Before, gain 4 made the gate open on echo (in a replay of one worn unit,
  echo removed fell from 18 to 6 dB and the gate was open on echo 23% of the
  time). A gain change during playback also carries the echo filter over,
  so cancellation holds through it instead of dropping by about 10 dB until
  the filter re-adapted. The calibration harness replays each sitting at
  its effective gain (#70).
- Migrating `aec_tune` lines: on 0.8.18 the gate values (`gate_kappa`,
  `gate_absfloor`, `gate_edge_abs`) were in the units of whatever
  microphone gain was in use. A value tuned at gain g must be divided by
  f = (g + 1) / 2 for g >= 0 (0.5 at gain 0, 1 at gain 1, 2.0 at gain 3,
  2.5 at gain 4) to give the gain-1 value; values tuned at gain 1 carry
  over unchanged. For example the interim gain-4 line
  `aec_tune{gate_kappa=1.25, gate_absfloor=2.25, gate_edge_abs=1.5}`
  becomes 0.5 / 0.9 / 0.6, the 0.8.18 defaults: drop it and use the new
  defaults. Also note the default microphone gain is now 1 (above): an
  app that called `start{}` without `gain=` and relied on gain 0 records
  about 6 dB louder; pass `gain=0` to keep the old level (#70).
- Echo cancellation defaults re-tuned for microphone gain 3 to 4 on worn
  units: `gate_kappa` 0.46 (was 0.5, and now a gain-1 value), `sup_beta`
  1.0 (was 1.25), `cap_lo_gcap` 0.6 (was 0.5), `steady_gcap` 0.15 (was
  0.25), `gate_hang_ms` 1800 (was 1200). In replays of three worn sittings
  of two units at gain 3 and 4 against 0.8.18 at the same gain: on the unit
  whose echo is hard to cancel (two sittings), 10.3 dB of echo removed
  instead of 6.7 to 7.4 and the gate never open on echo (was 24 to 30% of
  the time) on one, 18.4 dB instead of 5.7 at gain 4 on the other, with the
  wearer's voice kept within 0.15 dB of 0.8.18 or better; on the other unit, 13.2 dB removed
  (0.8.18 at its gain 1: 13.8) with the wearer kept 0.9 dB better. Desk
  sittings: echo removed within 0.7 dB of 0.8.18 or better, the gate never
  open on echo (#70).

### Fixed

- The worn calibration harness (`tests/aec/calib`) stops with "device
  storage full: N KB free, need M KB" when `/lfs` cannot hold a recording.
  Before, a full filesystem silently cut the capture short, and the harness
  retried it as a Bluetooth drop until its retries ran out. It now checks
  for room before each recording and checks every write of the capture (#70).

## [0.8.18] - 2026-10-05

### Added

- `frame.microphone.aec_tune()` reads and sets the echo canceller's
  barge-in tunables at runtime: the residual suppressor, the onset duck
  (depth, length, re-arm hold-off), the near-end gate and the filter step
  size. `aec_tune{key=value}` checks every key and applies all of them or
  none, and `aec_tune('defaults')` restores the built-in values. Values
  apply to every session but are not saved: each boot starts from the
  defaults. PROTOCOL.md lists the keys with their units, ranges and
  tradeoffs (#65).
- `applications/halo/tests/aec/calib`, a worn echo-cancellation
  calibration: in one sitting of about 11 minutes it records the wearer
  and the glasses' own echo, replays them on the Mac through this tree's
  canceller to pick `aec_tune` settings, checks the pick on the glasses
  against the defaults, and writes a report with a ready-to-paste
  `frame.microphone.aec_tune{...}` line when the pick holds up there
  (otherwise it says to keep the defaults). See "Worn calibration" in
  `tests/aec/README.md` (#67).

### Changed

- With echo cancellation on, loud speaker echo no longer opens the
  microphone's playback ceiling for most of a reply. The detector that
  lifts the ceiling when the wearer talks mistook the echo of a unit with
  strong speaker-to-mic coupling for the wearer (80% of a reply on a desk
  unit), so the echo came through at full strength. It now measures only
  below 1 kHz, where the canceller works best and most of the voice is,
  with a larger echo allowance: on that unit it no longer opens on echo,
  and echo removal rose from 11 to 17 dB. From 312 to 750 Hz the ceiling
  is now -6 dB instead of -12 dB, so a wearer the detector misses keeps more
  of their voice; a wearer quieter at the microphone than the echo is
  missed while the reply plays. The residual suppressor is slightly
  lighter. New `frame.microphone.aec_tune()` keys `gate_band_hz`,
  `cap_split_hz` and `cap_lo_gcap` control the new behaviour; PROTOCOL.md
  lists the new defaults and how to restore the old ones (#66).
- With echo cancellation on, the playback ceiling is -20 dB instead of
  -12 dB from 1.6 kHz up, where most of the echo the canceller leaves
  behind sits: on two desk units echo removal at 1.6-3.4 kHz rose from
  14-15 to 21-22 dB. Like the rest of the ceiling it lifts when the wearer
  is detected, so it only touches a wearer the detector misses, and their
  voice below 1.6 kHz is not affected. New `frame.microphone.aec_tune()`
  keys `cap_hi_split_hz` (0 turns it off) and `cap_hi_gcap` (#68).
- The AEC loopback, ERLE and interleave test scripts pass `aec=true` or
  `aec=false` to `frame.microphone.start{}` to match the pass under test,
  and the local ERLE test dumps the full `diag('stats')` table on AEC-on
  passes (#61).

### Fixed

- With echo cancellation on, the microphone is no longer muted for about
  a second at the start of a speaker session that follows an earlier one.
  The canceller's onset duck (and its fail-safe for an unreliable speaker
  reference) was frozen when the previous session closed and resumed with
  the next `frame.speaker.start()`, `start{aec=true}` or
  `frame.microphone.aec(true)`, pulling the wearer's voice down by about
  34 dB for up to 1.4 s. Each new session now starts clean, and
  `frame.microphone.aec(true)` no longer resets the canceller from the Lua
  thread while the microphone thread is using it. While the canceller
  refills its reference history (session start, re-anchor) it no longer
  mistakes the not-yet-cancelled echo for the wearer talking, which used to
  let that echo through for about a second (#62).
- Negative microphone gains (`frame.microphone.gain()`, `start{gain=}`,
  AICS) now lower the level in steps that mirror the positive ones: -1 is
  6 dB below 0, -3 is 12 dB below, -10 is 20.8 dB below. They used to drop
  the level by 31-51 dB, with -1 the quietest and -10 the loudest, so any
  negative gain made the microphone effectively silent. Gains 0 and above
  are unchanged. PROTOCOL.md and BLE_SERVICES.md now describe the real
  step sizes; a step is not 1 dB (#63).
- With echo cancellation on, the wearer is no longer cut out after every
  pause in a long reply. The canceller's onset duck (about 34 dB for 0.4 s,
  then easing out) re-armed whenever the speaker audio had been silent for
  160 ms, so every word or sentence gap in a reply ducked the microphone
  again. It now re-arms only after 1 s of speaker silence, which is a new
  reply rather than a pause in one, and it no longer holds down a wearer
  who is already talking once the canceller has adapted. Steady-state echo
  removal is unchanged (#64).

### Documentation

- PROTOCOL.md describes how a break (`0x03`) reaches Lua: it is raised once
  and can be caught by a `pcall`, so scripts with long-running loops must
  re-raise it to hand control back to the REPL. Includes the re-raise
  pattern and what a break stops regardless (#60).

## [0.8.17] - 2026-10-03

### Added

- `frame.speaker.stats([reset])` reports what happened to speaker audio at
  each stage: bytes received and rejected over BLE, frames decoded, concealed,
  muted or discarded, and blocks the amplifier played or threw away. A reply
  that loses audio shows where it was lost. `stats(true)` starts a new
  counting window (#52).

### Changed

- `frame.speaker.start()` on a running stream with the same format and
  `budget` updates `volume` and `gain` in place instead of restarting the
  stream, so the audio already inside the device keeps playing. Apps that
  resend their speaker settings before each reply no longer lose up to a few
  hundred milliseconds of audio. A format or `budget` change still restarts.
  `frame.speaker.stats()` counts these as `updates` (#54).

### Fixed

- `frame.speaker.start()` with an invalid argument raises its error without
  stopping a stream that is already playing. It used to stop the stream
  first, so a bad value (silently, under `pcall`) left the speaker off (#53).
- Speaker audio streamed in writes that are not whole LC3 frames (for
  example MTU-sized chunks) plays correctly. The partial frame at the end of
  each write used to be discarded, shifting every frame after it: the stream
  decoded as noise and then muted. PCM writes with an odd byte count are
  handled the same way (#55).
- `frame.speaker.stop()` discards speaker audio still buffered from BLE, as
  does a Lua VM reset. That audio used to play at the start of the next
  stream, delaying it, and a backlog over about 2 s filled the buffer so
  later writes were refused. Audio written after `stop()` is still kept for
  the next `start()`. `frame.speaker.stats()` reports the discarded bytes
  as `ble_flushed_bytes` (#56).
- A speaker stream running when the device enters standby pauses and picks
  up where it left off on wake. Audio that arrived during standby used to be
  fed to the stopped speaker and lost (`frames_write_failed` in
  `frame.speaker.stats()`) (#57).
- Speaker audio no longer loses a few frames when it arrives faster than
  real time after a quiet moment (the start of a reply, or a backlog
  catching up). The amplifier driver's block queue was one slot smaller
  than its block pool, so a burst while it was playing silence overflowed
  the queue (`frames_write_failed` in `frame.speaker.stats()`) (#58).

## [0.8.16] - 2026-10-03

### Changed

- `halo_realloc` grows or shrinks a block in place when it lives in the
  internal heap and the requested region is internal or `AUTO`, instead of
  always allocating, copying and freeing. Lua table and buffer growth is
  10–18 % faster. Blocks in external SRAM take the existing path, so `AUTO`
  allocations still return to the internal heap first (#26).
- `frame.camera.read()` returns `nil` until a captured frame is ready, and
  `frame.camera.capture()` makes the previous frame unreadable straight away
  (#34).
- `frame.display.bitmap()` rejects `x_scale` / `y_scale` larger than the
  display (#30).
- The battery level filter keeps its state in fixed point. The reported
  level now tracks the gauge to within about a point instead of sitting about
  four points away, and the low/critical callbacks fire at 20 % and 10 % of
  the gauge reading (#50, fixes #37).

### Fixed

- `file:read(n)` returns up to `n` bytes instead of at most 512, and
  `file:read()` returns lines longer than 512 characters whole (#24).
- `frame.time.utc()` and `frame.time.date()` stay correct past 2^32 ms
  (49.7 days) of uptime after the last sync (#25).
- `frame.file.remove_all()` and the remove-all control signal empty
  directories with more than 32 entries (#28, fixes #27).
- An ANCS response with a TLV length near 0xFFFF is no longer treated as
  complete (#29).
- `frame.display.line()`, `circle()` and `bitmap()` with very large
  coordinates, radii or scale factors return promptly instead of looping in
  C, and a two-point `polygon()` draws its segment (#30).
- The callback setters in `frame.button`, `frame.imu`, `frame.bluetooth` and
  `frame.compression` register the function argument when extra arguments are
  passed (#31).
- An mcumgr `os reset` forces a cold BLE start on the next boot, like the
  other reboot paths (#33).
- The Battery Level CCC write is confirmed before the initial notification is
  sent (#35).
- The watchdog-fired flag is cleared once `main()` has acted on it (#32).

## [0.8.15] - 2026-10-02

### Added

- `tests/halo_mainboard` has a `factory clockstream [seconds|stop]` console
  command. It prints one `FT clk` line per LF second with the 64-bit CPU
  cycle and LPRTC counts, so a station can fit both against host time and
  measure the HFXO and LFXO error on a board. It runs only on request: the
  boot run is unchanged, and `factory run` / `factory <test>` stop it (#48).

### Changed

- The SE device config's crystal trims are calibrated: `HFXO_CAP_CTRL` 5,
  `LFXO_CAP_CTRL` 45 and `LFXO_GM_CTRL` 15, matching the production
  flashing station (#47).

## [0.8.14] - 2026-10-01

### Added

- `tests/halo_mainboard`, a factory test for bare Halo main PCBs at the
  flashing station. It is written raw at 0x80000000 over SE-UART (about
  117 KB), runs at boot, and reports machine-parseable results on the
  console as `FT <test> PASS|FAIL|SKIP <detail>` lines ending with
  `FT DONE`. It covers the Secure Enclave and EUI, the crystals, BLE
  advertising, RAM, MRAM, battery sense, the accelerometer, the
  magnetometer, the microphone, and the display/camera connector parts.
  Releases publish it as `halo-mainboard-test-X.Y.Z.bin`, and PR CI
  builds it (#45).

### Fixed

- `VERSION.txt` on releases records the build date again. The date format's
  quotes were escaped wrongly inside the CI container script, so `date`
  failed and the field was left empty (#44).

## [0.8.13] - 2026-09-29

### Added

- `tools/dfu_flash.py` flashes an app image to a device sitting in the
  bootloader's BLE DFU mode, for recovering a unit whose app won't boot.
  `FLASHING.md` documents the recovery flow (#39).

### Changed

- Releases now also carry the MCUboot bootloader
  (`halo-bootloader-X.Y.Z.bin`), the factory test firmware
  (`halo-factory-test-X.Y.Z.bin`, a raw image for wired flashing) and a
  `SHA256SUMS` file. Debug and release builds share one bootloader, so the
  `-debug`/`-release` bootloader pair is replaced by a single file.
  `VERSION.txt` and the pre-release notes now record the commit actually
  built instead of the workflow's dispatch ref, plus the digest of the CI
  build image and the compiler version, so a release can be rebuilt
  byte-for-byte (#41).
- `libmpix` is pinned in `west.yml` by commit SHA rather than by its
  `v1.2.0` tag, like every other project (#42). Builds are unchanged.

### Fixed

- Ship mode (the level-3 long press) now checks that the shutdown device is
  ready before formatting the filesystem, checks the format's result,
  invalidates the in-RAM BLE bond table straight after the wipe, and reboots
  if the PMIC shutdown returns (#38). Before, a failure after the format left
  the device running with `/lfs` erased and a stale bond table.
- The factory test firmware (`tests/halo`) builds again against the
  current board definition. PR CI now builds it too (#41).

### Documentation

- `FLASHING.md` notes that a host's stale GATT cache can make working
  firmware look dead (#39).

## [0.8.12] - 2026-09-22

### Changed

- `require()` no longer caches modules in `package.loaded`; it loads and runs
  the file on every call, as the original Frame firmware and the Halo
  emulator do. Apps are started by `require()`-ing their main module, so
  with the cache (added in 0.8.8, #260) an app that exited its main loop
  cleanly could not be started again without a VM reset, and a module
  re-uploaded mid-session kept running the old copy. The `package` global
  is gone with it. A module that returns nothing now yields `nil` from
  `require()` rather than `true`. A module `require()`d from two places is
  loaded twice, so stateful modules (e.g. `data.min`, which registers the
  BLE receive callback) should be required once by the app and passed down.

### Fixed

- A break (Ctrl+C) is now raised exactly once. The break hook raised
  `interrupted` on every VM instruction until the running chunk had fully
  unwound, and `frame.sleep()` / `frame.standby()` raised a second
  `interrupted` of their own, so a `pcall` that caught the break was broken
  again on its next instruction and a script could not handle a break and
  clean up. The hook is now the only source of the error and raises it once;
  a `pcall` handler runs to completion. Restart (Ctrl+D), exit and
  light-sleep wake still unwind the chunk fully.
- Callbacks registered from Lua persist across a break. A break cleared
  `frame.bluetooth.receive_callback`, all `frame.button` callbacks, the
  `frame.imu` tap callback and the `frame.compression` and ANCS callbacks
  (and the ANCS subscription), so code that registers a callback once and
  relies on it across a break stopped receiving events. Only a VM restart
  (Ctrl+D) clears callbacks now.

## [0.8.11] - 2026-09-21

### Fixed

- Every Halo distributed the same Identity Resolving Key during pairing
  (the stack's identity IRK was a build-time constant, and the per-unit
  key handed to the pairing `info_req` was not the one that reached the
  peer). Windows indexes LE bonds by peer IRK and rejects a second device
  presenting one it already holds ("trying to distribute an Identity
  Resolving Key that is already used by a paired device", BTHUSB event
  35), so a Windows PC could bond with only one Halo at a time. The IRK is
  now derived per unit as `SHA-256("halo-irk-v1" || EUI-64)` and the same
  key is used for both the stack identity and pairing distribution.
  Existing bonds are unaffected: Halo advertises with its static address,
  so peers never consult the stored IRK.
- `frame.display.bitmap()` with a `width` of 0 divided by zero in native
  code (the width is the row stride used to derive the bitmap height) on
  the 2/4/16-colour indexed paths, raising a UsageFault that rebooted the
  device and dropped the BLE connection. `width` is now validated
  (1–32767) on every colour format, and out-of-range values raise a Lua
  error instead. Reported by Sigolon
- `require()` loaded staged `/lfs` modules through `luaL_loadbuffer()`,
  which accepts binary as well as text Lua chunks. Lua's binary loader
  doesn't validate bytecode operands, so a malformed binary chunk could
  corrupt VM state or crash the interpreter; a client is only ever
  expected to hand us Lua source, so the loader is now restricted to
  text chunks. Reported by Sigolon

## [0.8.10] - 2026-09-17

### Fixed

- `mem_manager` heap operations are serialised with a spinlock. `halo_malloc`
  / `halo_free` are called concurrently from the Lua REPL thread, Bluetooth
  host callbacks and the sfxr thread, and `sys_heap` is not thread-safe; the
  `mem_ctx.lock` mutex was initialised but never taken (#11, #12)
- `frame.imu.raw()` / `direction()` no longer fail with `-116` (QMC6308 data-ready
  timeout) after `frame.standby()`. The standby SUSPEND handler PM-suspends the
  magnetometer, but the always-on IMU service never receives RESUME and
  `imu_hardware_init()` short-circuited on `hardware_configured` before its
  PM-resume block; the PM-state reconciliation now runs on every entry (#13)
- `frame.standby()` no longer throws `"interrupted"` after a break signal that
  arrived while nothing was sleeping: the interrupt flag is now reset on entry,
  as `frame.sleep()` already did. A break during standby still interrupts it (#14)
- `frame.bluetooth.receive_callback` lost packets under load: data writes
  that arrived while a script was inside `frame.sleep()` (or any blocking
  call) overwrote each other so only the last one was delivered, and a
  burst during a busy Lua loop arrived as one concatenated blob. The BLE
  data path is now a framed queue drained on the Lua thread — one client
  write is one callback, in order, and a full queue refuses the write at
  the ATT level instead of dropping it (#15)
- `frame.compression.decompress()` delivered only the last block of a
  multi-block LZ4 frame to `process_function`; it now runs the callback
  once per block, in order (#15)
- `frame.microphone.aad_callback` ran its Lua function on the microphone
  driver's thread, concurrently with the REPL thread; it is now queued and
  delivered on the Lua thread like every other callback (#15)
- Ctrl+D (VM restart) sent while a script was busy waited for the script
  to finish; it now unwinds the script like Ctrl+C does (#15)

### Changed

- All asynchronous Lua callbacks (BLE data, button, IMU tap, mic AAD, ANCS)
  and the Ctrl+C / restart / standby breaks share one runtime-owned Lua
  hook, so two events landing together can no longer displace each other.
  The dedicated `lua_data` thread and its 8 KB stack are gone
  (`CONFIG_HALO_LUA_DATA_TASK_*` removed); `CONFIG_HALO_LUA_MAX_DATA_SIZE`
  now sizes the frame queue (#15)

## [0.8.9] - 2026-08-27

### Added

- `frame.speaker.start{gain=0..12}`: per-stream digital pre-gain into the
  protection limiter — lifts quiet sources (un-normalized TTS) toward the
  loudness ceiling, compresses hot ones; transient per stream (#6)
- `frame.speaker.start{budget=10..100}`: per-stream energy-budget
  override up to a firmware-clamped maximum — higher = louder ceiling at
  more battery current; any override engages the fast limiter attack
  that makes raised budgets safe (bench-validated at 100 against
  worst-case content); all protection stays active; transient per
  stream (#6)
- True-peak clamp on the protection chain's weighted drive
  (`MAX98357A_AUDIO_PROTECT_PEAK_CAP_PERCENT`, default 300 %): backstop
  against tall transient spikes inside the energy limiter's integration
  window (#6)
- Display-aware speaker energy budget: while the display is out of power
  save its current load shares the battery-protection IC with the
  speakers, so the audio budget is reduced (default 20 points,
  Kconfig-tunable) and restored when the display sleeps, ramped smoothly
  even mid-stream (#6)
- Runtime protection-chain tuning API for bench/listening builds
  (`MAX98357A_AUDIO_PROTECT_TUNING`, off in production), and a
  psychoacoustic bass enhancer stage (off by default) (#6)

### Changed

- Speaker voicing rebalanced for loudness: deeper cuts in the
  vibrotactile lows, +4 dB top band, protection HPF 130 → 200 Hz —
  blinded on-head A/B: louder speech at equal buzz (#6)
- Speaker protection sidechain weights recalibrated from bench current
  measurements: supply current tracks drive amplitude (not frequency),
  so the per-band weights are now uniform and the energy budget caps
  current honestly for any spectrum (#6)
- Speaker limiter releases upward when its budget rises mid-clamp
  (previously the gain ratcheted down until the content itself went
  quiet) (#6)
- Battery readings average a four-conversion ADC burst per fetch (#5)
- BLE Lua RX and audio-RX characteristics refuse ATT offset (long/prepared)
  writes (`NO_OFFSET`), matching the rest of the GATT database; one ATT write
  is treated as one complete message (#7)

### Fixed

- BLE Lua RX write handler no longer underflows the ring-buffer length on a
  zero-length or offset write, and continuation fragments no longer drop a
  byte or gain a stray newline. Originally reported by @cjfreeze in #4; this
  fix takes the fuller approach (#7)
- BLE Lua RX handler routes a bare data marker (`send_data("")`) as an empty
  frame instead of passing the marker byte to the Lua REPL (#8)
- Reported battery level converges toward the measured charge at a
  bounded rate (at most one percentage point per update after three
  confirming samples) instead of holding monotonic between charger
  events (#5)
- Battery level filter seeds from steady-state readings taken 15 s
  after boot instead of the first three fetches; until seeding
  completes the raw measured level is reported directly (#5)
- `frame.GIT_TAG` is populated in CI-built images: the build container's
  workspace is marked safe for git, so the build-time `git describe` no
  longer fails silently (#3)

### Documentation

- PROTOCOL.md errata: advertising and pairing summary, display and SDK
  corrections; button/pairing/BLE docs aligned with multi-bond
  behaviour; pairing flowchart vendored into the repo; SETUP.md
  container-build section hardened (#1)
- `frame.display.get_font_list()` return shape and example
  corrected (#2)

## [0.8.8] - 2026-08-17

### Added

- Native single/double/triple tap detection with a tuned, runtime-configurable
  detector: tap callbacks receive a kind argument, `frame.imu.tap_config()`
  exposes the tuning knobs (#273)
- Button hold ladder: 1 s app event / 2 s power-off / 5 s pairing / 15 s ship
  mode, with audio cues at each threshold (#278)
- Boot splash draws the device name at 16 px while unpaired (#279)
- Optional battery-state gating of the boot/shutdown cues, with a configurable
  voltage floor (default 3400 mV) (#285)
- `require()` caches modules in `package.loaded`, as standard Lua does (#260)
- Microphone `bit_depth = 8` produces real 8-bit samples via post-pipeline
  downconversion (#271)
- Device test battery: runner, README, and ported/repaired tests across
  display, file, power-management, and throughput (#247, #255, #261, #262,
  #263, #265, #280)

### Changed

- Display font replaced: FreeMono GFX fonts → Dogica 8 px pixel font
  (−12.5 KB flash); `set_font` sizes are now multiples of 8 (#246)
- Boot/shutdown cues play at the app-wide volume (#282)
- UART console clocked from SYST_PCLK instead of an unmanaged oscillator (#257)
- Public-repo preparation: public README / setup / flashing docs, license
  attributions, pre-patched fork pins, generic device names (#245, #276)

### Fixed

- Display: `canvas_set_pixel` R/B channel order, global palette stored as RGB
  (was YCbCr-quantised, tinting the defaults), `palette_offset` no longer
  wraps (#281)
- `require()` returns the module's own values instead of the filename (#260)
- `frame.time.zone()` applies the sign to minutes on negative offsets, and the
  setter returns the resulting zone (#259)
- Deep-sleep policy lock is held across light sleep (#266)
- BLE could remain silent after a deep-sleep wake due to stale `noinit`
  connection state (#278)
- Async sound worker no longer starved by busy Lua threads (#278)
- `get_se_revision()` no longer reads past the end of its buffer (#264)
- Canvas font ascent measured from `'H'` instead of a raw glyph index (#258)
- IMU: `heading()` documented as host-side; tap callback errors when the
  trigger is unarmed (#269)

### Removed

- `frame.on_wakeup()` — it only ever fired synchronously inside `standby()`;
  use sequential code after the call instead (#268)

### Documentation

- LC3 frame duration units clarified (µs/10, matching the Alif enum) (#242)
- Speaker bit-depth claim corrected; camera `quality` documented as real (#270)
- Skills/agent notes: logs skill requires the FS log backend (#277)

## [0.8.7] - 2026-07-20

### Added

- On-device acoustic echo cancellation for microphone + speaker duplex, with
  opt-in voice-band mode (~300–3400 Hz) (#240)

### Changed

- Battery SoC computed from a non-linear charge/discharge model with a
  charger offset, improving % accuracy (#243)
- Python device tests migrated from frameutils to brilliant-ble (#241)

### Fixed

- IMU `direction()` pitch/roll computed in the host frame (#244)

## [0.8.6] - 2026-07-14

### Added

- Pairing-aware boot splash and new startup/shutdown sounds (#228)
- iOS ANCS client + `frame.ancs` Lua API (#230)
- LE Audio microphone source (MICP/TMAP) + `frame.microphone.status()` (#231)
- 5-slot multi-bond with pairing-window semantics (#232)
- OTA/DFU lifecycle logging (#234)

### Fixed

- Reliable deep-sleep shutdown (#227); display power-save state synced across
  reconnect / VM restart (#229)
- BLE security audit: encryption-gated services, bond-delete DoS, heap/UAF
  fixes, ANCS + LE-Audio hardening (#235)
- Idempotent zephyr/alif patch application (#226)

## [0.8.5] - 2026-07-04

### Added

- Boot logo splash before the Lua runtime and an SFXR startup chime (#219,
  #220)
- `frame.sound` Lua API: play, play_async, stop, is_playing, SFXR presets
- MCUboot self-confirms the image at the end of a successful boot (#217)

### Changed

- Speaker protection: current-proxy energy budget replaces the stacked
  stream-side HPF/limiter (#222)
- LC3 mute logic for garbage/PLC frames, with hysteresis (#222)

### Removed

- Vestigial `modules/frame/` (#221)

## [0.8.4] - 2026-06-23

### Added

- Standby AAD voice wake re-armed on every standby sleep (#206)

### Changed

- Microphone DMIC DMA block interval 100 ms → 20 ms (#213)

Factory SE flashing package attached to this release; later releases reuse it.

## [0.8.3] - 2026-06-12

### Added

- Log memory (#204)

### Fixed

- AAD wake-up; `discard-duration-ms` disabled (#208)

## [0.8.2] - 2026-04-24

### Fixed

- AAD wake-up (#199)

## [0.8.1] - 2026-04-13

### Added

- CI setup (#178); wake from AAD (#186); standby wakes from AAD and IMU (#189)

### Fixed

- Unstable AAD wake from light sleep / standby (#193)

## [0.8.0] - 2026-04-04

### Added

- LED patterns (#173); factory-mode filesystem wipe (#177)

### Fixed

- Light-sleep sequencing (#179); display `lua_Integer` format specifier (#181)

### Removed

- Unused board directories (#174)
