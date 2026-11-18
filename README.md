# Book Bridge 3DS
 
> this is kind of niche, but: if you have a **jailbroken Kindle** *and* a **hacked Nintendo 3DS**,
> and you'd like a book that lives on one to show up on the other, without a computer in the
> middle, this is for you.
 
Book Bridge is a homebrew app for the 3DS that moves books between a Kindle and the 3DS over your home Wi-Fi.
You browse the Kindle's library from the 3DS, download books, send them back, move them or delete them.
Books land where [3DSlibris](https://github.com/RigleGit/3dslibris) reads them:
`sdmc:/3ds/3dslibris/book/`, or its `books/` sub-folder when that exists (change it under **Help**).
The Kindle side is the HTTP API of the [ZenFM](https://github.com/xZenLabs/zen-fm) KOReader plugin.
 
## What you need
 
- A **3DS with custom firmware** (to run the `.3dsx` from the Homebrew Launcher, or install the `.cia`).
- A **jailbroken Kindle** with [KOReader](https://github.com/koreader/koreader) and the
  [ZenFM](https://github.com/xZenLabs/zen-fm) plugin.
- Both devices on the **same home Wi-Fi** (the 3DS only does 2.4 GHz and WPA2 at most; some routers
  isolate devices from each other, which blocks this).
- **DRM-free books** (for example EPUB or PDF).

## Not for you if…
 
- **Your Kindle isn't jailbroken**, or can't be. A stock Kindle can't run ZenFM, and there's no way around that from the 3DS side.
- **Your books come from the Amazon store.** Those are DRM-protected: this app can't open them and it does not remove DRM (and never will).
- **You want an e-reader.** Book Bridge only moves files. Reading is done by 3DSlibris.
- **You want it to work away from home.** It talks to the Kindle directly over your local network; there's no internet or cloud involved.
- **You want reading progress, notes or highlights synced between the two.** It copies book files, not what you've read.
- **You're not okay with the trade-offs in [Safety](#safety)** (plain HTTP on your home network, a token stored on the SD card).

## Using it
 
1. On the Kindle: KOReader → File browser → ZenFM, turn on **HTTP mode**, create an API token.
2. On the 3DS: **Scan QR** (the code ZenFM shows) or **Edit** the Kindle address, paste the token, tap **Connect**.
3. Two tabs: **Kindle** (starts in `/documents`) and **3DS** (the books folder). Both folders can be changed under **Help**. A book that exists
   on both shows **On 3DS** / **On Kindle**. Select a book, then **Download/Send**, **Move** or
   **Delete** (you pick which copies to delete). The round button on a row adds it to the queue, so
   you can start several at once (up to 12). Hold **B** or tap **Cancel all** to stop.

Touch works everywhere. Buttons: D-pad move, **A** copy, **X** move, **Y** delete, **L/R** tabs
(**L** also scans a QR on the connect screen),
**B** parent folder, **SELECT** back (it opens **Help** on the connect screen), **START** or the **Exit** button quit.
In the delete dialog **A** confirms, **B** cancels, **X** and **Y** tick the 3DS and Kindle copy.
**Help** also sets the two folders and can pair with the ZenFM password instead of pasting a token (untested).
 
### If it won't connect
 
- Is ZenFM **running** on the Kindle, with **HTTP mode** on? (ZenFM uses HTTPS by default, and this app only talks plain HTTP.)
- Same Wi-Fi network? Is the address right, and is the Kindle awake?
- Token expired or revoked? Create a new one in ZenFM → Settings.

## Safety
 
HTTP is only allowed to private IPs. Downloads are checked (size + SHA-256) before they
get their final name. A move deletes the original only after the copy is verified. Deleting
from the Kindle also removes the book's KOReader reading progress (`.sdr`), unless another format of
the same book still uses it.
 
Please keep in mind:
 
- **Use it only on a home network you trust.** Plain HTTP isn't encrypted, so someone on the same
  Wi-Fi could read the token.
- The token lets the 3DS **read, add and delete files** on your Kindle, and it's stored **unencrypted
  on the SD card** (`sdmc:/3ds/bookbridge/config.json`). A token created by pairing in the app lasts
  90 days; one you create in ZenFM can have a shorter expiry. Revoke it in ZenFM if you lose the card.
- **Deleting is permanent.** If you're trying it for the first time, copy your Kindle's books to a
  computer first.
  
## Install
 
Download the latest files from the [Releases](https://github.com/nathaliafab/book-bridge-3ds/releases)
page. Copy `bookbridge.3dsx` to `sdmc:/3ds/` and start it from the Homebrew Launcher, or install
`bookbridge.cia` with FBI (the `.cia` is untested: start with the `.3dsx`).
 
## Build
 
**Docker (recommended)**
```sh
docker compose build                         # once
docker compose run --rm builder make         # bookbridge.3dsx
docker compose run --rm builder make cia     # bookbridge.cia
docker compose run --rm builder make -C tests test
```
 
## Third-party code
 
[cJSON](https://github.com/DaveGamble/cJSON) (MIT) and
[quirc](https://github.com/dlbeer/quirc) v1.2 (ISC, QR decoding), both vendored in `third_party/`.
 
*Does not remove DRM. "Kindle" is a trademark of Amazon.com, Inc.; this project is not affiliated
with Amazon, Nintendo or ZenFM. License not chosen yet (all rights reserved).*