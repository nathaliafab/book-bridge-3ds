<p align="center">
  <img src="meta/logo.png" alt="Book Bridge 3DS Logo" width="128" />
</p>

# Book Bridge 3DS

> this is kind of niche, but: if you have a **device running KOReader** (like a jailbroken Kindle) *and* a **hacked Nintendo 3DS**,
> and you'd like a book that lives on one to show up on the other, without a computer in the
> middle, this is for you.

3DS homebrew app that transfers DRM-free books between a device running **[KOReader](https://github.com/koreader/koreader)** and a **hacked Nintendo 3DS** over local Wi-Fi, with no computer in the middle. Browse your KOReader library from the 3DS, download, send, move or delete books, and carry over your reading position.

Books land where [3DSlibris](https://github.com/RigleGit/3dslibris) reads them (`sdmc:/3ds/3dslibris/book/`), talking to the HTTPS API of the [ZenFM](https://github.com/xZenLabs/zen-fm) KOReader plugin.

<details>
<summary><b>Screenshots</b></summary>
<br>

<table>
  <tr>
    <td align="center"><img src="images/01-connect.jpg" width="250" alt="Ready to connect"><br><sub>Ready to connect</sub></td>
    <td align="center"><img src="images/02-connecting.jpg" width="250" alt="Connecting to KOReader"><br><sub>Connecting to KOReader</sub></td>
    <td align="center"><img src="images/03-koreader-folders.jpg" width="250" alt="Browsing KOReader folders"><br><sub>Browsing KOReader folders</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/04-koreader-book.jpg" width="250" alt="A KOReader book and where it will be saved"><br><sub>A KOReader book and where it will be saved</sub></td>
    <td align="center"><img src="images/05-on-both-devices.jpg" width="250" alt="Cover, title and author from the EPUB"><br><sub>Cover, title and author from the EPUB</sub></td>
    <td align="center"><img src="images/06-3ds-library.jpg" width="250" alt="3DS library with filters"><br><sub>3DS library with filters</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/07-carry-progress.jpg" width="250" alt="Carry the reading progress or not"><br><sub>Carry the reading progress or not</sub></td>
    <td align="center"><img src="images/08-downloading.jpg" width="250" alt="Downloading"><br><sub>Downloading</sub></td>
    <td align="center"><img src="images/09-download-done.jpg" width="250" alt="Saved to the 3DS"><br><sub>Saved to the 3DS</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/10-sending.jpg" width="250" alt="Sending to KOReader"><br><sub>Sending to KOReader</sub></td>
    <td align="center"><img src="images/11-reading-position.jpg" width="250" alt="Reading your place"><br><sub>Reading your place</sub></td>
    <td align="center"><img src="images/12-choose-progress.jpg" width="250" alt="Which progress to keep"><br><sub>Which progress to keep</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/13-no-progress-yet.jpg" width="250" alt="No reading progress yet"><br><sub>No reading progress yet</sub></td>
    <td align="center"><img src="images/14-send-book-only.jpg" width="250" alt="Progress cannot go along"><br><sub>Progress cannot go along</sub></td>
    <td align="center"><img src="images/15-delete.jpg" width="250" alt="Choose where to delete"><br><sub>Choose where to delete</sub></td>
  </tr>
</table>

</details>

## Requirements

* 3DS with CFW (to run `.3dsx` or install `.cia`).
* Any device running [KOReader](https://github.com/koreader/koreader) with the [ZenFM](https://github.com/xZenLabs/zen-fm) plugin.
* Same 2.4 GHz Wi-Fi network (WPA2 max), without client/AP isolation.
* DRM-free files only. Books with DRM and internet/cloud access are not supported.
* Only the reading position is carried over, not notes or highlights.

## Formats

Every format that both KOReader and 3DSlibris open:

| Kind | Formats | Reading position |
| --- | --- | --- |
| Text | `.epub` `.fb2` `.fb2.zip` `.mobi` `.prc` `.azw` `.docx` `.docm` `.odt` `.rtf` `.txt` `.md` | By percentage |
| Fixed pages | `.pdf` `.xps` `.cbz` `.djvu` `.djv` | Exact page |

## Usage

1. **KOReader:** File browser → **ZenFM**, start the server and generate an API token (or use pairing).
2. **3DS:** tap **Scan QR** (or enter the device IP and token) and **Connect**. On first HTTPS connection, confirm the certificate fingerprint.
3. **Transfer:** use the **KOReader** and **3DS** tabs to copy, move or delete books. Folder paths and password pairing are under **Help**.

**Controls** (touch works everywhere)
* **D-Pad:** navigate | **A:** copy / confirm | **X:** move | **Y:** delete
* **L / R:** switch tabs (**L** also opens the QR scanner on the connect screen)
* **B:** parent folder / hold to cancel queue | **SELECT:** back / help | **START:** quit

### Reading progress

When copying or moving a book, choose **With progress** or **Book only**. Fixed-page books keep the exact page. Text books are matched by percentage, so the position may be off by a few pages.

* **3DS → KOReader:** the book must have been opened once in 3DSlibris.
* **KOReader → 3DS:** works right away, even if the book is new to the 3DS.
* **Book on both devices:** the middle button becomes **Progress**, to pick which position wins. 3DSlibris is closed automatically while Book Bridge runs.

## Security & troubleshooting

* **HTTPS:** ZenFM's certificate is self-signed, so you trust its fingerprint on first connect and any other certificate is refused afterwards. Only private IPs are accepted. Plain `http://` also works, but the token travels unencrypted.
* **Token storage:** `sdmc:/3ds/bookbridge/config.json` is encrypted (AES-256-GCM) with a key tied to your console, so you must re-add the device if you change consoles. Revoke the token in ZenFM if you lose your 3DS.
* **Deletions are permanent:** moves are verified by size and SHA-256 first, and deleting from KOReader also removes its `.sdr` folder. Back up your library.
* **Connection issues:** the first HTTPS connection can take 10-40 seconds. Check that the device is awake, ZenFM is running, both devices share the same network and the token is valid.

## Install & build

Download `bookbridge.3dsx` or `bookbridge.cia` from [Releases](https://github.com/nathaliafab/book-bridge-3ds/releases). Copy the `.3dsx` to `sdmc:/3ds/`, or install the `.cia` with FBI.

```sh
docker compose build                         # once
docker compose run --rm builder make         # bookbridge.3dsx
docker compose run --rm builder make cia     # bookbridge.cia
docker compose run --rm builder make -C tests test
```

## Credits & legal

Built with the help of Claude (Anthropic) for C/3DS boilerplate, debugging, and iteration.

Vendors [cJSON](https://github.com/DaveGamble/cJSON) (MIT) and [quirc](https://github.com/dlbeer/quirc) (ISC) in `third_party/`. Heading font: Fredoka (SIL OFL, `data/Fredoka-OFL.txt`).

*Does not remove DRM. This project is not affiliated with Nintendo, ZenFM, KOReader or 3DSlibris. Use at your own risk.*
