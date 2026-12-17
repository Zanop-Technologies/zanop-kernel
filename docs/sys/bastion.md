# Bastion — compile-once volume trust

**Status:** active on every build. Intentionally documented only at a high
level; nothing here is a specification of the mechanism.

## What it is

Bastion is a trust gate that the filesystem engages exactly once, at boot,
after the volume mounts. When the gate is closed:

- the whole root directory is undeletable — `del`, `del --dir`, force
  removal and re-format all refuse, at every privilege level, including the
  kernel's own `remove_file_force()` path;
- individual paths under `/system`, `/etc` and `/boot` may additionally fall
  under the seal, decided per build, not per run. Paths anywhere else (the
  user's own files and folders) are never sealed individually.

When a removal is refused, `FS::last_remove_error()` returns the reason in
plain words ("protected by Bastion", "not found", ...) so the shell and the
desktop can show it instead of a bare failure.

Nothing in user space, the shell, the POSIX layer or an out-of-kernel tool
can reopen the gate for a running system.

## What we will say about how it works

- The decision is made from material that lives partly on the boot device
  and partly in constants that only exist inside the compiled kernel image.
- Neither half is meaningful on its own; there is no key, table or flag that
  can be patched, replayed or reconstructed from the other half, from a disk
  image, or from the binary.
- The gate's internal state is not addressable through any syscall, shell
  command or file path.
- The source of this module is commented nowhere and named nothing that
  describes its purpose beyond this file.

## What we will not say

We do not publish the derivation, the constants' roles, the on-medium
layout it inspects, or the conditions under which the gate opens. That
material is build-machine-side only (`make attest`-style tooling is where a
builder would interact with it, if at all).

## Guarantee shape

Treat the guarantee as "the running kernel will not delete the root", not
as cryptography against an attacker with unlimited offline time and the
source in hand. It is hardening against _the system itself_ and against
casual/offline analysis of a shipped image — deliberately awkward, not a
formal proof.
