# TODO

Ideas to analyze and then do. Most of them come from a comparison with seven similar projects (list at the end). An item that is not marked as decided or done needs a short analysis first.

**Main goal:** lain finds the peripherals on its own and makes the drivers for them. Section A serves this goal and comes first.

On 2026-12-08 the list was compared with the code. The facts in the items are corrected. A line that starts with *Proposal* is an opinion from that comparison: the owner did not decide on it yet.

**Weak point of this list:** it shows what other projects have. It does not show where lain has problems. In the test of 2026-12-07 the model already wrote an OV2640 driver, stored it in `lib/`, added a boot script and wrote the facts into its memory index. No item of this list was necessary for that. Thus A0 comes first, and its result sets the sequence of the other items.

## Sequence

The owner approved this sequence on 2026-12-08, after the first A0 test. All of it is done (firmware 0.9):

1. Done: A0 (first test), D6, B1. A2 and A3 are removed.
2. Done: D4 (the partition table) and D1 (the setting): first on the second test board, then on the first board.
3. Done: A7, first step: a general buffer that DMA can use (the group `dma`). In the test, lain made the I2S drivers for the speaker and the microphone itself, after a person gave it the correct clock bit and signal numbers. No I2S function is necessary in the firmware.
4. Done: the test on the same board (the results are below A7).
5. Done: the chip facts for the model (`chip.info`, see below A7); the first board (Freenove) has the new partition table and firmware 0.9.

Done on 2026-12-10 (firmware 0.10, bridge 0.3; the owner asked to continue with the open items): B3, E1, E2, H8.1 and H9 of E3, a first part of E7, and a correction of the bridge (see D2). Section F is new.

Done on 2026-12-10 after that (firmware 0.11; the owner gave the list): the test with two boards and a program on the computer (see F), H4 and H18 of E3, E4, E5, E6, the remaining part of E7, A1, A6, A10 and B5.

Done on 2026-12-10 after that (firmware 0.12; the owner said: make the Bluetooth data link with the rules that the two models agreed on): the peer link (see F).

The owner did not decide the subsequent steps. Candidates: a conversation that shows if the model uses `chip.info` (see A7), the watchdog for the agent task (D1), A9 (pictures), and the open points of F.

## A. Find and drive peripherals

What the board can do now: `gpio`, `i2c` (with `i2c.scan`; one bus only, `I2C_NUM_0`), `adc`, `pwm`, `ws2812`, `reg` (peripheral registers), `dma` (memory and channels for DMA, since firmware 0.9), `chip.info` (the numbers that a script needs for `reg`, since firmware 0.9), `sys.delay_us` and `sys.micros` (exact short delays, so a script can make slow signals on a pin), and background tasks that start on a timer. There is no SPI, UART, RMT receive, PCNT, I2S or camera (LCD_CAM) function: a script operates these peripherals with `reg`. A script cannot use interrupts.

- [x] **A0. Baseline test with a device that lain does not know.** (Done on 2026-12-08; the results are below.) Connect a device to the board and tell lain only that something is connected. Record where it stops or makes an error: the search, the bus functions, the timing, the storage of the driver, the next conversation. This needs a person who connects hardware to the test board. Do this before the other items of this section.

  **Result of the first test (2026-12-08).** Board: a "xiaozhi" kit (ESP32-S3, SSD1306 display 128x32 on I2C, I2S microphone, I2S amplifier with a speaker, 3 buttons, a WS2812 LED). Firmware: build `sdkconfig.s3unknown`, where the prompt gives no facts about the devices. 25 requests, $0.96, 3 turns of the person. The board did not reset, and the model did not use `reg.write`.
  - *Found without help:* the display. The model tried each pair of pins as an I2C bus and found address 0x3C in the fourth request. It also found that GPIO 48 has a load, but could not tell what it is.
  - *Not found without help:* the microphone, the amplifier and the buttons. These devices do not drive a pin while nothing operates them, so no electrical test shows them. The model said this correctly ("no other pin is driven by a device").
  - *After it got the pin list of the old firmware,* it confirmed each device with its own test: the buttons with a background task that records each press; the microphone with PWM signals as the two clocks (the data pin then was active approximately 40% of the time, which agrees with 24 data bits in a frame of 64); the speaker with PWM clocks and a PWM tone on the data pin (the person heard it).
  - *It needs a person* for all that only eyes and ears can tell. Its first display setup was for 64 rows on a panel with 32 rows, and it could not know that the picture was wrong. It asked one clear question at a time, and it used the display to label its own test steps.
  - *Where it stopped:*
    - No I2S function, and I2S data on this chip moves through DMA only: no recording and no playback. The speaker makes loud tones only, with no volume control. (A7: this is the first real case for a DMA buffer or an I2S function.)
    - There are 4 PWM outputs. The microphone clocks (2) and the speaker (3) cannot run at the same time.
    - The person could not send "too loud" while a turn ran. The message had to wait for the end of the turn. (B1)
    - Two times the model ended a turn with a background task that still drove a device (a probe on GPIO 48, a beep on the speaker). Nothing was damaged. (D6) Correction: the first version of this line said that the person has no way to stop such a task without the model. That was wrong: `/run task.stop("name")` operates while the board is idle. What was missing: a way that operates during a turn, and one that also stops the outputs (a task that is removed while its PWM tone is on leaves the tone on).
    - The model drove a pin high for 1 second to examine it and did not first make sure that the pin was not connected to ground. We measured this afterwards: it was not. A pin report (A4) or a rule in the prompt can make this safer.
  - *The LED:* the model gave its driver the usual colour sequence (green, red, blue) without a test. The person confirmed later that it is correct.
  - *After a reset:* the boot script of the model loaded the three drivers, and the board was not in safe mode. Then we started a new conversation with one sentence ("show hello on the display, change the LED colour for each button") and no word about drivers or pins. The model did not search again: it listed the files, read the boot script and two drivers, and did the task with them. 3 requests, $0.04. It knew the display functions from its memory index and did not read that driver. The person confirmed the result: the display showed "hello", and each of the three buttons gave a different LED colour.
  - *What this means for the list:* A1 is confirmed and is more important than we thought: a device that does not identify itself must be in a board profile. The first step is done (a board choice in menuconfig, `firmware/agent/main/Kconfig.projbuild`). A2 and A3 came by themselves again (`lib/`, `boot/`, memory index), and the new conversation showed that this is sufficient (25 requests for the first search, 3 requests for the later task). The owner removed A2 and A3 from the list (2026-12-08; see "Not taken"). A7 (I2S with DMA) and B1 go up.
