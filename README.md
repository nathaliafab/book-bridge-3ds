# Book Bridge 3DS

Homebrew app for the Nintendo 3DS that moves books between a **jailbroken Kindle** and the 3DS
over your home Wi-Fi. Books land where [3DSlibris](https://github.com/RigleGit/3dslibris) reads them: `sdmc:/3ds/3dslibris/book/`,
or its `books/` sub-folder when that exists (change it under **Help**).
The Kindle side is the HTTP API of the [ZenFM](https://github.com/xZenLabs/zen-fm) KOReader plugin.

## Using it

1. On the Kindle: KOReader → File browser → ZenFM, turn on **HTTP mode**, create an API token.
2. On the 3DS: **Scan QR** (the code ZenFM shows) or **Edit** the Kindle address, paste the token
   (**Change**; the QR carries only the address), tap **Connect**.
3. Two tabs: **Kindle** (current Kindle folder) and **3DS** (the books folder). A book that exists
   on both shows **On 3DS** / **On Kindle**. Select a book, then **Download/Send**, **Move** or
   **Delete** (you pick which copies to delete). The round button on a row adds it to the queue, so
   you can start several at once. Hold **B** or tap **Cancel all** to stop.

Touch works everywhere. Buttons: D-pad move, **A** copy, **X** move, **Y** delete, **L/R** tabs
(**L** also scans a QR on the connect screen),
**B** parent folder, **SELECT** back, **START** or the **Exit** button quit. **Help** on the connect
screen sets the two folders and can pair with the ZenFM password instead of pasting a token.

Safety: HTTP is only allowed to private IPs. Downloads are checked (size + SHA-256) before they
get their final name. A move deletes the original only after the copy is verified. Deleting
from the Kindle also removes the book's KOReader reading progress (`.sdr`), unless another format of
the same book still uses it.

## Build

**Docker (recommended)**
```sh
docker compose build                         # once
docker compose run --rm builder make         # bookbridge.3dsx
docker compose run --rm builder make cia     # bookbridge.cia
docker compose run --rm builder make -C tests test
```

**Install:** copy `bookbridge.3dsx` to `sdmc:/3ds/` and start it from the Homebrew Launcher, or
install `bookbridge.cia` with FBI.

Third-party code: [cJSON](https://github.com/DaveGamble/cJSON) (MIT) and
[quirc](https://github.com/dlbeer/quirc) v1.2 (ISC, QR decoding), both vendored in `third_party/`.

*Does not remove DRM. "Kindle" is a trademark of Amazon.com, Inc.; this project is not affiliated
with Amazon, Nintendo or ZenFM. License not chosen yet (all rights reserved).*
