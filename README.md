# Ink Handheld v0.6

Firmware and browser prototype for the Seeed Studio XIAO ESP32S3 Sense, a 3.7 inch 416 x 240 black and white e paper display, the Sense camera and microSD board, a 2000 mAh single cell LiPo battery, and one analog joystick with a push switch.

## Display resolution and driver

The UI is now laid out specifically for **416 pixels wide by 240 pixels high in landscape orientation**.

The sketch currently uses `GxEPD2_370_GDEY037T03`, which is the GxEPD2 driver for the 3.7 inch GDEY037T03 240 x 416 UC8253 panel. If the model printed on the panel or flex cable is **GDEW0371W7**, use `GxEPD2_371` instead. That panel is also 240 x 416 but uses a different controller.

Install a current release of GxEPD2. GDEY037T03 support was added in GxEPD2 1.6.4.

## Wiring

### Joystick

| Joystick | XIAO | ESP32 S3 GPIO | Notes |
|---|---|---:|---|
| GND | GND | | Common ground |
| +5V label | **3V3** | | Power the joystick from 3.3 V so VRx and VRy remain safe for the ESP32 |
| VRx | D0 | GPIO1 | Analog X |
| VRy | D1 | GPIO2 | Analog Y |
| SW | D2 | GPIO3 | Active low, select, deep sleep wake |

### E paper

| E paper | XIAO | ESP32 S3 GPIO | Notes |
|---|---|---:|---|
| CS | D3 | GPIO4 | Chip select |
| SDA / DIN | D10 | GPIO9 | SPI MOSI, not I2C SDA |
| VCC | 3V3 or module specified supply | | Check the exact driver board |
| BUSY | D7 | GPIO44 | Busy input |
| D/C | D6 | GPIO43 | Data or command |
| SCL / CLK | D8 | GPIO7 | SPI clock |
| GND | GND | | Common ground |
| RST, if present | D5 | GPIO6 | Change `EPD_RST` from `-1` to `D5` |

The Sense microSD board shares D8, D9, and D10 with the display and uses GPIO21 as its own chip select. The camera uses the dedicated Sense expansion connector.

### Battery percentage sensing

Use D4 as a battery voltage input through a resistor divider:

`Battery + -> 100 kΩ -> D4 -> 100 kΩ -> GND`

Do **not** connect battery positive directly to D4. The firmware averages ADC readings and estimates percentage from single cell LiPo voltage. The 2000 mAh capacity affects runtime, not the voltage to percentage calculation.

## Arduino setup

Install the ESP32 board package, GxEPD2 by Jean Marc Zingg, and Adafruit GFX Library. Select the XIAO ESP32S3 board and enable PSRAM for the Sense camera.

## Status bar

The top left shows the date. The top right shows battery percentage and a small phone icon while a phone is connected to the handheld WiFi access point.

The phone Sync page sends the phone time and timezone to the ESP32, allowing the date to stay correct through deep sleep while the battery remains connected.

## Home menu

The home menu contains Today, Reader, Workout, Photos, Server, Notifications, Sync, and Settings.

Today has a calendar icon. Reader has a book icon. Workout has a dumbbell icon. Photos has a camera icon. Server has a server rack icon. Notifications shows the unread or stored notification count rather than a separate icon.

## General controls

A short joystick press selects normal list items. Holding the joystick press for about 1.5 seconds enters deep sleep. Pressing the joystick while sleeping wakes the ESP32.

Circular menus select immediately when the joystick is pushed toward an item. No extra press is required.

## Today checklist

Today is now a proper navigable checklist.

Use Up and Down to move through items. Press toggles the highlighted item checked or unchecked. A **CLEAR COMPLETED** button appears at the bottom. Selecting it permanently removes checked items from the current Today list and rewrites `/goals.txt` with only the remaining items.

## Workout hub

The first Workout wheel uses:

- Up: Workout
- Right: Add Exercise
- Down: History
- Left: Exit

The category wheel uses:

