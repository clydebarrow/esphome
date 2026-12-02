# Filesystem base class (#23430)

[#23430](https://github.com/esphome/esphome/pull/23430) adds a `filesystem` base class on top of the `storage` block
devices: handle pools sized at codegen time, a mount on first use, and handles that go stale when the media changes.
The kit in `scripts/filesystem/` tests it with no SD card or flash chip: a RAM block device that can be ejected and
inserted, and a small filesystem that keeps everything on that device. Copy the folder and build from there with
ESPHome run from a checkout that has #23430 (or dev once it is merged): `components/` is a local
`external_components` source and `fstest.hpp` is an `esphome: includes:` header.

- `components/swapdisk/`: test-only `storage:` platform. RAM media with `eject()` and `insert(wipe)` (each one moves
  the media generation), read, program and sync counters, a `powerdown_cb` called from `on_powerdown()`, and
  `noinit: true` (ESP32 only) to keep the media in `.noinit` RAM across a software restart.
- `components/fakefs/`: test-only `filesystem:` platform, a flat directory in block 0 and a fixed run of blocks per
  file, with no heap use. File data goes to the media at once, file sizes only on sync or close (like FAT), so an
  unsynced write shows whether the shutdown path closed the file. `mount_result` injects a mount error.
- `fstest.hpp` + `common.yaml`: phase 0 runs the suites from `on_boot`: a round trip (seek, read, truncate, append,
  exclusive create, move, rename, listing, space), the file and dir pools, media change with open handles, 128
  eject/insert cycles with no call in between (256 generation steps: an 8-bit generation would make the old handle
  valid again), 300 remount cycles, a failed mount that is not retried until `mount()`, and 1000 open/close cycles
  with an allocation counter and one `malloc` as the positive control. It then writes `/shut.txt` without a sync and
  calls `App.safe_reboot()`; the `POWERDOWN` line gives the size on the media (300 means the file was closed on the way
  down). `SUMMARY phase0` and `SUMMARY shutdown` (logged from `on_powerdown`) carry the result; no `SUMMARY shutdown`
  line before the reboot means the shutdown check never ran.
- `fs32.yaml`, `fs66.yaml`, `fshost.yaml`: ESP32 (IDF), ESP8266 and host.

Notes:

- The phase is a `restore_value` global. The boot after the shutdown reboot sets it back to 0, so the next boot
  (a reset, or a flash of a component change that leaves `main.cpp` alone) runs again; a run key from
  `fnv1_hash(__DATE__ " " __TIME__)` also restarts at phase 0 when a rebuilt `main.cpp` is flashed in the middle of
  a run. The globals component saves the phase in `on_shutdown()`, which `App.safe_reboot()` runs; a
  `global_preferences->sync()` right after the assignment would save nothing.
- ESP8266: `strcmp` on a `fs_error_to_string()` result or a log tag crashes (LoadStoreError in the ROM `strcmp`), as
  both live in flash; compare with `strcmp_P(ram, flash)`.
- Allocation counting: `-Wl,--wrap=` of malloc, calloc and realloc on the ESP8266, `CONFIG_HEAP_USE_HOOKS` with
  `esp_heap_trace_alloc_hook` filtered to the loop task on the ESP32. On the RP2040 `mallinfo().uordblks` works, and
  the `on_powerdown` line never reaches the USB CDC log, so keep it in `__uninitialized_ram` and print it on the next
  boot.
- Negative control for the 16-bit generation: change it in `block_device.h` back to `uint8_t` in a throwaway tree and
  run `fshost.yaml`: the old handle is still open after the 128 cycles and its write lands on the new media.
- Config errors (bad paths, too many handles requested) need `esphome config`, and `esphome compile --only-generate`
  for the `request_open_handles` limit, which is checked at codegen time.

## The C library layer (vfs_path) on an SD card

`templates/filesystem-vfs-tab5-dut.yaml` with `templates/filesystem-vfs-test.hpp` (copy both into the scratch directory)
runs on an M5Stack Tab5 with a FAT formatted card in the slot (`sd_spi`, `fatfs` with `vfs_path: /sdcard`). At
boot it works only in `/sdcard/vfs-test`, which it removes at the end:

- write, stat, read back, append, seek and tell, `ftruncate()`, `O_EXCL` on an existing file, `ENOENT` for a
  missing one;
- `rename()` over an existing file (FAT refuses this; the VFS removes the target first, as POSIX does);
- `mkdir()`, `readdir()` with `d_type`, `rmdir()` of a directory that is not empty (refused) and of an empty one;
- two FreeRTOS tasks writing and reading their own files at once, 50 rounds each;
- then it leaves a file open, unbuffered, and calls `App.safe_reboot()`; the next boot checks the file has all its
  5000 bytes, which needs the filesystem's `on_shutdown()`.

Flash by USB, then `serial_capture.py PORT 90 OUT` covers both boots. Expected: `vfs_test: 22 passed, 0 failed`,
the restart line, then `after the restart: 1 passed, 0 failed`. A later reset runs it again, once.

The two-task check found that `sd_spi` fed the task watchdog from whatever task called it: `esp_task_wdt_reset:
task not found`, then a watchdog reset on `loopTask`, since that also skipped the main loop's own feed.
