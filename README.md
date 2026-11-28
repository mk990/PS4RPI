# ps4_remote_pkg_installer-OOSDK

This is a OOSDK port of flat's ps4_remote_pkg_installer, all credit goes to them and their amazing work!

RPI runs an HTTP server on the console. You POST it the URL of a PKG hosted
somewhere on your network, and it hands the transfer to the system's own
background download service (BGFT), which installs the package as if it had
come from the store.

- Default port: **12800**
- Working directory: `/data`
- The TV dashboard shows the IP and port, also announced in a startup notification.

If the console is offline or waiting for DHCP, RPI stays open and checks once
per second until it has an IPv4 address. After startup it reports connection
loss and recovery, checks the actual network state instead of a cached DHCP
address, and reopens port 12800 even when the IP stays the same. It also updates
the address used for new installs. A local
network is enough; internet access is not required. If the console's IP changes
during an install, an existing BGFT task may still reference the old address
and need to be submitted again.

Initial server startup failures retry every five seconds. Once running, a failed
listener retries every second without destroying active request workers. It allows up to 32
active connections, limits request headers to 16 KiB and whole requests to
1 MiB, and closes clients after 30 seconds without socket activity. Clients
have two minutes to submit a request; this does not limit BGFT download time.
Install preparation and certificate settings share one slot: a competing
request receives HTTP 503 and should retry. Progress polling and static files
remain available while installation is being prepared.

## TV dashboard

Keep RPI open on the PS4 to see the latest task registered during this session:
package title and content ID, task ID, transferred and total bytes, percentage,
transfer speed, estimated time remaining, and hexadecimal download errors.
Progress updates every three seconds independently of the manager. Pause,
resume and stop requests made through the API update the display too.

The display says **TRANSFER COMPLETE** when the reported byte count reaches
the total; check the PS4's Notifications for final installation status. Tasks
from a previous RPI session are not restored to the dashboard. The built-in
font supports printable ASCII; other characters display as `?`.

The screen shows a waiting message while networking is unavailable. Reconnecting
should restore the API without restarting RPI. If video initialization fails,
the installer continues running and reports the failing operation and error code
in a notification. Version 1.06 explicitly dismisses the launch image after
submitting the first dashboard frame. Display startup and presentation diagnostics
are saved to `/data/rpi-video.log` (replaced each launch), readable over FTP.

## PS4 package downloads on port 12000

To share installed packages, put one title ID per line in
`/data/rpi-downloads.txt` on the PS4. While RPI is open, visit
`http://PS4-IP:12000/` from your computer to see the available downloads.
For example, `http://PS4-IP:12000/CUSA12345` streams the existing
`/user/app/CUSA12345/app.pkg`. The server supports GET, HEAD, and single byte
ranges for resuming downloads. The same title's readable update PKGs under
`/user/patch/<CUSA>/` and add-on packages under
`/user/addcont/<CUSA>/<add-on>/ac.pkg` appear alongside the base game.
`ps3mgr` reads the catalog at `/api/packages` and can resume an interrupted
transfer if the package still has the same ETag.

## Remote shutdown and restart

Generate a token with `openssl rand -hex 32` and save the 64 hex characters
in `/data/rpi-power-token` on the console. Use port 12000 on PS4 and port
12800 on PS5. Send a POST to `/api/shutdown` or `/api/restart` with the
token in the `Authorization: Bearer` header.

```sh
curl -X POST -H "Authorization: Bearer $RPI_POWER_TOKEN" \
  http://PS4-IP:12000/api/restart
```

Remove the token file to disable power requests. Keep this listener on a
trusted LAN because the token travels over HTTP. The system can disconnect
the console before the HTTP response arrives.

## Building

The root Makefile builds the PS4 package. To build the separate PS5 homebrew
ELF, run `make -C ps5`. See the [PS5 build and install guide](ps5/README.md)
for loader requirements and the supported API routes.

A visual studio project has been included for building on Windows. On Linux, a makefile has been included.

To build this project, the developer will need clang, which is provided in the [toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain). The `OO_PS4_TOOLCHAIN` environment variable will also need to be set to the root directory of the SDK installation.

__Windows__
Open the Visual Studio project and build, or run the batch file from command prompt or powershell with the following command:

```bash
.\build.bat .\x64\Debug "RPI" "%OO_PS4_TOOLCHAIN%\\RPI"
```

__Linux__
Run the makefile.

```bash
make
```

__MacOS__
Run the makefile.

```bash
brew install llvm
sudo OO_PS4_TOOLCHAIN=/opt/OpenOrbis-PS4-Toolchain make
```

If `PkgTool.Core` aborts with "Couldn't find a valid ICU package installed on
the system", it is the toolchain's .NET binary refusing to start on a machine
without ICU. Either install ICU, or build with:

```bash
DOTNET_SYSTEM_GLOBALIZATION_INVARIANT=1 make
```

If the build instead aborts at `pkg_build` with "No usable version of libssl
was found", the same binary is a self-contained .NET Core 3.0 build whose crypto
layer can only load OpenSSL 1.0/1.1 — it does not understand the OpenSSL 3 that
current distributions ship. Install your distribution's OpenSSL 1.1 compatibility
package (`openssl-1.1` on Arch, `libssl1.1` on Debian/Ubuntu) or unpack one next
to the build and point the loader at it:

```bash
LD_LIBRARY_PATH=/path/to/openssl-1.1/lib make
```

### Releases

Pushing a `v*` tag builds and tests both targets in CI. The GitHub release
contains `RPI-<tag>.pkg`, `RPI-PS5-<tag>.elf`, and `SHA256SUMS`.
Download all three files and run `sha256sum -c SHA256SUMS` to verify the binaries.

```bash
git tag v1.02 && git push origin v1.02
```

The tag is the version: a tag build passes `VERSION=<tag without the v>` to
make, so `param.sfo` — and therefore the version the console shows for the
installed app — always matches the release the package came from. `make tag`
goes the other way and tags the current commit as `v$(VERSION)`:

```bash
make tag && git push origin v1.04
```

Every other push uploads separate PS4 and PS5 build artifacts,
downloadable from the run's page for 90 days.

### Other make targets

```bash
make compile_commands   # compile_commands.json for clangd, using the real build flags
make clean
```

### Checking sources without the SDK

`ci/syntax-check.sh` parses every first-party source file with a host clang
against the stub headers in `ci/stubs`, using the same warning set the real
build uses. It needs nothing but clang and catches format-string mismatches,
unused labels, uninitialised locals and signature drift:

```bash
./ci/syntax-check.sh
```

This is a lint, not a build — it knows nothing about the real SDK's struct
layouts, and `module.c` is skipped for that reason. The installer uses a local,
size-checked BGFT ABI and has host regression coverage. GitHub
Actions runs it on every push.

Run the host regression tests with AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
./ci/runtime-check.sh
```

These cover offline/DHCP startup, address changes, listener failures, malformed
HTTP, stalled clients, worker cleanup, invalid package metadata, TV progress
state and rendering bounds. Reconnect tests cover the same IP, a changed IP,
a failed rebind, and an invalid listening socket. Video tests cover initialization
cleanup, splash dismissal before waiting for presentation, and stalled flips. They use
mocked console APIs and host sockets. Before a release, test on a PS4: launch
with networking disabled, reconnect, disconnect during a request, reconnect
with a changed address, and complete an install while polling its progress.

## API

All endpoints accept both `GET` and `POST`, except `/static/` which is `GET`
only. `OPTIONS` is answered for CORS preflight.

- **POST**: the JSON object goes in the request body.
- **GET**: the same JSON object goes in a `data` query parameter, URL-encoded.
  The value is limited to 2048 bytes.

Every response is JSON. Success:

```json
{ "status": "success" }
```

Failure, when the call itself was rejected:

```json
{ "status": "fail", "error": "human readable reason" }
```

Failure, when a system call returned an error code:

```json
{ "status": "fail", "error_code": 0x80990088 }
```

### `/api/install`

Registers a download task. Two flavours, selected by `type`.

`type: "direct"` — you supply the piece URLs yourself. A package split into
multiple files is listed in order.

```json
{
  "type": "direct",
  "packages": ["http://192.168.1.10/game.pkg"]
}
```

`type: "ref_pkg_url"` — you supply the URL of a reference-package JSON, and RPI
fetches it and extracts the piece URLs from it.

```json
{
  "type": "ref_pkg_url",
  "url": "http://192.168.1.10/game.json"
}
```

Both accept an optional `ssl_verify` boolean that overrides the configured TLS
policy for this one install (see [TLS verification](#tls-verification)).

Response:

```json
{ "status": "success", "task_id": 3, "title": "Some Game" }
```

The returned `task_id` is what the task endpoints below operate on. Registering
a task does not start it — call `/api/start_task`.

URLs may contain spaces and non-ASCII characters; RPI percent-encodes them
before handing them to the download service.

### `/api/start_task`, `/api/stop_task`, `/api/pause_task`, `/api/resume_task`, `/api/unregister_task`

```json
{ "task_id": 3 }
```

Response: `{ "status": "success" }`.

### `/api/get_task_progress`

```json
{ "task_id": 3 }
```

Response:

```json
{
  "status": "success",
  "bits": 0x1,
  "error": 0,
  "length": 0x1F400000,
  "transferred": 0x3E80000,
  "length_total": 0x1F400000,
  "transferred_total": 0x3E80000,
  "num_index": 0,
  "num_total": 1,
  "rest_sec": 240,
  "rest_sec_total": 240,
  "preparing_percent": 100,
  "local_copy_percent": 0
}
```

Sizes are hex; percentages and counts are decimal.

### `/api/find_task`

Looks up an existing task for a content id.

```json
{ "content_id": "UP0000-CUSA00000_00-0000000000000000", "sub_type": 0 }
```

Response: `{ "status": "success", "task_id": 3 }`.

### `/api/is_exists`

```json
{ "title_id": "CUSA00000" }
```

Response, when installed (`size` in hex, `0xFFFFFFFFFFFFFFFF` if it could not be
determined):

```json
{ "status": "success", "exists": "true", "size": 0x1F400000 }
```

### `/api/get_free_space`

Reports the storage on a console partition. The `path` is optional and defaults
to `/user`, the partition games install onto:

```json
{ "path": "/user" }
```

Response (byte counts in hex; `free` is the space available to install into):

```json
{ "status": "success", "path": "/user", "total": 0xE2D5B00000, "free": 0xB9B0F00000, "used": 0x290A400000 }
```

### `/api/uninstall_game`, `/api/uninstall_patch`

```json
{ "title_id": "CUSA00000" }
```

### `/api/uninstall_ac`, `/api/uninstall_theme`

```json
{ "content_id": "UP0000-CUSA00000_00-0000000000000000" }
```

### `/api/settings`

`GET` with no payload returns the current settings:

```json
{
  "status": "success",
  "ssl_verify": true,
  "ca_bundle": "/data/rpi_cacert.pem",
  "ca_bundle_loaded": true
}
```

`POST` (or `GET` with a `data` payload) updates them. Both fields are optional;
what you send is persisted to `/data/rpi_config.json` and survives a restart.

```json
{ "ssl_verify": false, "ca_bundle": "/data/my_roots.pem" }
```

Setting `ca_bundle` loads that file immediately and fails the request if it
cannot be read or parsed.

### `/static/<file>`

Serves files out of the working directory. This is how the download service
fetches the reference JSON and icon that `/api/install` writes; it is not a
general-purpose file server. `.json` and `.png` get their proper content types,
everything else is `application/octet-stream`.

## TLS verification

Package servers reached over `https://` have their certificate verified by
default: the chain, the host name, and the validity period are all checked.