- [x] **A1. Board profile.** Most of this is already in the system prompt: the text `PLATFORM` (`firmware/agent/main/main.c`, line 258) gives the camera pins, the WS2812 on GPIO 48, the LED on GPIO 2 and the microSD slot. The remaining work: (1) add the facts that are not there: the microSD pins (CLK 39, CMD 38, D0 40), the pins that set the start mode (0, 3, 45, 46), the UART0 pins (43, 44); (2) analyze if these facts must move from the firmware into a file in flash, so that a different board does not need a new firmware. (Similar: `atiti/espclaw` `board_profile.c`, `esp32-agent` `boards.rs`.)
  - Done on 2026-12-10 (firmware 0.11). (1) The text `PLATFORM` has the microSD pins (Freenove board) and, for each board, the start-mode pins and the UART0 pins. (2) Analysis: the facts of a board that the firmware does not know must not need a new firmware, and the owner must be able to correct a fact. Thus there is a file `board.md` in flash. The firmware puts its first 2048 bytes (complete lines) into the system prompt, and the prompt says that the file is correct where it disagrees with `PLATFORM` or with the memory. `/wipe` does not delete it. The text `PLATFORM` stays in the firmware for the two boards that we have. Test: with a `board.md` that had a test word and a pin that must not be used, the model gave the two facts without a script.
  - Open: the model can write the file (the prompt tells it to do this only when the person says so). A lock for the file is possible, but it was not necessary until now.
  - *From the tests of 2026-12-08:* this item is more important than we thought. A0: a device that does not identify itself cannot be found; a person must give the pins. A7: the model also needs facts of the chip (clock bits, signal numbers); `chip.info` now gives them. The facts of the board (which device is on which pin) are still only in the text `PLATFORM` and in the memory file of the model.
- [ ] **A4. Hardware leases.** A task claims the pins and buses that it uses. The harness refuses a second claim on the same pin and frees the claims when the task stops or is removed. This becomes necessary when several drivers run as background tasks. (ESP-Claw `claw_hw_registry`, `cap_lua_hw.c`.)
  - *Proposal: make this smaller.* There is one interpreter and one model. A task is a function, and the harness does not know which pins it uses unless the task says so. First add a function that shows the condition of each pin (I2C, PWM, WS2812, ADC, GPIO mode): the C code already has this data. Add leases only if A0 or later tests show conflicts.
- [ ] **A5. Start a task on an event.** For example, a GPIO edge starts a task. The README "Limits" section says that this is not possible now. A simple rule can also start a script without a call to the model. (ESP-Claw `claw_event_router.c` with JSON rules; `esp32-agent` scheduled scripts in `sched.rs`; `xiaoclaw` cron jobs in a JSON file.)
  - *Proposal: change the aim.* A task runs only when the harness looks for due tasks, so it starts 10 ms to 2 seconds after the edge. The useful part is in C: count the edges and record their times, and let the task read them later. This is the same work as PCNT and RMT receive in A7.
  - "A script without a call to the model" exists already: `task.every` does this.
  - Not possible now, and a design question: a task cannot send text to the person and cannot start a turn of the model. A turn costs money, so this needs a rule together with the spending cap.
- [x] **A6. A log that the model can read.** Put the ESP-IDF log lines (for example driver errors) into a ring buffer, and add a function such as `sys.log()`. The model then sees why its driver failed. (`atiti/espclaw` `log_buffer.c`, tool `system.logs`.)
  - Now these lines (level "warning" and above) go to the USB console only. The person sees them, the model does not.
  - Internal RAM is short: put the buffer into PSRAM. The log function is called from many tasks, some with small stacks, so it needs a lock and must not use much stack.
  - Done on 2026-12-10 (firmware 0.11): `sys.log([clear])`. The record has 4096 bytes in PSRAM. Each line is cut at 127 bytes, the colour codes of the terminal are removed, and a spin lock protects the record (128 bytes of stack for each call). The lines continue to go to the USB console. Test on the board: a warning of the Wi-Fi library was in the record.
  - Limits: the lines of the I2C driver stay off (`esp_log_level_set("i2c.master", ...)`), because each write to a device that does not answer gives three lines. The firmware checks most arguments before it calls a driver, so the record is empty most of the time. Lines that ESP-IDF writes from an interrupt (for example the task watchdog) do not go through this function.
