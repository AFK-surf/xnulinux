# Keystore lifecycle

`xnulinux-boot.sh` resumes an existing XnuEAN store. It never creates or resets one,
including after a service restart. Missing, inaccessible or structurally malformed
state stops the start **before module builds or host configuration changes**.
The script does not check the opaque Apple blobs' cryptographic validity.

## New installation

On the Linux host, as the user that runs the boot script, create the store once:

```sh
python3 scripts/xnulinux-keystore.py init /var/tmp/xnu-keystore.bin
```

This default path remains compatible with existing configurations. For durable
operation, choose a private, persistent directory instead and set an absolute
`KEYSTORE` path in `/etc/xnulinux.conf` (or the installation's `MAC_CONF`). The
parent directory must already exist and be writable. A relative `KEYSTORE` in
the environment is relative to the caller's working directory; configuration
file paths follow the boot script's repository-relative convention. Set `KEYSTORE`,
`DISK`, `INPUT_IN` and `FB_DUMP` through these settings, not duplicate module
parameters in `XNU_ARGS`; such overrides are refused before host changes. The
keystore must not alias the disk, transient I/O files or the boot log.

`init` creates a mode-0600, 1 MiB file with a valid empty XEAN header. It fails if
**anything** already exists at the destination, including a symlink. It stages
and fsyncs the complete file before publishing it without replacement, then
fsyncs its directory. A directory-sync error is reported even if publication
already happened: inspect the path instead of assuming it was not created.

The boot script currently requires a store even for the free PureDarwin collection,
which does not use XnuEAN. Give each installation its own file; an empty valid
store suffices for PureDarwin.

## Resume and existing installations

```sh
python3 scripts/xnulinux-keystore.py resume /var/tmp/xnu-keystore.bin
scripts/xnulinux-boot.sh
```

The first command is an optional offline preflight; the boot script performs it
automatically. It opens the file without truncation and requires a writable regular
file with one hard link, the expected size and magic, at most 16 distinct entries,
and blob lengths within the existing 64 KiB limit and file bounds. Symlinks and
shared inodes are refused. Valid existing stores are reused byte for byte, including
unused trailing bytes; permissions are not silently changed. Protect older files
and their parent directories against access by other users.

A previous boot may have left an all-zero file that XnuEAN treated as empty.
Resume now refuses that ambiguous state rather than treating possible data loss
as a new installation. A truncated file, bad header or invalid entry is likewise
an error. Diagnose it and recover the installation's matching disk and store;
do not reset a store merely to make startup proceed.

## Reset and migration

With the hosted system and its service stopped, an explicit destructive reset is:

```sh
python3 scripts/xnulinux-keystore.py reset /var/tmp/xnu-keystore.bin
```

`reset` requires an existing writable, unshared regular file. It replaces that file
with a staged, synced empty store, rather than truncating it in place. A failed
staging write leaves the old file unchanged. This **destroys the installation's
stored platform state** and can make its disk's keybags unusable. It is not a
repair, password recovery or account migration operation. Use it only when
intentionally provisioning a new installation and pairing it with the appropriate
new disk and identity.

The existing XEAN format has no version field, authentication or migration
contract. No new format or automatic migration is introduced here. Existing valid
XEAN files need no conversion; unknown formats are rejected. A future format
migration needs a separately implemented offline conversion with recovery tests,
not an alias for reset.

## Boundaries

- Run lifecycle operations offline, serialized with start/stop and other operators.
  The helper refuses operations while `/sys/module/xnu` exists, but this is not a
  lock against a concurrent start. A host manager and run-long ownership contract
  remain future work. Do not edit or replace the store while XNU runs.
- Keep the disk, keystore and installation identity together. Switching disks or
  recreating one with `mk-macvm-disk.sh` is not resuming the old installation. Do
  not reuse a trusted installation's identity in a parallel clone.
- The current XnuEAN writer still lacks transactional runtime commits and reliable
  error propagation. The boot preflight does not close the gap between validation
  and the kernel opening the file, and direct `insmod` bypasses it. Runtime
  corruption/read failures and ignored open failures still need kernel-side fixes.
- Fsync of the **offline init/reset file** is not a durable runtime Apple keybag
  contract. There is no blob checksum, encryption, anti-rollback guarantee,
  FileVault qualification, Intel platform adapter or iCloud/ADP qualification here.
- Script tests use synthetic XEAN entries and stand-in host commands. They do not
  execute XNU or establish that a real Apple key remains usable after reboot.