The console's built-in root store is old, so certificates from current issuers
will often fail against it. To fix that, put a concatenated PEM bundle of the
roots you trust at `/data/rpi_cacert.pem` — it is picked up at startup, and
`/api/settings` can point at a different path. When an install fails on a TLS
problem, the error string says so and names the bundle path.

If you are serving packages from a host with a self-signed certificate, you can
turn verification off — globally via `/api/settings`, or for a single install by
passing `"ssl_verify": false` to `/api/install`. Plain `http://` servers are
unaffected either way.

## Examples

```bash
# Install a package and start downloading it
curl -s -X POST http://192.168.1.20:12800/api/install \
  -d '{"type":"direct","packages":["http://192.168.1.10/game.pkg"]}'
# => { "status": "success", "task_id": 3, "title": "Some Game" }

curl -s -X POST http://192.168.1.20:12800/api/start_task -d '{"task_id":3}'

# Watch it
curl -s -X POST http://192.168.1.20:12800/api/get_task_progress -d '{"task_id":3}'

# Install from a host with a self-signed certificate
curl -s -X POST http://192.168.1.20:12800/api/install \
  -d '{"type":"direct","packages":["https://nas.local/game.pkg"],"ssl_verify":false}'

# The same request as a GET
curl -s -G http://192.168.1.20:12800/api/is_exists \
  --data-urlencode 'data={"title_id":"CUSA00000"}'
```

## Host requirements

RPI reads the package header, the entry table and `param.sfo` out of the PKG
before it registers anything, so the host serving the file must:

- answer `Range` requests with `206 Partial Content` — a host that ignores the
  header and replies `200` with the whole file is rejected, because the bytes
  it returns come from offset 0 and are not the ones that were asked for;
- send a `Content-Length` (no chunked-only responses);
- serve the pieces of a split package in the order they are listed, each piece
  reachable on its own URL.

Checking a host by hand:

```bash
curl -sI -H 'Range: bytes=0-15' http://192.168.1.10/game.pkg
# => HTTP/1.1 206 Partial Content
# => Content-Range: bytes 0-15/4294967296
```

## NOTES

- The default port is 12800
- Some freeBSD net functions where giving issue with printing debug info out, so i swapped these to the sceNet* versions as they seemed to work.
- The server has no authentication and sends `Access-Control-Allow-Origin: *`.
  Anything that can reach the port can install and uninstall content, so keep it
  on a network you trust.

## Thanks

- [OpenOrbis/OpenOrbis-PS4-Toolchain](https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain)
- [flatz/ps4_remote_pkg_installer](https://github.com/flatz/ps4_remote_pkg_installer)
