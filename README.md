<p align="center">
  <img src="meta/logo.png" alt="Book Bridge 3DS Logo" width="128" />
</p>

# Book Bridge 3DS

> this is kind of niche, but: if you have a **jailbroken Kindle** *and* a **hacked Nintendo 3DS**,
> and you'd like a book that lives on one to show up on the other, without a computer in the
> middle, this is for you.

3DS homebrew app that transfers DRM-free books between a **jailbroken Kindle** and a **hacked Nintendo 3DS** over local Wi-Fi, with no computer in the middle. Browse your Kindle library from the 3DS, download, send, move or delete books, and carry over your EPUB reading position.

Books land where [3DSlibris](https://github.com/RigleGit/3dslibris) reads them (`sdmc:/3ds/3dslibris/book/`), talking to the HTTPS API of the [ZenFM](https://github.com/xZenLabs/zen-fm) KOReader plugin.

<details>
<summary><b>Screenshots</b></summary>
<br>

<table>
  <tr>
    <td align="center"><img src="images/01-connecting.jpg" width="250" alt="Connecting to the Kindle"><br><sub>Connecting to the Kindle</sub></td>
    <td align="center"><img src="images/02-kindle-folders.jpg" width="250" alt="Browsing Kindle folders"><br><sub>Browsing Kindle folders</sub></td>
    <td align="center"><img src="images/03-kindle-book-details.jpg" width="250" alt="A Kindle book and where it will be saved"><br><sub>A Kindle book and where it will be saved</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/04-book-cover-on-both-devices.jpg" width="250" alt="Cover, title and author from the EPUB"><br><sub>Cover, title and author from the EPUB</sub></td>
    <td align="center"><img src="images/05-3ds-library.jpg" width="250" alt="3DS library with filters"><br><sub>3DS library with filters</sub></td>
    <td align="center"><img src="images/06-carry-progress-dialog.jpg" width="250" alt="Carry the reading progress or not"><br><sub>Carry the reading progress or not</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="images/07-transfer-queue.jpg" width="250" alt="Transfer queue"><br><sub>Transfer queue</sub></td>
    <td align="center"><img src="images/08-choose-progress.jpg" width="250" alt="Which progress to keep"><br><sub>Which progress to keep</sub></td>
    <td align="center"><img src="images/09-progress-not-paginated.jpg" width="250" alt="Progress warning (book not paginated yet)"><br><sub>Progress warning (book not paginated yet)</sub></td>
  </tr>
</table>

</details>

## Requirements

* 3DS with CFW (to run `.3dsx` or install `.cia`).
* Jailbroken Kindle running [KOReader](https://github.com/koreader/koreader) with the ZenFM plugin.
* Same 2.4 GHz Wi-Fi network (WPA2 max), without client/AP isolation.
* DRM-free files only. Stock Kindles, Amazon DRM books and internet/cloud are not supported.
* Only the EPUB reading position is carried over, not notes or highlights.

## Usage

1. **Kindle:** KOReader → File browser → **ZenFM**, start the server and generate an API token (or use pairing).
2. **3DS:** tap **Scan QR** (or enter the Kindle IP and token) and **Connect**. On first HTTPS connection, confirm the certificate fingerprint.
3. **Transfer:** use the **Kindle** and **3DS** tabs to copy, move or delete books. Folder paths and password pairing are under **Help**.

**Controls** (touch works everywhere)
* **D-Pad:** navigate | **A:** copy / confirm | **X:** move | **Y:** delete
* **L / R:** switch tabs (**L** also opens the QR scanner on the connect screen)
* **B:** parent folder / hold to cancel queue | **SELECT:** back / help | **START:** quit

### EPUB reading progress

When copying or moving an EPUB, choose **With progress** or **Book only**. Progress is converted by percentage between KOReader and 3DSlibris, so it may be off by a few pages.

* **3DS → Kindle:** the book must have been opened once in 3DSlibris.
* **Kindle → 3DS:** if the book is new to the 3DS, open it once in 3DSlibris, then reopen Book Bridge to apply the position.
* **Book on both devices:** the middle button becomes **Progress**, to pick which position wins. 3DSlibris is closed automatically while Book Bridge runs.

## Security & troubleshooting

* **HTTPS:** ZenFM's certificate is self-signed, so you trust its fingerprint on first connect and any other certificate is refused afterwards. Only private IPs are accepted. Plain `http://` also works, but the token travels unencrypted.
* **Token storage:** `sdmc:/3ds/bookbridge/config.json` is encrypted (AES-256-GCM) with a key tied to your console, so you must re-add the Kindle if you change consoles. Revoke the token in ZenFM if you lose your 3DS.
* **Deletions are permanent:** moves are verified by size and SHA-256 first, and deleting from the Kindle also removes its `.sdr` folder. Back up your library.
* **Connection issues:** the first HTTPS connection can take 10-40 seconds. Check that the Kindle is awake, ZenFM is running, both devices share the same network and the token is valid.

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

*Does not remove DRM. "Kindle" is a trademark of Amazon.com, Inc.; this project is not affiliated with Amazon, Nintendo, ZenFM, KOReader or 3DSlibris. Use at your own risk.*