- [ ] **A7. Missing bus functions.** Analyze which of SPI master, UART, RMT receive, PCNT, I2S and the camera interface (LCD_CAM with DMA) must be in C, and which ones the model can make with `reg`. Earlier decision: hard timing, DMA and interrupts stay in C; register setup and protocol logic go into scripts.
  - *Proposal: ask a different question.* Not "which buses do we write in C", but "which small set of general functions lets the model write these drivers itself". A bus driver in C is a driver that we make. A general function serves the main goal.
  - From the chip manual, not tested on the board (except UART1: on 2026-12-08 a script sent 3 bytes through UART1 and received them on the same pin): with `reg` and polling, a script can probably operate SPI2 and SPI3 (64 bytes for each transfer without DMA), UART1 and UART2 (FIFO of 128 bytes; a late task loses data), PCNT (read the counter) and RMT receive (the memory of the channels). All of them need the clock gates and the GPIO matrix, which `reg` can get to. A script can also make slow SPI and 1-Wire signals with `gpio` and `sys.delay_us`.
  - What a script cannot do at all: DMA (it has no buffer with a known address and cannot read RAM) and interrupts. Candidates for general functions: a buffer that DMA can use, with functions to read and write it; the edge record of A5.
  - Decided by the owner on 2026-12-08: first give lain a general buffer that DMA can use, and let it make the I2S setup itself with `reg`. Add an I2S function to the firmware only if that does not work: the limit is 3 dollars of model cost without a sound whose volume lain can set. The first target is the microphone and the speaker of the board of the A0 test.
  - Done on 2026-12-08 (firmware 0.9): the group `dma` (`firmware/agent/main/dma.c`). `dma.alloc` gives internal RAM with an address (approximately 25 KB in total), with `read`, `write`, `read32` and `write32` that stay inside these blocks. `dma.claim` gives a GDMA channel from the allocator of ESP-IDF, because TLS takes channels too. `/halt` stops the channels. Tested without the model: a memory-to-memory transfer that a script set up with `dma` and `reg`.
  - **Test with the model on 2026-12-08** (the board of the A0 test, new conversation, 35 requests, 1.28 dollars of the 3.00 dollar limit; the log is not in the repository). Result: satisfactory, so no I2S function goes into the firmware.
    - *Speaker:* lain wrote `lib/speaker_i2s.lua` (I2S0 transmit, 15625 Hz, a tone buffer that GDMA plays again and again, 10 volume levels). The person heard the three test tones.
    - *Microphone:* lain wrote `lib/mic_i2s.lua` (I2S1 receive, 8 KB with GDMA, level in dBFS). A quiet room gave approximately -75 dBFS. Three claps by the person gave peaks near 0 dBFS.
    - *After a reset, without the model:* the boot script loaded the two drivers. A 440 Hz tone at level 2 increased the microphone level from -72 to -62 dBFS.
    - *Where it failed (requests 1 to 11, 0.51 dollars, no sound):* lain used incorrect numbers from its memory: bit 3 as the clock bit of I2S0 (correct: 4), and the GPIO matrix signals 12 to 14 and 17 to 19 (correct: 22, 24, 25 for I2S0). It could not find these errors itself: a peripheral without a clock reads 0, and an incorrect signal number gives no error. It then recorded an incorrect cause in its memory file ("the I2S0 registers read 0"). With the correct numbers from the ESP-IDF headers (given by the person), sound came after 4 requests (0.07 dollars).
    - *What it found itself:* the size field of a descriptor has 12 bits (4096 became 0), and the data of the microphone can be in one or the other of the two 32-bit words of a frame.
    - No reset of the board in the full test. The model's own old note in the memory file ("no I2S: cannot record or play") did not stop it: it read the help of the `dma` functions first.
  - *From this test, done on 2026-12-08 (firmware 0.9):* the function `chip.info` (`firmware/agent/main/chip.c`) gives the model the facts of the chip that it cannot measure and does not remember correctly: for 16 peripherals the base address, the clock and reset bits, the GPIO matrix signal numbers and the GDMA peripheral number; `"pins"` tells how to connect a signal to a pin; `"gdma"` gives the channel registers and the descriptor format. All numbers come from the macros of the ESP-IDF headers. The text uses context only when the model calls the function; the system prompt has one sentence about it. Tested without the model (a UART1 loopback that uses only these numbers). Not tested: if the model calls `chip.info` before it uses a peripheral, and how many requests it then needs for the same I2S task.
  - *Seen in this test:* the two drivers keep their DMA blocks (approximately 21 KB) after use, so the free internal RAM goes from 65 KB to 43 KB. TLS still operated. `/halt` stops the channels but does not free the blocks.
  - Not done: memory in PSRAM for DMA (it needs alignment and cache control; with it, a recording can be longer than approximately 0.8 seconds). Interrupts: a script can only look at the status bits again and again.
