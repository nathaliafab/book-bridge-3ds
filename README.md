<p align="center">
  <img src="meta/logo.png" alt="Book Bridge 3DS Logo" width="128" />
</p>

# Book Bridge 3DS

> this is kind of niche, but: if you have a **jailbroken Kindle** *and* a **hacked Nintendo 3DS**,
> and you'd like a book that lives on one to show up on the other, without a computer in the
> middle, this is for you.
> _**Note:** Built with the help of Claude (Anthropic) for C/3DS boilerplate, debugging, and iteration._

Book Bridge is a 3DS homebrew app that transfers DRM-free books between a Kindle and a 3DS over your local Wi-Fi. You can browse your Kindle library from the 3DS, download, send, move, or delete books, and carry over your EPUB reading position along the way.

Books land where [3DSlibris](https://github.com/RigleGit/3dslibris) reads them (`sdmc:/3ds/3dslibris/book/` or its `books/` subfolder), talking directly to the HTTP API of the [ZenFM](https://github.com/xZenLabs/zen-fm) KOReader plugin.

## Requirements & Limitations

* **3DS with CFW** (to run `.3dsx` or install `.cia`).
* **Jailbroken Kindle** running [KOReader](https://github.com/koreader/koreader) with the [ZenFM](https://github.com/xZenLabs/zen-fm) plugin.
* **Same local Wi-Fi:** 3DS supports **2.4 GHz (WPA2 max)** only, and your router must not have client/AP isolation enabled.
* **DRM-free files only:** Works with EPUB, PDF, etc. Does **not** work with stock Kindles, Amazon store DRM books, or over the internet/cloud.
* **Reading position only:** Carries over EPUB reading progress percentage, not notes or highlights.

## Usage

1. **On Kindle:** Open KOReader → File browser → **ZenFM**, enable **HTTP mode**, and generate an API token (or use pairing).
2. **On 3DS:** Tap **Scan QR** (or enter the Kindle IP and token manually) and hit **Connect**.
3. **Transfer:** Switch between the **Kindle** and **3DS** tabs to copy, move, or delete books. Folder paths and password pairing can be configured under **Help**.

**Controls (Touch also works everywhere)**
* **D-Pad:** Navigate | **A:** Copy / Confirm | **X:** Move | **Y:** Delete
* **L / R:** Switch tabs (**L** also opens QR scanner on the connect screen)
* **B:** Parent folder / Hold to cancel queue | **SELECT:** Back / Help | **START:** Quit

### EPUB Reading Progress

When copying or moving an EPUB, you can choose **With progress** or **Book only**. Progress is converted by percentage between KOReader (`metadata.epub.lua`) and 3DSlibris (`3dslibris.xml`), so page numbers may be off by a few pages.

* **3DS → Kindle:** Requires the book to have been opened once in 3DSlibris. Keeps your existing Kindle highlights and settings.
* **Kindle → 3DS:** If the book is new to the 3DS, open it once in 3DSlibris so it learns the total page count, then reopen Book Bridge to apply the saved position.
* **Syncing existing books:** If an EPUB is already on both devices, the middle button becomes **Progress**, letting you pick which position wins. *(3DSlibris is closed automatically while Book Bridge runs to avoid overwriting changes.)*

## Safety & Troubleshooting

* **Trusted networks only:** Traffic uses plain HTTP (restricted to private IPs), and your ZenFM token is stored unencrypted on the SD card (`sdmc:/3ds/bookbridge/config.json`). Revoke the token in ZenFM if you lose your SD card.
* **Permanent deletions:** Transfers are verified via size and SHA-256 before moves complete, and deleting from the Kindle also wipes its `.sdr` progress folder. Back up your library first.
* **Connection issues?** Make sure the Kindle is awake, both devices are on the same 2.4 GHz network, ZenFM is running in **HTTP** (not HTTPS) mode, and your token hasn't expired.

## Install & Build

Download `bookbridge.3dsx` (recommended) or `bookbridge.cia` *(untested)* from [Releases](https://github.com/nathaliafab/book-bridge-3ds/releases) and copy the `.3dsx` to `sdmc:/3ds/`.

**Build with Docker**
```sh
docker compose build                         # once
docker compose run --rm builder make         # bookbridge.3dsx
docker compose run --rm builder make cia     # bookbridge.cia
docker compose run --rm builder make -C tests test

```

## Credits & Legal

Vendors [cJSON](https://github.com/DaveGamble/cJSON) (MIT) and [quirc](https://github.com/dlbeer/quirc) v1.2 (ISC) in `third_party/`.

*Does not remove DRM. "Kindle" is a trademark of Amazon.com, Inc.; this project is not affiliated with Amazon, Nintendo, ZenFM, KOReader, or 3DSlibris. Use at your own risk.*
