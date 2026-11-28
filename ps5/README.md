# RPI for PS5

Run `make -C ps5` from the repository root. The output is `ps5/RPI-PS5.elf`
for a PS5 homebrew ELF loader with the PS5SDK entry-point ABI. The PS4 package
build still uses the root Makefile.

The Linux build needs GNU make, Clang, LLD, curl, tar, and sha256sum. The first
build downloads and verifies the pinned PS5SDK archive into `ps5/.deps/`.
For an existing SDK source checkout, set `PS5SDK` to its absolute path.
The build uses the SDK's user-space startup and libc routines.
[SDK revision and license](https://github.com/PS5Dev/PS5SDK/tree/a2e03a2a0231a3a3397fa6cd087a01ca6d04f273)

## Direct install

The ELF listens on port 12800. The launch environment must already grant the
process access to the PS5 AppInst service. A submission returns the system
error code if loading, initialization, or submission fails. The listener
accepts requests from your LAN without authentication.

Register one HTTP or HTTPS package URL reachable from the PS5. Percent-encode
spaces in the URL. The system installer handles the transfer and its TLS policy.

```sh
curl -sS http://PS5-IP:12800/api/install \
  --json '{"type":"direct","packages":["http://HOST-IP/demo.pkg"]}'
```

Pass the returned integer `task_id` to start the install. For example, for ID 1:

```sh
curl -sS http://PS5-IP:12800/api/start_task --json '{"task_id":1}'
```

A successful start means the PS5 installer accepted the request. Check console
Notifications for completion. Repeating a successful start with the same ID
does not submit it again while the ID is retained. Use `/api/unregister_task`
with the same JSON to discard a pending registration. The ELF keeps up to 32
IDs in memory and reclaims the oldest submitted IDs first. Restarting it
clears the table.

Poll `/api/get_task_progress` with the same `task_id`. The response includes
the AppInst state, downloaded and total bytes, remaining time, copy and
promotion progress, and the task error. A registration that has not started
reports `registered` and `progress_available: false`. When AppInst accepts a
request without returning a content ID, progress reports `submitted` and
`progress_available: false`. Check the console's Notifications for final
installation status.

The four routes accept POST or a GET `data` query.
Split packages, reference manifests, and the TV dashboard
remain PS4-only in this repository. Firmware and package compatibility require
an on-console test. The AppInst ABI used here is documented in the
[PS5 installer declarations](https://github.com/MaxMilu/ps5-direct-package-installer/blob/main/include/appinst.hpp).

CI builds and tests this target independently and uploads `RPI-PS5.elf` as
an Actions artifact. For shutdown and restart from a configured controller on port 12800, see
the [remote power setup](../README.md#remote-shutdown-and-restart).

Run `make -C ps5 check` for the host HTTP tests. They use the shared Sandbird
server and JSON parser with a simulated installer, including an installer
error followed by a retry and concurrent starts of one task.