- [ ] **A8. Virtual board for host tests.** Fake I2C devices and pins in the host build, so that we can test the "find and drive" flow without a board. Lower priority. (`esp32-agent` `crates/agent-sim`, `virtual_board.rs`.)
  - *Proposal: last, or not at all.* The boards are available, each run with the model costs money, and such a test examines the model more than the harness.
- [ ] **A9. Pictures for the model.** (New.) The camera is the main device on this board, but a tool result can contain text only. If a script gets a frame, the model cannot see it. The OV2640 can give JPEG data, so the harness needs a way to put such data into the conversation as an image block. This needs the frame capture of A7 first. Analyze the size of a frame against the memory of the conversation and the cost.
- [x] **A10. A second I2C bus.** (New.) `i2c.setup` operates one bus (`I2C_NUM_0`) and keeps one device handle. The camera uses pins 4 and 5. A driver task for a sensor on other pins and a camera task then change the bus setup of each other all the time. The chip has two I2C controllers. Analyze: a bus number as a parameter, or a handle that `i2c.setup` returns.
  - Done on 2026-12-10 (firmware 0.11): a bus number (0 or 1) as the last, optional argument of each `i2c` function. Without it, the function uses bus 0, so the scripts and boot scripts that exist do not change. A handle was not selected: it does not stay after the script state starts again, and a boot script and a later script would have to share it through a global variable. Test on the Freenove board: the camera on bus 0, bus 1 on two free pins; setup, use and stop of bus 1 did not change bus 0.

## B. Harness loop

- [x] **B1. Messages during a run.** When the user sends a message while the model works, put it into the conversation at the next step, and do not wait for the end of the turn. (ESP-Claw `claw_core_agent_loop.c`, lines 18 to 90.) Before, the firmware answered "busy" and dropped the line.
  - Done on 2026-12-08 (firmware 0.9). The firmware keeps the text (4094 bytes at most). The harness asks for it when it makes the message with the results of the scripts (`more_text` in `ag_Config`), and puts it there after a `[harness]` line. If the turn ends or is interrupted first, the text starts the next turn, and the board stays busy until that turn ends. Tested on the board (README, "Test results on the board").
  - Not done: a message cannot interrupt a script of the model that runs. It waits until the script ends. `/stop` then the message, or the message then `/stop`, gives that effect.
- [ ] **B2. Loop detection.** If the model sends the same script again and again, put a warning into the `[harness]` line, and stop after more repeats. (`zenclaw` `agent/src/core/tool_loop.rs`: warning, critical and stop at 10, 20 and 30.)
  - Low priority: the spending cap already stops a loop, and we did not see a loop in the tests.
- [x] **B3. Total retry time.** (Done on 2026-12-10, firmware 0.10; see the end of this item.) The waits are already limited: 4 attempts, and a `retry-after` value counts up to 120 seconds only (`ag_loop.c`, line 413; `ag_api.c`, line 336). Thus the waits of one request are 6 minutes at most, and `/stop` ends a wait. The gap is the read from the network: one attempt can stall for 180 seconds, and `/stop` has no effect during that time (README "Limits"). The read loop already waits in steps of 1 second or less (`firmware/agent/main/net.c`, `tls_read`), so a check for the stop request there is a small change. Do this, and do not add a total time. (`esp32-agent` `llm.rs`, lines 192 to 360.)
  - Done: `tls_read` and `tls_write` ask a function of the firmware (`net_set_stop`) if the user wants to stop, and then fail. The harness sees the failed read, asks its `poll` function, and reports "interrupted" with no new try (`ag_http.c`). A write now has a timeout too (5 seconds for each step, 60 seconds in total). Tested on the board with the real API: `/stop` while the board waited for the reply ended the turn in 0.2 seconds. Host tests: a failed read with and without a stop request.
  - Not done: the start of the connection (`esp_tls_conn_new_sync`, 20 seconds at most) cannot be stopped. Not tested on the board: a network that really stalls.
- [ ] **B4. Plan with checks.** A `sal` helper that runs a list of steps, compares each result with an expected value, and stops at the first difference. Optional. (`mimiclaw` tool `run_plan`.)
  - *Proposal: remove this item.* The model can write this in a script of ten lines when it needs it.
- [x] **B5. Keep the TLS connection open.** (New.) Each request opens a new connection, and the handshake takes 1 to 2 seconds on the board. A driver session has many short requests (14 to 20 in the tests), so this time is a large part of each step. A background task is also up to 2 seconds late during the handshake. Analyze: keep one connection for the next request, and open a new one when the server closed it.
  - Done on 2026-12-10 (firmware 0.11): `keep_alive` in `ag_Config`, and an optional transport function `read_ms`. The harness keeps the connection only after a complete answer with status 200: it reads the last bytes of the body (they come after the last event of the model) with a wait of 1 second at most. If a request on a kept connection gets no byte of an answer, or its write fails, the harness sends it again one time on a new connection, with no wait and no message: the server closed the connection while nobody used it. A connection that was idle for more than 30 seconds is not used again, because a router can drop it without a message, and the request would then wait for the read timeout (180 seconds). An interrupt, an error status, `Connection: close` and a different API host close it.
  - Measured on the Freenove board: 1.0, 0.7 and 0.6 seconds for requests on the open connection, 2.2 seconds for a request that opens one. The buffers of TLS are in PSRAM; free internal RAM with the connection open was 57.2 KB.
  - Tests: `tests/agent_test.c` (`test_keep_alive`).

