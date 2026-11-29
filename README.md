# Ink Handheld v0.7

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
| VRx | D1 | GPIO2 | Analog X |
| VRy | D0 | GPIO1 | Analog Y (read inverted in firmware, `INVERT_Y`) |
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

The Sense microSD board shares D8, D9, and D10 with the display and uses GPIO21 as its own chip select. The camera uses the dedicated Sense expansion connector. The camera sits rotated 180 degrees in the enclosure, so the firmware turns on the sensor's horizontal mirror and vertical flip; images arrive upright.

### Battery percentage sensing

Use D4 as a battery voltage input through a resistor divider:

`Battery + -> 100 kΩ -> D4 -> 100 kΩ -> GND`

Do **not** connect battery positive directly to D4. The firmware averages ADC readings and estimates percentage from single cell LiPo voltage. The 2000 mAh capacity affects runtime, not the voltage to percentage calculation.

## Arduino setup

Install the ESP32 board package, GxEPD2 by Jean Marc Zingg, and Adafruit GFX Library. Select the XIAO ESP32S3 board and enable PSRAM for the Sense camera.

## Status bar

The top left shows the date. The top right shows battery percentage, a small phone icon while a phone is connected to the handheld WiFi access point, and **NO SD** or **SD ERROR** when storage needs attention (see Storage). During a workout the elapsed time sits in the middle.

The phone Sync page sends the phone time and timezone to the ESP32, allowing the date to stay correct through deep sleep while the battery remains connected.

## Home menu

The home menu contains Today, Reader, Workout, Tools, Photos, Notifications, Sync, and Settings.

**Tools** groups the utilities in one list, with room for more: Timer, Document scanner and Bluetooth remote. The list shows a running timer and the last Remote host beside their rows. Left from any tool comes back to Tools.

Every item has an icon: a calendar, a book, a dumbbell, a wrench for Tools, a camera, a bell (with the stored notification count on the right), a phone for Sync and a gear for Settings. All eight fit on one screen. Inside Tools: a stopwatch, a scanned page and a Bluetooth rune.

## General controls

A short joystick press selects normal list items. Holding the joystick press for about 1.5 seconds enters deep sleep. Pressing the joystick while sleeping wakes the ESP32.

Circular menus select immediately when the joystick is pushed toward an item. No extra press is required.

**Left is back everywhere.** Where Left also has a job on the screen (previous page in a book, previous field in a lookup or log entry), it does that job first and goes back once there is nothing left to step back through. Sync returns to the screen it was opened from.

Every list looks and scrolls the same way: the selected row is filled black, a scroll bar appears on the right when the list is longer than the screen, long names are shortened with `...`, and the footer shows the controls on the left and a count or position on the right. Empty lists show a one-line hint.

## Display refresh

Each screen is drawn into a frame in RAM first and compared with what the panel already shows. Nothing is sent when nothing changed (for example a press that does nothing), and otherwise only the band of rows that changed gets a partial refresh, so moving through a list or the once-a-minute battery and 15-second workout timer updates only touch a few rows. A full refresh clears ghosting after every 30 partial refreshes (every 10 frames of the live camera preview), and Settings > Full refresh forces one.

## Today checklist

Today is now a proper navigable checklist.

Use Up and Down to move through items. Press toggles the highlighted item checked or unchecked. A **CLEAR COMPLETED** button appears at the bottom. Selecting it permanently removes checked items from the current Today list and rewrites `/ink/today.txt` with only the remaining items.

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

Books are plain `.txt` files stored in `/ink/books` on the microSD card.

While inside a book:

- Left: previous page
- Right: next page
- Down: exit the book and return to the book list (Left on the first page does the same)
- Press: open Reader Tools

The footer shows how far into the book the page is.

Opening a book resumes from its newest bookmark. If it has no bookmarks, it begins at the start.

## Reader Tools and bookmarks

Reader Tools is a circular menu with Bookmark, Bookmarks, Lookup, and Back.

Every book can store up to sixteen bookmark positions. Bookmark toggles the current page. The Bookmarks screen lets Up and Down navigate saved bookmarks, Press open one, Right delete one, and Left return.

Bookmarks are stored under `/ink/bookmarks` using a hash of the filename.

## Chapter lookup and Bible lookup

The lookup label depends on the book.

