# Phase 4: the installer daemon and package

## Flow

1. The Settings pane, running as `mobile`, atomically writes `/var/mobile/Library/Spiral/request.plist` with an action and a nonce.
2. launchd watches that folder (`com.spiral.installer`, `WatchPaths`) and starts `/usr/libexec/spirald` as root.
3. spirald validates and deletes the request, then runs the action: `install`, `remove`, `cancel` or `respring`.
4. Progress goes to the root-owned `/Library/Spiral/status.plist`, followed by the Darwin notification `com.spiral.status-changed`.

Install steps:

- **Pre-check.** The device must be on iOS 5.1.1 and not an iPad. Every target file and launchd job must be absent, every needed parent folder must exist, and there must be enough free space.
- **Download.** An HTTPS range request to Apple starts at the rootfs member, and the download stops as soon as the last needed chunk arrives. If it fails, it's retried up to 3 times. An idle-sleep power assertion is held throughout.
- **Stage.** Each entry is rebuilt into a private staging folder and SHA-256 checked. The rebuilt SpringBoard bundle executable is signed with `ldid -S`.
- **Journal.** The full list of paths about to be created is written to `/Library/Spiral/removing`.
- **Commit.** Signals are blocked while staged files are renamed into place, parents first.
- **Record.** The install record is written to `/Library/Spiral/installed`, which is also the marker the tweak checks, and then the journal is deleted.
- **Load.** The three Siri launchd jobs load. A SpringBoard restart is offered.

Remove: the marker is renamed to `removing`, so the tweak goes inert at once, and every recorded path is checked against the manifest. The jobs unload, then the recorded paths are deleted in reverse order. dpkg's `prerm` runs `spirald --remove`, so uninstalling the package restores stock.

## Measured on the emulator (iPhone 4, 5.1.1, Wi-Fi through the host)

| Step | Result |
|---|---|
| Download from Apple through tlsfix | 785 MB in about 3.5 to 3.75 min (the stream stops about 2 MB before the end of the member) |
| Rebuild, verify, sign and place | about 4 s, 1,650 paths (1,647 payload entries plus 3 launchd jobs) |
| assistantd | started by its job, running as `mobile` |
| SpringBoard restart | came back, no crash reports |
| Remove Siri, then `dpkg -r` | root filesystem file list identical to the pre-install snapshot |

## Findings

- **The jailbreak stash.** `/Applications` lives on the data partition, so renaming from staging fails with `EXDEV`. spirald then copies to `<target>.spiral-tmp` in the target folder and renames it there, so the final step stays atomic.
- **tlsfix.** Its Substrate filter is `com.apple.CFNetwork`, so it loads into spirald through CFNetwork with no extra work.
- **Executables need `sdkcompat/crt1.S`.** Without it, they get `LC_MAIN` and crash at launch on iOS 5.

## Security properties

- A request is honoured only if the request folder isn't a symlink and is owned by `mobile` or root, and the request is a regular file with one link, owned by `mobile`, at most 4 KB, opened with `O_NOFOLLOW`. Sandboxed apps can't write there.
- Requests carry an action word and a nonce only. No paths or URLs are taken from them.
- The download URL comes from the root-owned manifest and must be HTTPS. Redirects away from HTTPS are refused. The `Content-Range` must match the expected offset and total size. Integrity doesn't depend on TLS: every file is SHA-256 checked before it's placed.
- Root writes only to root-owned paths: status, log, staging and the cache in `/var/root/Library/Caches/Spiral` (mode 0700). Every create uses `O_NOFOLLOW` and `O_EXCL`.
- spirald never overwrites a file. It refuses to start if any target exists, and checks again immediately before each rename.
- Removal deletes only paths that appear in both the install record and the manifest, and only if each path still has the type spirald created.
- The decrypted chunk store and staging files are deleted after every run, whether it succeeded or failed.
- setuid and setgid bits from the manifest are stripped.

The full audit is still scheduled for phase 5.