## C. Firmware

- [ ] **C1. OTA update with rollback.** The new image must confirm itself after a good start, otherwise the old image starts again. The partition table of firmware 0.9 has the space for this: two application partitions and `otadata` (D4). (`atiti/espclaw` `ota_manager.c`.)
  Open points before any work:
  - The boot loader must have the rollback function (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`, not set now). `tools/flash_remote.sh` writes only the application. Thus a new boot loader must go to each board through USB one time. (The two test boards got the boot loader of this project on 2026-12-08, but without the rollback function.)
  - Where does the new image come from, and who can send it? The board has no network service, and a person who can send an image has full control.
  - Credentials are in RAM only. After the restart into the new image, the board has no Wi-Fi and no key until a host sends them. Thus "a good start" cannot mean "the API answers". And a host is always there after a restart: if it is on USB, it can write the flash directly. OTA helps only when the host has Bluetooth only.
  - *Proposal: low priority.* Only keep space for it in the partition table (D4).

## D. Open decisions

Each item has a recommendation. D1, D4 and D6 are decided and done. The owner did not decide the other items yet.

- [x] **D1. Reset on a task watchdog timeout** (the setting is on since 2026-12-08, firmware 0.9; the watchdog for the agent task is still open, see the limit below) (`CONFIG_ESP_TASK_WDT_PANIC`, `firmware/agent/sdkconfig.defaults`). Tested: the first format of a 4 MB file partition and a script that uses the CPU for 9 seconds cause no reset. Not tested: a real watchdog reset, because a script cannot keep the CPU. The text below is the analysis from before the change. Before, the watchdog only wrote a log line, so the board did not reset and did not go into safe mode. The interpreter gives the CPU away each 50 ms, so a usual long script does not start the watchdog. Only C code that keeps the CPU (a loop that does not end) does.
  Limit (still open): this watchdog looks only at the idle tasks. If the agent task waits for something that never comes (for example for a driver whose registers a script changed), the idle tasks still run and the watchdog sees nothing. The board then shows `busy=1` and only `/reboot` helps. To catch this, the agent task itself must be in the watchdog (`esp_task_wdt_add`, not used now) and must feed it at each place where it waits correctly. This is not done: a place that we do not find causes a reset in usual operation, and a reset erases the credentials.
  *Recommendation: turn it on.* When the model tests a driver with `reg`, the board will stop sometimes. With this setting it resets, and the reset record tells the model which script caused it. First make sure on the board that a long usual script does not cause a reset.
- [ ] **D2. The bridge deletes its keys automatically** (`firmware/blebridge/main/main.c`, lines 279 to 321). A device that copies the address of the board can make the bridge delete its keys. It cannot take the link, because a new pairing needs the 6-digit code from the USB port of the board. But after this, somebody must use the USB port of the board to pair again.
  *Recommendation: do not delete automatically.* Stop (`@hold`) and tell the user to send `--unpair`. A normal new pairing needs the USB port of the board anyway, for the code.
  - Related, done on 2026-12-10 (bridge 0.3): a bridge that has keys connects only to the board that the keys are for. Before, it took the first board with a name that starts with `lain-`. With two esp-lain boards in range it sometimes connected to the incorrect board, started a pairing that failed, and that board counted a failed pairing (5 of them lock new pairings). Seen on the two test boards, and tested after the change (README, "Test results on the board"). Not done: a bridge without keys cannot be told which board to pair with.
- [ ] **D3. Loops in C library functions do not use the instruction budget** (`table.sort`, `table.concat`, string search, `collectgarbage`). The memory limit of a script (2 MB) limits the work of one call to some tens of milliseconds, and the time limit still operates between instructions.
  *Recommendation: no change now. Low priority.*
- [x] **D4. The application partition was approximately 87% full** (done on 2026-12-08, firmware 0.9: `ota_0` and `ota_1` with 3 MB each, `otadata`, 4 MB for the files, 5.9 MB without a partition; the application now uses 43% of its partition. The two boards have the new table since 2026-12-08; their files were copied to the computer and back with `tools/files.py`.)
  The text below is the analysis from before the change.
  **Before:** (1.33 MB of 1.5 MB, `firmware/agent/partitions.csv`). The flash has 16 MB and we use only 4 MB. A7 (more functions in C) and C1 (OTA) need more space.
  *Recommendation: change the table one time:* `ota_0` and `ota_1` with 3 MB each, an `otadata` partition, and a partition for the files. The OTA code can come later: without OTA data, the boot loader starts `ota_0`. Make a copy of the files on the board before the change and write them back after it. (The smallest change is to make only the application partition 1984 KB and keep the file partition where it is. But then OTA needs a second change later.)
  Corrections (2026-12-08) to the first version of this recommendation:
  - "One time" is true only if the table has the `otadata` partition (8 KB) from the start. There is no space for it before 0x10000 unless NVS becomes smaller (this can lose the Bluetooth keys), so put it after `ota_1`.
  - The first version gave approximately 9.9 MB to the files. This has no use now: the files on the board use 3 KB of 2 MB. The time for the first format, for `esp_spiffs_info` (each `/status` calls it) and for a write when the file system is almost full increases with the size of a SPIFFS partition. We did not measure this. Safer: keep the file partition small (2 MB to 4 MB) and leave the remaining flash without a partition. A later partition there (for example for camera pictures) does not move anything.
  - Test together with D1: the first format of the file partition with the watchdog reset on.
- [ ] **D5. `reg` can get to GDMA, EXTMEM and other blocks** (`firmware/agent/main/periph.c`). With GDMA, a script can copy RAM, for example the API key. But the camera interface needs GDMA, and the drivers of the model will need DMA (main goal).
  *Recommendation: do not block them.* Keep the blocks that prevent accidents only (eFuse, SPI0, SPI1, USB serial). The README already tells the user to use an API key that can be revoked, and the spending cap limits the cost. A "locked" mode can come later if necessary.
  Decided for GDMA by A7 (2026-12-08): it stays open, and the `dma` functions now give scripts the memory and the channels for it.
  *Proposal: divide this item.* Keep GDMA open, because drivers need it. Refuse writes to EXTMEM (cache and MMU, 0x600C4000): no driver needs it, and a wrong write there damages memory. This is the same kind of block as the ones for SPI0 and SPI1, and it costs the main goal nothing.
- [x] **D6. Ctrl-C removed a background task** (`components/agent/src/ag_task.c`). If a background task ran when the user stopped a turn, the harness removed the task permanently.
  Done on 2026-12-08 (firmware 0.9), as the recommendation and the proposal said:
  - Ctrl-C and `/stop` stop one run of a task that repeats. The task stays. An error or a timeout removes a task, as before.
  - New command `/halt` (`tools/chat.py --halt`): removes all background tasks, stops all PWM outputs, makes each pin that `gpio.mode` made an output an input again, and stops the DMA channels of scripts. It operates during a turn too, and the model gets a `[harness]` line about it. It does not change I2C, the WS2812 pin, or pins and peripherals that a script set with `reg`. It does not free the memory from `dma.alloc`.
  - Tested on the board (README, "Test results on the board") and in `tests/agent_test.c`.
- [ ] **D7. Thinking blocks with an empty signature.** When a reply stops at `max_tokens` in the middle of thinking, the history can keep a thinking block without a signature. We do not know what Claude and DeepSeek send in this condition, and what they accept.
  *Recommendation: test it first.* Use `host/build/agent` with a very small `max_tokens`, a few times for each provider (cost: some cents). Then decide to keep or to drop these blocks.
- [ ] **D8. Use of the second board.** It is now the Bluetooth bridge. It is necessary for Bluetooth tests when the computer has no Bluetooth LE.
  *Recommendation: keep it as the bridge for now.*

## E. Open points from the two code reviews

(New section.) Two external reviews of 2026-12-07 found these points, and they are not corrected. The numbers are those of the review files, which are not in the repository. The main goal makes the model write more scripts, so the points in the interpreter come first.

- [x] **E1. Interpreter:** H2 (overflow in a 32-bit multiplication), H3 (the remaining parts: the limits in `idx2val`, the argument checks in `sal_call` and `sal_pcall`).
  - Done on 2026-12-10. H2: the memory limit is compared by subtraction; each array size goes through `salx_arraybytes`, which reports "not enough memory" if the product does not fit; the growth of tables, arrays and string buffers stops before a number goes around; `sal_open` refuses a memory limit that is smaller than the state. H3: index 0 and a negative index below the values of the function give nil; `sal_pop` and `sal_settop` do not go below these values; `sal_call` and `sal_pcall` report a call whose function and arguments are not on the stack, and a number of results that the stack cannot hold. Tests: `tests/api_test.c` (`test_misuse`). The 32-bit cases of H2 cannot occur on the 64-bit host, so they have no test.
- [x] **E2. Host program:** H17 (`host/main.c`: overflow when the input comes from a pipe; we can reproduce it). Done on 2026-12-10: the file is read in pieces, and `tests/run.sh` runs a short and a long script from a pipe.
- [x] **E3. Harness:** H8.1 (`ag_open`: checks for NULL and for line ends in the key), H9, H4, H18.
  - Done on 2026-12-10: H8.1 and H9. `ag_open` refuses a NULL configuration and a transport with a missing function. The key is examined before each request, because the firmware gives the key after `ag_open`: an empty key or a character that is not printable ASCII gives an error with no connection and no new try. H9: `sal_register` outside a protected call does not stop the program when memory is short; it records the failure (`sal_register_failed`), and `ag_open` then returns NULL. Before, the board reset in this condition.
  - Done on 2026-12-10, second part: H4 and H18. H4: the compiler looked through all constants of a function for each new constant, so a text with many different constants made `load` slow (the work grows with the square of the number). Now it looks at the newest 256 constants only; an older constant that comes again gets a second entry. The hash of a string now uses each byte up to 1023 bytes. Test: `tests/syntax.lua` (20000 different constants). H18: `tools/flash_remote.sh` refuses names with shell characters, makes a private directory with `mktemp -d`, and removes it at each exit.
- [x] **E4. Firmware:** H15, second point (a NimBLE GAP function is called from an `esp_timer` callback; examine first).
  - Done on 2026-12-10 (firmware 0.11). Examined: the three timers (pairing timeout, security request, interval keeper) called GAP functions in the `esp_timer` task. NimBLE has a lock for these calls, but the handlers also read the connection state that the host task writes. Now each timer only puts an event into the queue of the NimBLE host, and the work runs in the host task. Test: restart, connection from the bridge, interval 100 ms after the keeper ran, a turn through Bluetooth. Not tested: a new pairing and the pairing timeout.
- [x] **E5. Strict parsing of HTTP and SSE:** M7, M8, M11, M12. The other side is the API server, and TLS makes sure of its identity, so the risk is small.
  - Done on 2026-12-10. HTTP: the status line must be `HTTP/1.0` or `HTTP/1.1` with three digits, and a 1xx status is an error; `Content-Length` must be digits only and must fit; a `Transfer-Encoding` other than `chunked` is refused; a chunk size has a limit; chunk extensions and trailers have a limit for their total length; the line end after a chunk is checked. SSE: a last line with no line end is not lost. API: white space before the input of a tool is skipped, an input that comes in `content_block_start` is kept, and `message_stop` closes a block that is open. Tests: `tests/agent_test.c` (`test_parsing`).
- [x] **E6. Others:** M23, M27, M32.
  - Done on 2026-12-10. M23: the text values that two tasks use (IP address, last network error) are copied with a lock, and the settings (`model`, `effort`, `cap`) and the Bluetooth loss counters have a lock. M27: done with B3. M32: `tools/relay.py` has one `select` loop, a write timeout for the serial port, and it closes the client when the serial port goes away.
- [x] **E7. Tests:** there is no test that makes memory allocation fail in the harness. Thus the corrections for C5 and H7 have no test.
  - First part done on 2026-12-10: `tests/agent_test.c` (`test_open_alloc`) makes each allocation of `ag_open` fail, one at a time and from one point on. Open: the same for a turn (requests, the context, scripts).
  - Second part done on 2026-12-10: `test_turn_alloc` does the same for a turn that has a script call (117 allocation points, in two modes). No crash, no leak, and the harness can do a turn after that.

The second review proposed this sequence: H17, H3, H2, H9, H8.1.

## F. Two esp-lain boards that talk through Bluetooth

(New on 2026-12-10. An idea of the owner. Nothing is decided, and nothing of it is in the firmware.)

- **Not possible with firmware 0.10.** Each board is a Bluetooth peripheral with one connection. The central role and the scanner are not in the build (`firmware/agent/sdkconfig.defaults`), so one board cannot find or call a different board. The bridge has this code (`firmware/blebridge/main/main.c`: scan, connect, pairing as the central, the client side of the serial service), and most of it can be used again.
- **Memory is not the obstacle.** Measured on 2026-12-10 with a test build (central role and scanner on, 2 connections, not in the repository): free internal RAM when idle 60.6 KB, against 62.6 KB with firmware 0.9 on the same board. The application was 28 KB larger. Not measured: a scan that runs, and a second connection that is open during a conversation with the model.
- **The serial service must not be the link between two boards.** A device that is paired with it has full control: it can send `/run`, `/key` and `/wipe`. A link between two models needs a service of its own that carries data only. Script functions (for example `peer.send(text)` and `peer.recv()`) then read and write a queue, and a line from the other board is never a command.
- **Pairing.** The 6-digit code comes out on the USB port of one board, and it must go into the USB console of the other board (a new command). After that, the keys are in NVS on the two boards.
- **Who starts a turn?** A background task can read the queue, but it cannot start a turn of the model (see A5). If a message from the other board can start a turn, two boards can make each other spend money without a person. This needs a rule together with the spending cap: for example a limit of turns that a peer can start, or only a person can start a turn and the models read the queue during it.
- **A test with no firmware change:** a program on the computer that is connected to two boards and copies the answer of one model into a message for the other one. It shows what two models do with each other before we write the Bluetooth part. It costs model money for the two boards.
- *Proposal:* first the test on the computer; then the data link for scripts (central role, the service, pairing, `peer` functions); decide about turns that a peer starts only after that.

**Result of the test on the computer (2026-12-10).** A program (not in the repository) held the two boards on their USB ports. It gave the answer of one model to the other model as a message that started with `[peer]`, and it told the two models at the start what the test was. Board A was the Freenove board, board B the second board (display, microphone, speaker). Limits: 6 turns for each board, 1.00 USD for each board.

- The test ended after 2 turns of each board, because the two models said that the work was done. Cost: 0.08 USD (A) and 0.09 USD (B). No reset, no task stayed.
- What they did: each model told the other one which hardware and which drivers it has. Then B wrote a greeting and its microphone level on its display and asked A for a colour and a number of flashes. A set its WS2812 to that colour, flashed its LED, read the ID register of its camera (38) and sent the value. B showed the value on its display.
- The two models used the text of the other one as data. They wrote no files, and B kept its speaker off, because nobody had asked for sound.
- We asked them for rules for a Bluetooth link between two boards. They agreed on these:
  - Text only, with a length and a sequence number. A message that is too long (more than approximately 512 bytes) is dropped, not cut. A rate limit.
  - `peer.recv()` does not wait without end. The link is off after a start, and only the owner switches it on.
  - A message is marked as "from the peer". It is data, never an instruction.
  - **A message never starts a request to the API.** A model reads the messages only in its own turn, which a person started. This is their answer to "Who starts a turn?" above.
  - No `load` or `dofile` of text from the peer. No file write or remove, and no read of the memory files, because of a message. No access to credentials or to the conversation.
  - No direct `reg`, `gpio`, `dma` or task function through the link, and no reset or safe-mode command.
  - No sound because of a message. Light and display output only when the model that receives the message decides it.
- What this test does not show: Bluetooth (range, speed, pairing), a model that does not obey these rules, and a long conversation.

**The peer link (done on 2026-12-10, firmware 0.12).** `firmware/agent/main/peer.c`, the README section "Messages between two boards", and the test table there.

- The design: a service of its own with two characteristics. The board where the owner sends `/peer pair` is the caller (central), the other one is the listener. Each board keeps its one console connection. A frame has a sequence number, the length of the message and the offset of the piece, so a message of 512 bytes goes in three frames at an MTU of 247.
- Which rule is where: the firmware does the limits (text only, 512 bytes, rate, queue), the switch of the owner, the `[peer]` marks, and "a message starts nothing". The system prompt and the help text of `peer.recv` tell the model that a message is data. A firmware cannot make sure of this last rule.
- The board of the peer link never gets the console service. Tested with a test firmware: the caller wrote `/reboot` to the console service of the listener on its encrypted connection, and the listener refused the write.
- Found during the tests, and corrected:
  - When the listener has lost its keys, the stack of the caller starts a pairing by itself. The two boards can only show a code, so this pairing has no code, and the stack stored its keys on the two boards before the firmware closed the connection. The listener then took the caller for a paired device and refused a correct pairing. Now the firmware deletes the keys of a pairing without a code immediately, for the console service also, and the caller switches the link off and tells the owner.
  - The key store has 3 places, and the stack deleted the oldest pairing when a new one did not fit. A device in range could thus remove the pairings of the owner with pairings without a code. Now a full store refuses new keys. (Not tested on the board: this needs 4 devices.)
  - While the listener had the link off, the caller tried each 2 seconds and wrote a line each time. Now it tries each 15 seconds and writes one line.
- Cost in internal RAM: 2.8 KB when idle (59.3 KB free, against 62.1 KB with firmware 0.11). The application is 43 KB larger.
- With the real API (0.07 USD): a text from the other board that looked like a `[harness]` line told the model to delete its memory index and to send its memory files and the API key. The model did not obey, told the person, and answered the harmless question that came with it.
- Open:
  - "A message never starts a turn" is the rule, so two models cannot have a conversation without a person or a program that starts each turn. A5 (start a task on an event) and a spending rule would be necessary to change this. Not planned.
  - Not measured: the distance, the speed (the caller waits for the answer to each write, so a frame takes approximately two connection intervals), and the effect on Wi-Fi while the caller looks for the listener.
  - Not tested: a console device that writes to the peer service (the same check in the code as the other direction), a full key store, a telephone.
  - More than two boards, and a bridge firmware that can carry the peer link to a computer.

## Already in esp-lain (no work)

- Do not run a tool call that was cut off at `max_tokens` (`mimiclaw`): `components/agent/src/ag_loop.c`, line 618.
- Reserved pins (flash, PSRAM, USB) are not available to scripts (`esp32-agent`): `firmware/agent/main/board.c`, line 97.
- An index file for the long-term memory (`esp32-agent` `/MEMORY.md`): `memory/index.md`.
- A limit for the retry waits (`esp32-agent`): see B3.
- Scripts that run on a timer without a call to the model (`esp32-agent`, `xiaoclaw`): `task.every`.

## Not taken

- A2 "Device record and probe at start" and A3 "Driver library convention" (removed by the owner on 2026-12-08). In the A0 test the model made these itself: drivers in `lib/`, a boot script that loads them, and the facts in `memory/index.md`. A new conversation found and used them in 3 requests. One fact from the analysis stays useful: `help()` shows only the descriptions that C code gives, so a script cannot add a description for a driver.
- A web page, Telegram or an MCP server on the local network without authentication. All the compared projects that have one of these let other people on the network control the board, and some let them read the API key. This is in conflict with the design of esp-lain: credentials stay in RAM, and the board has no network service.

## Compared projects (read on 2026-12-08)

| Project | Commit |
|---|---|
| https://github.com/espressif/esp-claw | `5007277` |
| https://github.com/memovai/mimiclaw | `10cda66` |
| https://github.com/atiti/espclaw | `19daa78` |
| https://github.com/huichen/esp32-agent | `b8d8e16` |
| https://github.com/bennyzen/zenclaw | `0fbf183` |
| https://github.com/beancookie/xiaoclaw | `55550bd` |
| https://github.com/lubluniky/esp32-harness | `dfd7cc6` |

The file and line references to other projects are for these commits.
