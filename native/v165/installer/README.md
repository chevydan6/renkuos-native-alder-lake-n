<!-- SPDX-License-Identifier: MIT -->
# N100 Setup V165 for RenkuOS x86_64

[Download the experimental installer](https://github.com/chevydan6/renkuos-native-alder-lake-n/releases/tag/n100-v165-setup-1)

This is a native RenkuOS/Haiku application for **a separate, mounted, offline
N100 test volume**. It will refuse the running OS, a generic Haiku install
or an unknown base package. Keep a bootable recovery system and a separate
backup. Do not use your only boot volume.

Restore any previous N100 Setup installation before installing this version.

## Install

1. Boot a separate RenkuOS or Haiku x86_64 system with Bash, coreutils,
   the Haiku package utility, filepanel and alert. Mount the N100 test
   volume read/write with at least 300 MiB free. Close other package tools.
2. Download one asset and verify its hash against the release SHA256SUMS.
   The portable ZIP contains a folder named N100-V165. Extract it and open
   **N100 Setup**. Alternatively install the HPKG on the maintenance system
   and open **/boot/system/apps/N100-V165/N100 Setup**. Installing the HPKG
   alone only installs the utility.
3. Select **Install**, choose the root of the offline N100 volume and
   confirm the displayed location. Wait for success before ejecting.
4. Keep the **N100-V165.backup** folder at the volume root. Boot the
   test volume to use the updated drivers.

For Terminal, change to the installer folder and use
`bash setup.sh check "/N100 Test"` for a read-only compatibility and
integrity check. Replace `check` with `install` or `restore` for those
operations. The Terminal commands act immediately.

## Restore

Boot the maintenance system, mount the same test volume and run **N100
Setup → Restore**. The installer verifies saved originals and refuses to
overwrite an unexpected later update. It removes packages that were absent
before installation. After a successful restore, archive the backup folder
outside the target before reinstalling.

The three replacements are individually staged. A normal write failure
triggers rollback. Power loss can interrupt the sequence. In that case
keep the target offline and preserve both N100-V165.backup and the hidden
.n100-v165.lock directory. After confirming no installer is running, move
the stale lock directory outside the target. If the backup has a ready
marker use Restore. If no ready marker was written, activation had not
started. Never boot a partially restored system.

## Compatibility and scope

The supported base is the private RenkuOS N100 x86_64 test line using
`haiku-r1~beta6_hrev60072_975_dirty-1-x86_64.hpkg`. Setup checks the package
digest against the V154, V162, V163, V164 and original V164 packaging
input hashes in setup.sh. Other builds and explicit activation lists are
unsupported. The tool preserves the matching kernel and replaces only
intel_memory_owner, intel_extreme and the Intel AGP GART module within
the base HPKG. It stages
mesa_anv.hpkg and vulkan_loader.hpkg beside it. It does not enable private
GPU admission, change system settings, install games or flash boot media.

The [driver source](../../v164/) identifies the integrated source revision.
Both Vulkan packages now require haiku >= r1~beta6. The installer
preserves the base system metadata on the offline target. The host tests used extracted installer contents and copies of V154,
V162, V163 and V164 system packages. They verified the system package file
delta, payloads, restore, conflicting package rejection and automatic
rollback after a simulated replacement error. The native launcher was
cross-compiled. GUI launch, native package activation and boot on physical
hardware remain unverified. This prerelease makes no conformance claim.

## Build and test

Use the Haiku x86_64 SDK, cross compiler, host Haiku package tool and
the matching payload files listed in payload.sha256. The released ZIP
provides the payload inputs and notices. Set SDK to the sysroot, CC to
the cross compiler, PKG to the absolute host package tool path and
TMPDIR to a work directory. Run `bash build.sh /path/to/N100-V165 /new/output`.
Run `PATH="$(dirname "$PKG"):$PATH" bash test.sh /path/to/N100-V165 /path/to/original-system.hpkg`
on Linux. Only temporary copies are modified by the test.