- Up: Push
- Right: Back
- Down: Legs
- Left: Exit

Routine order is persistent. Exercises appear during a workout in exactly the order in which they were added to that routine. Removing an exercise closes the gap. Adding it again puts it at the end.

## Active workout flow

Starting a routine now jumps directly into the first exercise. There is no checklist or Clear Completed screen during an active workout.

Exercises appear one at a time in the exact order saved in the routine. When you press the large **LOG** button for the current exercise, that entry is saved and the next exercise opens automatically. After the final exercise is logged, the routine ends automatically.

The workout timer starts when the routine starts and continues across every exercise. Its displayed value refreshes every 15 seconds to reduce unnecessary e paper refreshes. When the final exercise is logged, the timer stops and a **WORKOUT COMPLETE** screen shows the total elapsed workout time and the number of exercises completed.

## Exercise logging

The logging screen is designed around a large, obvious **LOG** button.

The main row contains Sets, Reps, and Weight for the normal working sets. A smaller row below contains the separate final or last set Reps and Weight. This supports entries such as:

`3 x 8 at 135 lb`

with a separate:

`Last set: 6 at 115 lb`

Both values are saved and loaded as defaults the next time that exercise is opened. Bodyweight capable exercises display `BW` when weight is zero.

When an exercise is logged during a routine, the firmware immediately opens the next exercise. Logging the final exercise ends the workout and shows the total time.

## Reader navigation

Books are plain `.txt` files stored in `/books`.

While inside a book:

- Left: previous page
- Right: next page
- Down: exit the book and return to the book list
- Press: open Reader Tools

Opening a book resumes from its newest bookmark. If it has no bookmarks, it begins at the start.

## Reader Tools and bookmarks

Reader Tools is a circular menu with Bookmark, Bookmarks, Lookup, and Back.

Every book can store up to sixteen bookmark positions. Bookmark toggles the current page. The Bookmarks screen lets Up and Down navigate saved bookmarks, Press open one, Right delete one, and Left return.

Bookmarks are stored under `/bookmarks` using a hash of the filename.

## Chapter lookup and Bible lookup

The lookup label depends on the book.

For ordinary books, Reader Tools says **CHAPTER LOOKUP**. The lookup screen lets you choose a chapter number and GO. It searches for common headings such as `Chapter 5` and also supports Roman numeral chapter headings such as `Chapter V`.

For a detected Bible, Reader Tools instead says **BIBLE LOOKUP**. Bible Lookup provides Book, Chapter, Verse, and GO fields, allowing jumps such as `John 3:16`.

A filename containing terms such as `Bible`, `KJV`, `ESV`, or `NIV` is recognized as a likely Bible. For reliable verse lookup, use a text file whose verses contain references in ordinary text.

## Notifications

The notification screen is navigable with Up and Down. A **CLEAR NOTIFICATIONS** button appears beneath the list. Selecting it clears `/notifications.txt` and resets the displayed count.

## Photos

The Photos wheel uses Up for Camera, Right for Gallery, Down for Phone Sync, and Left for Exit. There is no video mode.

The camera preview targets roughly one e paper update per second. Capturing a photo stores the original full color JPEG and a separate black and white e paper thumbnail.

Color JPEGs are stored in `/photos`. E paper thumbnails are stored in `/thumbs`.

The thumbnail size is 400 x 168 so it fits cleanly inside the 416 x 240 layout with the status and control areas.

### Gallery screen saver

Open a photo in Gallery and press the joystick to toggle it as the sleep screen saver. When deep sleep begins, the selected monochrome thumbnail is drawn before the display controller powers down. E paper retains that image while sleeping.

The original JPEG remains full color for phone offload.

## Server dashboard

Server turns the handheld into a pocket dashboard for the home app server and the agent-runner projects on your computer. The handheld joins your home Wi-Fi as a normal client and talks to a small relay, `relay/ink_relay.py`, which does the heavy work: it checks the sites' `/health` endpoints, reads `agent-runner status` and `agent-runner needs` for each project, and calls Claude.