For ordinary books, Reader Tools says **CHAPTER LOOKUP**. The lookup screen lets you choose a chapter number and GO. It searches for common headings such as `Chapter 5` and also supports Roman numeral chapter headings such as `Chapter V`.

For a detected Bible, Reader Tools instead says **BIBLE LOOKUP**. Bible Lookup provides Book, Chapter, Verse, and GO fields, allowing jumps such as `John 3:16`.

A filename containing terms such as `Bible`, `KJV`, `ESV`, or `NIV` is recognized as a likely Bible. For reliable verse lookup, use a text file whose verses contain references in ordinary text.

## Notifications

The notification screen is navigable with Up and Down. A **CLEAR NOTIFICATIONS** button appears beneath the list. Selecting it clears `/ink/notifications.txt` and resets the displayed count.

## Timer

Tools > Timer offers countdowns of 1, 5, 10 and 25 minutes, a countdown you set yourself (minutes and seconds, hold Up or Down to change faster), a stopwatch, and Pomodoro (25 minutes focus, 5 minutes break, repeating, with the round number shown).

While a timer runs its screen shows big digits, a progress bar and the controls:

- Press: pause or resume
- Right: restart (Pomodoro starts again at focus round 1)
- Up: add one minute (countdown)
- Down: stop the timer
- Left: back to the Timer list; the timer keeps running

On every other screen a running timer shows next to the date, in whole minutes (`TIMER 12m`, `FOCUS 20m`, `BREAK 3m`, `SW 7m`, `||` when paused), so other screens redraw at most once a minute for it.

When a countdown ends, or a Pomodoro phase changes, the handheld jumps to the timer screen and flashes the whole panel black and white three times (there is no buzzer). A finished countdown shows **TIME'S UP** until you press (dismiss) or push Right (run it again).

**Refresh and power.** The timer screen redraws once a second, as a partial refresh of only the digit band (and the progress bar), and does a full refresh every 120 updates to clear ghosting. After ten seconds without input the ESP32 light-sleeps between those once-a-second updates; a joystick press wakes it at once, and a stick direction is read at the next wake, within a second.

**Sleep.** Timer time comes from the RTC-backed clock and the timer state is kept in RTC memory, so a timer keeps going through deep sleep. A running countdown or Pomodoro phase wakes the handheld when it ends, and the lock screen notes that a timer is running. Setting the clock from the phone does not move a running timer.

## Photos

The Photos wheel uses Up for Camera, Right for Gallery, Down for Phone Sync, and Left for Exit. There is no video mode.

The camera preview targets roughly one e paper update per second. Capturing a photo stores the original full color JPEG and a black and white e paper version of it.

Color JPEGs are stored in `/ink/photos`. You can also copy your own JPEGs there from a computer: any size, landscape or portrait. Large photos are shrunk by the JPEG decoder (1/2, 1/4 or 1/8) to at most 1600 pixels on the long side, and the EXIF orientation tag is applied, so phone photos taken sideways show upright.

**Aspect ratio**: every image is scaled by one factor in both directions, so circles stay round and nothing is squashed. Each photo has three black and white versions in `/ink/thumbs` (made when it is taken, or the first time it is shown):

| Version | Size | Used for |
|---|---|---|
| `<name>.fit.bin` | the whole photo inside 416 x 240 (a 4:3 photo is 320 x 240, a portrait 3:4 photo 180 x 240) | Photo viewer (default), with white bars beside or above it |
| `<name>.fill.bin` | 416 x 240, centre-cropped | Photo viewer in fill mode, lock screen |
| `<name>.thumb.bin` | 88 x 66, centre-cropped | Gallery grid |

Each file is `INK3`, the width and height (16-bit little-endian), then one-bit rows of `(width + 7) / 8` bytes. Older single-size files are replaced automatically.

**Camera**: the sensor's 4:3 frame is shown whole (320 x 240 with white bars), so the preview shows exactly what is saved. The camera sits rotated in the enclosure and the sensor's mirror and flip are set, so frames arrive upright.

**Gallery**: a grid of thumbnails, eight per page; Up / Down move, Press opens the photo, Left goes back.

**Viewer**: shows the whole photo. Press switches between whole and fill (full screen, cropped round the centre); Up / Down change photo; Right sets or clears the photo as the lock screen; Left goes back. The name, position, mode and controls sit in small black tags.

### Photo conversion for e paper

Camera JPEGs look flat and grey when simply thresholded, so every photo goes through:

1. scale by one factor in both directions (area averaging) to the version's size, cropping round the centre only for fill and thumbnail versions,
2. auto levels: the darkest and brightest 0.5% are clipped and the rest stretched to full black and white (the gain is capped so a blank wall does not become noise),
3. a gentle S-curve for contrast,
4. an unsharp mask (3 x 3) so edges and text stay crisp after dithering,
5. Atkinson dithering, which keeps highlights and shadows clean and reads punchier on e paper than ordered (Bayer) or Floyd-Steinberg dithering.

### Lock screen photo

Open a photo and push Right to set it as the lock screen (Right again removes it). When deep sleep begins the photo is drawn filling the screen (centre-cropped) before the display powers down, and e paper keeps showing it while sleeping.

The original JPEG remains full color for phone offload.

## Document scanner

Tools > Document scanner turns the camera into a document scanner that saves real PDFs.

1. **Line up the page.** The live view (one frame every 1.5 seconds) shows the camera image on the left with the page it found outlined and its corners marked, and the page count, status and controls on the right. A dark, plain surface under the page works best.
2. **Press to capture.** The camera takes the frame at **1600 x 1200 (UXGA, the sensor's largest size)**, finds the page, straightens it and cleans it to crisp black and white, then shows the result.
3. **Review:** Press keeps the page and goes back for the next one, Right keeps it and saves the PDF, Left throws it away to retake.
4. **Finish:** Right in the live view saves the PDF with every kept page. Left (or holding the joystick to sleep) also saves any kept pages first, so pages are never lost.

Files go to `/ink/scans/` on the card: `scan-YYYYMMDD-HHMM.pdf` (one PDF for all pages of a scan) and a `scan-YYYYMMDD-HHMM-pN.bmp` per page. The date comes from the clock set by Phone Sync (`scan-nodate...` if it was never set; `-2`, `-3` are added rather than overwrite). The Sync page lists the scans with download links. Up to 10 pages per PDF.

How it works:

- **Page detection** runs on a quarter-size grey copy (400 x 300): 3 x 3 blur, an Otsu threshold, the largest bright connected region, and its corners as the extreme points along the two diagonals. It accepts a convex quadrilateral covering at least 12% of the frame; otherwise the whole frame is used and the screen says so. It handles a page turned up to about 30 degrees.
- **Page shape**: when the detected sides are within 7% of A4 or US Letter (portrait or landscape) the PDF page gets that exact size; otherwise the detected ratio is kept at A4 width.
- **Resolution**: the page's longer side gets about 1.25 times the pixels it covers in the photo, between 800 and 1700 pixels (a page filling the frame comes out near 1000 x 1400, about 120 dpi on A4). More would only add pixels the sensor never saw.
- **Perspective correction**: a homography maps the upright output page onto the four corners and every output pixel is sampled with bilinear interpolation from the full-size grey image.
- **Clean-up**: an adaptive threshold against a paper-brightness map (the brighter half of each 32 x 32 block, max-then-mean smoothed): a pixel is ink when it is darker than 75% of the paper around it. This copes with shadows and uneven light. A thin border margin and isolated specks are cleared.
- **PDF**: PDF 1.4, one page per scan page, each a 1-bit DeviceGray image compressed with **CCITT Group 4** (the fax / scanner standard; a typical text page is 15 to 60 KB), with the page size in points and a document info dictionary.
- **Memory**: everything large lives in PSRAM. Decoding the full frame takes 3.84 MB at the peak (RGB565, converted in place to 1.92 MB of grey); the 1-bit page is about 170 KB; kept pages are held G4 compressed.

## Bluetooth remote

Tools > Bluetooth remote turns the handheld into a Bluetooth LE keyboard and media remote for a phone or computer. (The ESP32-S3 has Bluetooth LE only, no Classic Bluetooth; every current phone and computer accepts BLE keyboards.) It uses the NimBLE-based BLE library that ships with the ESP32 board package, so no extra library is needed.

**Pairing**: open Remote, then on the phone or computer open Bluetooth settings and pick **Ink Handheld** ("Just Works" pairing, no PIN). The pairing is remembered (up to 3 hosts) and a paired host reconnects by itself whenever the Remote screen is open. The Remote screen shows whether it is waiting or connected, the host's name (read from the host after it connects; iPhones report a generic name such as "iPhone") and address, and the last host it connected to. **Forget paired hosts** clears all pairings.

**Slide clicker**: Right or Down = next slide (Right Arrow / Page Down), Left or Up = previous slide (Left Arrow / Page Up). The first press sends F5 (start the slide show), later presses send B (black screen on or off in PowerPoint and Google Slides). The slide number is shown big; it is counted on the handheld, so it can drift if you also use the computer's keyboard.

**Music**: Press = play / pause, Right / Left = next / previous track, Up / Down = volume (HID consumer control usages 0xCD, 0xB5, 0xB6, 0xE9, 0xEA).

Every direction and the press go to the host on those two screens, so to leave them **hold the press about a second and let go** (a medium press; holding 1.5 s still puts the handheld to sleep). Left on the Remote menu goes back to Tools.

**Battery**: Bluetooth is on only while a Remote screen is open; leaving it (or sleeping, or a timer alert) shuts the BLE stack down. The screens change only when something happens (a slide change redraws just the number, a partial refresh of about 56 rows).

## Settings

Settings shows the storage in use with its free and total space (and the card's SPI clock), and offers Sleep now, Full refresh, Remount SD card (Check for SD card when none is mounted) and About.

## Phone Sync

Sync Mode creates a WiFi network named `INK-xxxxxx` with password `inkdevice`. Connect the phone and open `http://192.168.4.1`.

The phone page can edit Today's list, upload `.txt` books, send notifications, browse or save original color photos, download document scans, and update the handheld date from the phone clock.

## Storage: microSD card

The microSD card in the Sense expansion board is the handheld's storage. Everything you own lives in one folder, `/ink`, so the card can be read, backed up or filled from a computer:

| Path on the card | Contents |
|---|---|
| `/ink/today.txt` | Today list, one item per line, `[ ]` or `[x]` in front |
| `/ink/notifications.txt` | Notifications, newest first |
| `/ink/settings.json` | Device settings: timezone offset, the screen saver photo and the last Remote host |
| `/ink/books/` | Books, plain `.txt` files (Bible text too); copy books here from a computer |
| `/ink/bookmarks/` | Bookmark offsets per book, named by a hash of the book's file name |
| `/ink/photos/` | Full color JPEG originals, `IMG_00001.jpg` and up |
| `/ink/thumbs/` | Black and white e-paper versions of each photo: `.fit.bin`, `.fill.bin`, `.thumb.bin` (see Photos) |
| `/ink/workout/routine.csv` | Exercise values, routine order and final set values |
| `/ink/workout/history.csv` | Recent workout history |
| `/ink/scans/` | Document scans: `scan-YYYYMMDD-HHMM.pdf` and a `.bmp` per page |
| `/ink/old/` | Only if needed: files the migration found twice (the card's copy is kept in place) |

Use a FAT32 (or exFAT) card. The firmware mounts it at boot, and after every wake, since deep sleep restarts the ESP32.

**Without a card** the handheld still works: it keeps the same `/ink` layout in the internal LittleFS flash (about 1.5 MB), the status bar shows **NO SD**, and Settings shows how much flash is left. Photos are refused when the flash is nearly full, so the Today list and settings can always be saved. **SD ERROR** in the status bar means the last write failed (card full, removed or faulty).

**Inserting a card later**: Settings > Check for SD card mounts it without a restart (or just restart). Settings shows free and total card space and lets you remount the card after swapping it.

**Migration**: at every boot with a card, files still in the internal flash (written while no card was present, or by v0.6 and earlier) are moved into `/ink` on the card, and v0.6 files at the card's root (`/books`, `/photos`, `/goals.txt`, ...) are moved into `/ink`. `timezone.txt` and `screensaver.txt` are folded into `settings.json`. Nothing is overwritten: when a file already exists on the card, the card's copy stays and the incoming one is put under `/ink/old/`. The old Server dashboard file `/server.txt`, which held a Wi-Fi password, is deleted.

**Shared SPI bus**: the card and the display share SCK, MOSI and MISO (D8, D9, D10) with separate chip selects (GPIO21 for the card, D3 for the display). Both selects are driven high before anything else, the card is mounted before the display is initialised, every transfer uses its own SPI transaction, and both selects are held high through deep sleep. The card runs at **20 MHz** when it passes a write and read-back test at that speed, otherwise at 10 or 4 MHz (Serial prints the speed chosen at boot). The old firmware used 8 MHz.
