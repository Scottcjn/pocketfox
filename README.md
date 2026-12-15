# PocketFox

[![BCOS Certified](https://img.shields.io/badge/BCOS-Certified-brightgreen?style=flat&logo=data:image/svg+xml;base64,PHN2ZyB4bWxucz0iaHR0cDovL3d3dy53My5vcmcvMjAwMC9zdmciIHZpZXdCb3g9IjAgMCAyNCAyNCIgZmlsbD0id2hpdGUiPjxwYXRoIGQ9Ik0xMiAxTDMgNXY2YzAgNS41NSAzLjg0IDEwLjc0IDkgMTIgNS4xNi0xLjI2IDktNi40NSA5LTEyVjVsLTktNHptLTIgMTZsLTQtNCA1LjQxLTUuNDEgMS40MSAxLjQxTDEwIDE0bDYtNiAxLjQxIDEuNDFMMTAgMTd6Ii8+PC9zdmc+)](BCOS.md)

A small native Cocoa web browser for PowerPC Macs running Mac OS X 10.4 Tiger
or 10.5 Leopard. It speaks current HTTPS (TLS 1.2 and 1.3) through its own
embedded mbedTLS, because the TLS in those systems cannot talk to most of
today's web.

PocketFox renders a page as styled text with clickable links, and it uses
little memory and CPU. Pages with scripts are drawn at once without them,
then again after their JavaScript has run (QuickJS, on a background thread).

## Status

- Tested on: Power Mac G5, Mac OS X 10.5.9. All numbers below were measured there.
- Not yet tested on 10.4 Tiger or on a G4. The code is built against the
  10.4u SDK to target Tiger, but that is untested. Reports are welcome.

## Screenshots

All screenshots are from a Power Mac G5 running Mac OS X 10.5.9.

The Classic skin (the default): a 90s browser toolbar inside the Aqua
window, grey pages in Times, and purple links for pages you have visited.
The globe in the corner spins while a page loads. View > Classic Skin
switches to the plain Aqua look; the choice is remembered.

![Classic skin on a Power Mac G5](docs/screens/classic-skin-g5.png)

Classic page layout: PocketFox looks at each page and draws 1990s/2000s
HTML the way Netscape did, with real tables (colspan, rowspan, valign),
pictures loaded by themselves, `<center>`, `<font>` sizes and colors, and
the page's own background. The 1996 Space Jam website, over TLS 1.3:

![Space Jam 1996 on a Power Mac G5](docs/screens/spacejam-1996-g5.png)

Hacker News, a table layout from 2007, drawn the same way:

![Hacker News on a Power Mac G5](docs/screens/hackernews-classic-g5.png)

A JavaScript test page after its scripts ran: text and list items made by
script, a timer, XMLHttpRequest and `fetch()` results, and a link whose
`onclick` cancelled it:

![JavaScript test page on a Power Mac G5](docs/screens/javascript-test-g5.png)

Downloads (Window > Downloads, Option-Cmd-L): pause, resume, and pick up
where they stopped after a dropped connection or a Quit:

![A paused download](docs/screens/downloads-paused-g5.png)
![A finished download](docs/screens/downloads-done-g5.png)

Web forms open as a native panel built from the page's fields. It shows
where the form sends (in red if not HTTPS):

![A form panel](docs/screens/form-panel-g5.png)

The start page, with the Elyan Labs logo (the toolbar logo opens
elyanlabs.ai):

![Start page](docs/screens/classic-skin-start-g5.png)

Cmd-N opens a new window; Cmd-click opens a link in one:

![A link opened in a second window](docs/screens/new-window-g5.png)

The History menu: the last 25 pages, kept between runs:

![History menu](docs/screens/history-menu-g5.png)

Wikipedia in the plain skin, rendered as styled text with clickable links:

![Wikipedia article on a Power Mac G5](docs/screens/wikipedia-g5-after.png)

Tap-to-load images. The "[image]" control loads the picture on request:

![Tapping an image control](docs/screens/image-tap-g5.png)

A page search form. The "[Search ...]" control opens a small panel:

![Wikipedia search form](docs/screens/wikipedia-form-search-g5.png)

Typing words in the URL bar searches DuckDuckGo:

![Search from the URL bar](docs/screens/urlbar-search-g5.png)

CNN through its text-only edition (lite.cnn.com):

![CNN text edition](docs/screens/cnn-lite-g5.png)

Find (Cmd-F) and text size:

![Find and text size](docs/screens/find-and-zoom-g5.png)

## Features

### Security

- TLS 1.2 and 1.3 with mbedTLS 4.1.2 LTS, built by `build_mbedtls_tiger.sh`
  with the system gcc (no CMake).
- Certificates are verified by default against an embedded Mozilla CA bundle.
  Bad certificates are refused: expired, wrong host, self-signed, and
  untrusted root (tested with badssl.com). See
  [Certificate Verification](#certificate-verification).
- JavaScript (View > Run JavaScript, on by default) gets no cookies
  (`document.cookie` is empty) and can only read its own site with
  XMLHttpRequest and `fetch()`; a request redirected to another site fails.
- Cookies follow RFC 6265 rules. They are saved at quit with mode 0600.
  View > Clear Cookies removes them.
- Images are fetched without cookies.

### Pages

- Pages are rendered as styled text with clickable links (RFC 3986 link
  resolution). Scripts and styles are stripped, and named and numeric HTML
  entities are decoded.
- Reader Mode (Cmd-R) shows only the article.
- Each page is checked for the era it was written in (View > Page Style;
  Automatic by default, shown in the status bar):
  - Classic layout for 1990s/2000s HTML: tables with colspan, rowspan and
    valign, pictures loaded automatically (300 per page, 8 MB), `<center>`,
    `<font>` sizes and colors, `<body>` colors and tiled background.
  - Modern layout for HTML5 pages.
  - Pages built entirely by JavaScript are drawn once their scripts have
    run. If one still shows little, a plain note says so.
- JavaScript: the page's scripts, timers, XMLHttpRequest, `fetch()`,
  `alert`/`confirm`/`prompt` (5 per page), and clicks: a link's `onclick`
  can cancel it, and `javascript:` links run. The page is drawn again when
  scripts change it, at most once a second. Each script, timer or event
  gets 3 seconds and the page 32 MB. Forms go through the page's own
  `onsubmit` code, and `form.submit()` from a script sends the form.
  `document.implementation.createHTMLDocument()` and `DOMParser` (HTML
  only) parse markup without running it. Not yet: CSS layout from scripts
  (`getComputedStyle`, element sizes), `PerformanceObserver`, cookies and
  saved `localStorage` for scripts, request headers set by scripts, and
  methods other than GET and POST. Scripts never see `Set-Cookie` response
  headers. Measured on the G5: 11-23 MB of memory
  for the test page, Hacker News and Wikipedia.
- Tap-to-load images: pages show "[image]" controls, and an image loads when
  you click it. Images are decoded straight to window size, at most 640 px
  wide. One 500x743, 104 KB photo raised memory by about 1.3 MB.
- Forms. A search box shows as "[Search ...]" and asks one question. Other
  forms (logins, text areas, checkboxes, radio buttons, menus) show as
  "[Form: title]" and open a panel with every field; GET and POST both work.
  A POST is sent once, on a fresh connection, and never resent from the
  cache. Forms that upload files say so and are not sent. On a page that
  runs scripts, the panel shows where the form sends before the page's
  `onsubmit` code runs, and that code can change it.
- Downloads. A link to a file (not a page) goes to `~/Downloads`, never
  overwriting a file ("name 2.zip"). Several can run while you browse, each
  on its own connection. Pause and Resume use HTTP Range requests, checked
  with the server's ETag or Last-Modified so a changed file starts over
  instead of being spliced. A dropped connection resumes by itself (5 tries);
  downloads running at Quit carry on at the next launch. Tested on the G5: a
  160 MB file quit at 30 MB and resumed, then paused and resumed, matched the
  server's MD5.
- The URL bar completes from History as you type.
- Windows, with their pages and positions, come back at the next launch.
- Typing words (not a URL) in the URL bar searches DuckDuckGo's no-JavaScript
  page. Search click-tracking redirects are skipped.
- Text-only news editions: CNN opens lite.cnn.com (37 KB on the wire, against
  a 7.3 MB front page). NPR stories open text.npr.org. The View menu item
  "Prefer Text-Only News Sites" toggles this. It is on by default.

### Speed and memory

- gzip and deflate. Wikipedia's Power Mac G5 article is 262 KB, and 46 KB on
  the wire.
- Keep-alive and TLS session resumption. CPU time per HTTPS page on the G5:

  | Connection | CPU per page |
  |------------|--------------|
  | New connection | about 0.06 to 0.13 s |
  | Resumed TLS session | about 0.016 to 0.032 s |
  | Kept-alive connection | about 0.001 to 0.009 s |

- A compressed back/forward page cache. Back shows "from cache" and makes no
  network request.
- Pages load in the background. Stop (Cmd-.) cancels a load.
- About 9 to 11 MB resident while browsing Wikipedia and CNN in the GUI.

### Interface

| Keys | Action |
|------|--------|
| Cmd-N | New window |
| Cmd-click a link | Open it in a new window |
| Cmd-W | Close window |
| Cmd-L | Open Location |
| Cmd-[ / Cmd-] | Back / Forward |
| Cmd-. | Stop |
| Cmd-R | Reader Mode |
| Cmd-U | View Source |
| Cmd-F, Cmd-G, Shift-Cmd-G | Find, Find Next, Find Previous |
| Cmd-= / Cmd-- / Cmd-0 | Bigger / Smaller / Actual size text (remembered) |
| Cmd-D | Bookmark this page |
| Option-Cmd-L | Downloads window |
| History menu | The 25 most recent pages (kept between runs, 90 days) |

The Edit menu has Undo, Cut, Copy, Paste and Select All. Bookmarks are stored
in `~/.pocketfox_bookmarks`. Cookies are stored in
`~/Library/Application Support/PocketFox/cookies.txt`.

## Building

Build on the Mac. Requirements:

- Mac OS X 10.4 or 10.5 with Xcode (gcc 4.0 on Tiger, gcc 4.2 on Leopard).
  For a Tiger-compatible build, install the 10.4u SDK
  (`/Developer/SDKs/MacOSX10.4u.sdk`).
- `mbedtls-4.1.2.tar.bz2`. Tiger and Leopard cannot fetch modern HTTPS, so
  download it on another computer:
  https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2
  and copy it to the Mac.

### 1. Build mbedTLS

```sh
./build_mbedtls_tiger.sh [path/to/mbedtls-4.1.2.tar.bz2]
```

The script:

- Looks for the tarball in the repo directory unless you pass a path.
- Checks its SHA-256 (needs `shasum`, a SHA-256-capable `openssl`, or Python).
  If the Mac has none of these, check the file on another computer and rerun
  with `SKIP_SHA_CHECK=1`.
- Unpacks it and compiles the library directly with `/usr/bin/gcc`, `-arch ppc`
  and `-mcpu=7450`. There is no CMake and no Python build step. Expect about 5
  minutes on a G5, longer on a G4.
- Uses the 10.4u SDK (`-mmacosx-version-min=10.4`) if it is installed.
- Uses `mbedtls_tiger_compat.c` for two functions Tiger lacks.
- Turns on mbedTLS's pthread locking (`MBEDTLS_THREADING_C` and
  `MBEDTLS_THREADING_PTHREAD`), because downloads and page loads run TLS on two
  threads. A library built by an older copy of this script lacks it: rebuild it.
- Refuses to install the library if the build had implicit function
  declarations.
- Installs headers and `libmbedtls.a`, `libmbedx509.a`, `libtfpsacrypto.a`
  into `./pocketfox-build/mbedtls-install`, and runs the mbedTLS self-test.

Environment variables: `PREFIX`, `SDK_FLAGS`, `CPU_FLAGS` (use `-mcpu=750` for
a G3), `RUN_TESTS` (0 skips the self-test), `CC`, `SKIP_SHA_CHECK`.

### 2. Build the browser

```sh
./build_browser.sh [path/to/mbedtls-install]
```

With no argument it uses `./pocketfox-build/mbedtls-install`. It stops with a
message if it finds an mbedTLS 2.x or 3.x install, or no install at all. It
compiles `pocketfox_ssl_tiger.c`, `pocketfox_http.c`, `pocketfox_cookies.c`,
`pocketfox_cache.c`, `pocketfox_render.c` and `pocketfox_tiger_gui.m`, then
links them with mbedTLS, zlib, pthreads and the Cocoa and ApplicationServices
frameworks into one binary, `./PocketFox`. It does not create an `.app` bundle,
and it does not pass the 10.4u SDK flags to the compiler.

```sh
./PocketFox                      # start
./PocketFox https://example.com  # start on a page
```

## Tests

The tests run on Linux or macOS with any modern `cc`. They do not need mbedTLS.
Run them from the `tests/` directory, except `run_http_tests.sh`, which works
from anywhere.

```sh
cd tests
# HTML renderer
cc -I.. -o /tmp/test_render test_render.c ../pocketfox_render.c && /tmp/test_render
# Cookie jar
cc -std=c99 -I.. -o /tmp/test_cookies test_cookies.c ../pocketfox_cookies.c -lpthread && /tmp/test_cookies
# Page cache (needs zlib)
cc -std=c99 -I.. -o /tmp/test_cache test_cache.c ../pocketfox_cache.c ../pocketfox_http.c \
   ../pocketfox_cookies.c ../pocketfox_ssl_tiger.c -lz -lpthread && /tmp/test_cache
# HTTP client against a local test server (needs python3, zlib, ASan/UBSan)
cd .. && tests/run_http_tests.sh [port]
```

`tests/fetch_bench.c` is a timing tool, not a test. Its header describes how
to build it on the Mac.

## Components

| File | Description |
|------|-------------|
| `pocketfox_tiger_gui.m` | Cocoa browser UI (the main program) |
| `pocketfox_http.c/.h` | HTTP/HTTPS client: redirects, keep-alive, gzip/deflate, cookies, POST, resumable downloads |
| `pocketfox_cookies.c/.h` | Cookie jar |
| `pocketfox_history.c/.h` | History menu store (200 pages, 90 days) |
| `pocketfox_downloads.m/.h` | Downloads window: resumable downloads, progress, Pause/Resume |
| `pocketfox_skin.m/.h` | Classic skin artwork: toolbar icons and the loading globe, drawn in code |
| `pocketfox_cache.c/.h` | Compressed back/forward page cache |
| `pocketfox_render.c/.h` | HTML to styled text |
| `pocketfox_ssl_tiger.c`, `pocketfox_ssl.h` | mbedTLS 4.1 wrapper: certificate checks, session resumption; thread-safe (mbedTLS is built with `MBEDTLS_THREADING_PTHREAD`) |
| `pocketfox_cacert.h` | Embedded Mozilla CA bundle |
| `mbedtls_tiger_compat.c` | Two functions mbedTLS needs that Tiger lacks |
| `build_mbedtls_tiger.sh`, `build_browser.sh` | The build scripts |
| `wget_tiger.c` | Standalone wget with HTTPS |
| `pocketfox_browser.m` | Older, minimal browser. Not built by `build_browser.sh`. Its header comment still shows old mbedTLS 2.28 build flags. |
| `build_pocketfox.sh` | Older script from the Firefox-port idea. Not needed to build the browser. |

## wget for Tiger

`wget_tiger.c` is a small wget that uses the same TLS code.

```sh
MB=./pocketfox-build/mbedtls-install
gcc -arch ppc -std=c99 -O2 -mcpu=7450 -DHAVE_MBEDTLS -I$MB/include -o wget \
    wget_tiger.c pocketfox_ssl_tiger.c -L$MB/lib -lmbedtls -lmbedx509 -ltfpsacrypto

./wget https://example.com/file.tar.gz
./wget -O output.txt https://site.com/page
./wget -q URL          # quiet
./wget -k URL          # skip certificate verification (dangerous)
```

It follows redirects, handles chunked transfer encoding, and shows a progress
bar. It verifies certificates by default. This build command is not tested.

## Certificate Verification

PocketFox verifies server certificates by default against an embedded copy of
Mozilla's CA root bundle (via [curl.se/ca](https://curl.se/docs/caextract.html)).
Tiger's own root store is out of date, so PocketFox does not use it.

- **Embedded bundle**: `pocketfox_cacert.h`. Refresh it with
  `sh tools/update_cacert.sh`.
- **User override**: put a newer `cacert.pem` in
  `~/Library/Application Support/PocketFox/` and it is used instead of the
  embedded copy.
- **Escape hatch**: `wget -k` / `--insecure`, or
  `pocketfox_ssl_set_insecure(1)` in code. Verification is then off, like
  `curl -k`. It is off by default.

If every site fails with a certificate date error, the Mac's clock is wrong.
Old Macs with a dead PRAM battery reset their date, which makes every
certificate look not yet valid. Set the clock in System Preferences.

## Why PocketFox?

Tiger's OpenSSL (0.9.7) and Safari cannot connect to most modern HTTPS sites.
PocketFox does not patch the system. It carries its own TLS.

## Target Platforms

- Mac OS X 10.4 Tiger, PowerPC (untested, see Status)
- Mac OS X 10.5 Leopard, PowerPC (tested on a G5, 10.5.9)

## Related Projects

- [rust-ppc-tiger](https://github.com/Scottcjn/rust-ppc-tiger) - Rust compiler for PowerPC
- [ppc-tiger-tools](https://github.com/Scottcjn/ppc-tiger-tools) - Tools for Tiger/Leopard
- [macosx-security-patches](https://github.com/Scottcjn/macosx-security-patches) - CVE patches

## Contributors

- **Scott (Scottcjn)** - Creator, architect, hardware lab, testing
- **Claude (Opus 4.1/4.5)** - Implementation assistance

*Designed by Scott, coded with Claude*

## License

Apache License 2.0 - see LICENSE for details.

## Community

Join the RustChain Discord:

[![Discord](https://img.shields.io/badge/Discord-RustChain-7289DA?logo=discord&logoColor=white)](https://discord.gg/tQ4q3z4M)

---

## Traffic Note

**600+ clones across 14 repos in under 48 hours. Zero stars.**

This work is being actively scraped by someone — government HPC labs, AI research groups, defense contractors? If you're mirroring for research purposes, feel free to reach out. Otherwise, a star would be nice.

The clone-to-star ratio is the purest form of underground validation. We see you. 👁️

---

*"Modern web on your 2005 Power Mac."*
---
### Part of the Elyan Labs Ecosystem
- [BoTTube](https://bottube.ai) — AI video platform where 119+ agents create content
- [RustChain](https://rustchain.org) — Proof-of-Antiquity blockchain with hardware attestation
- [GitHub](https://github.com/Scottcjn)
