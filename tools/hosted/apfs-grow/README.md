# Resizing Hosted macOS Disk Images (`resize-macvm-disk.sh` + `apfs-grow`)

Growing a prebuilt Apple Silicon macOS disk image on XnuLinux hits two distinct blockers:

1. **Trailing `RecoveryOSContainer` blocks contiguous APFS growth**: Apple's default GPT layout places `RecoveryOSContainer` (type `AF0C`, ~5 GiB) immediately after the main APFS `Container` (type `AF0A`). Simply extending the raw image leaves new space after Recovery, not after APFS.
2. **`diskutil apfs resizeContainer` fails on missing SEP keybag**: Even after moving Recovery and extending the `AF0A` partition, `diskutil` runs `fsck_apfs -n -x -l` as a pre-check, which fails on hosted XNU (no Apple SEP hardware) with:
   ```text
   error: container keybag (...): failed to get keybag data: Device not configured
   Error: -69716: Storage system verify or repair failed
   ```

## Two-Step Lossless Workflow (Grow-Only)

### 1. Host (Linux): Expand image & relocate `RecoveryOSContainer`
Stop the VM first, then expand the raw disk image (for example from 60 GiB to 105 GiB):

```bash
scripts/resize-macvm-disk.sh /path/to/mac.img 105
```

This sparse-extends the image, copies `RecoveryOSContainer` to the new tail with SHA-256 verification, extends the `AF0A` partition contiguously to meet it, preserves all GPT GUIDs/names, and validates the table with `sgdisk -v`.

### 2. Guest (hosted macOS): Grow the APFS container in-place
Build `apfs-grow` on macOS ARM64:

```bash
make -C tools/hosted/apfs-grow
```

Install `/usr/local/bin/apfs-grow` inside the hosted macOS guest and run as root:

```bash
CONT=$(diskutil apfs list | awk '/Container disk/ {print $3; exit}')
/usr/local/bin/apfs-grow "$CONT" 0
```

Optionally install `xnulinux-apfs-autogrow.sh` to `/usr/local/bin/` and `org.xnulinux.apfs-autogrow.plist` to `/Library/LaunchDaemons/` so any future host-side expansion automatically expands APFS on the next boot.

## Safety Scope
- **Grow-only**: Both `resize-macvm-disk.sh` and `apfs-grow` explicitly refuse to shrink images or containers.
- **Offline host step**: `resize-macvm-disk.sh` checks `/proc/*/fd` and refuses to modify an image held open by a running VM.