The dashboard shows:

- a summary line: when it last updated, how many sites are up, and how many things need you
- one row per site: a filled dot when it is up, an X when it is down, and the response time
- one row per agent-runner project: a triangle when a run is up, a dash when idle, and its latest status
- one row per item waiting on you, marked with `!`

Controls:

- Up and Down: scroll
- Right: refresh now (it also refreshes itself once a minute while open)
- Press: Ask Claude
- Left: back to the home menu, which also turns Wi-Fi off to save battery

Ask Claude is a menu of preset questions, because the joystick cannot type: What needs me?, What landed today?, Is the server healthy?, and What should I do next?. The relay sends the current status and today's agent-runner log to Claude and returns a short plain-text answer. Answers are paged: Right or Down for the next page, Left for the previous page or back to the questions. The question list comes from the relay, so changing `QUESTIONS` in `ink_relay.py` changes the menu without reflashing.

While connected, the handheld also sets its clock from internet time.

### Setting it up

1. On the computer that runs agent-runner, pick a token and start the relay. It needs [uv](https://docs.astral.sh/uv/) and an Anthropic API key:

   ```bash
   export INK_TOKEN=$(openssl rand -hex 16)
   ```

   ```bash
   ANTHROPIC_API_KEY=... uv run relay/ink_relay.py
   ```

   To keep it running, install `relay/ink-relay.service` as a systemd user service (instructions are at the top of that file).

2. Find the computer's address on your home Wi-Fi (for example `ip -4 addr`). The relay listens on port 8787. Give the computer a fixed address (a DHCP reservation in the router), or the handheld loses it when the address changes.

3. On the handheld, open Sync, connect your phone, and fill in the Server dashboard card: home Wi-Fi name and password, the relay address (for example `http://10.0.0.140:8787`) and the token.

Relay settings, all optional except `INK_TOKEN`:

| Variable | Default | Purpose |
|---|---|---|
| `INK_TOKEN` | required | Shared secret the handheld sends as a bearer token |
| `INK_PORT` | `8787` | Port |
| `INK_BIND` | `0.0.0.0` | Address to listen on |
| `INK_PROJECTS` | every folder with a `runner.toml` up to three levels under your home folder, except `~/runs` | Colon-separated agent-runner repos |
| `INK_SITES` | GoodCircle and Lace `/health` | Comma-separated `name=url` health checks |

### Security notes

- The handheld talks to the relay over plain HTTP on your home network, so anyone on that network who captures the traffic can see the token and the status text. The relay is read-only apart from Ask Claude, which spends API credit. Do not forward port 8787 through the router.
- The Wi-Fi password and token are stored in `/server.txt` on the device's storage in plain text, like the rest of its files. The Sync page never sends them back to the phone, it only shows whether they are set.
- The API key stays on the computer; the handheld never sees it.

## Phone Sync

Sync Mode creates a WiFi network named `INK-xxxxxx` with password `inkdevice`. Connect the phone and open `http://192.168.4.1`.

The phone page can edit Today's list, upload `.txt` books, send notifications, browse or save original color photos, set up the Server dashboard, and update the handheld date from the phone clock.

## Storage files

| Path | Purpose |
|---|---|
| `/books` | Text books and Bible files |
| `/bookmarks` | Per book bookmark offsets |
| `/photos` | Full color JPEG originals |
| `/thumbs` | Black and white e paper thumbnails |
| `/screensaver.txt` | Selected sleep screen saver photo |
| `/goals.txt` | Today list |
| `/notifications.txt` | Notifications |
| `/workout_state.csv` | Exercise values, routine order, and final set values |
| `/workout_history.csv` | Recent workout history |
| `/timezone.txt` | Phone timezone offset |
| `/server.txt` | Server dashboard Wi-Fi, relay address and token |

A microSD card is strongly recommended for photos and books. If the Sense microSD does not mount, the sketch falls back to LittleFS.