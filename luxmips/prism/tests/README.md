# Prism host tests

`test_kernel_install.py` executes the real `cmd_kernel_install` function from
both authored device scripts in disposable host directories. The VFBOOT mount
is replaced with a test directory and no device, USB, or flash I/O occurs.

Run it from the repository root:

```sh
python3 -m unittest -v luxmips/prism/tests/test_kernel_install.py
python3 -m unittest -v luxmips/prism/tests/test_upgrade.py
```

The cases cover canonical paired rollback, incomplete and wrong-class package
rejection before VFBOOT access, extra and symlink payload rejection, existing half-pair
rejection, and preservation of both old pairs when staged media read-back
verification fails. They also inject a DTB activation failure and verify that
the active kernel name stays unpublished while the coherent previous pair
remains available to the loader. Equivalent previous-slot and final kernel
publication failures verify that one complete loader-visible pair remains.

`test_upgrade.py` executes the production device shell functions against a
disposable local repository and filesystem. It covers newest-version index
selection, update/identical/missing decisions, downgrade refusal and override,
protected boot-class skipping, continuation after one failed package,
malformed-index rejection without cache replacement, host build validation,
full payload preflight before destination mutation, recovery of newly created
paths after a simulated mid-write failure, missing-dependency continuation,
duplicate manifest-field rejection, normalized dependency and kernel-release
metadata, byte-identical device/rootfs Prism scripts, name validation in
`remove`/`verify`/`info` (an empty or `../` name never reaches `rm -rf`), `verify`
of a package that is not installed, and a payload link to a directory, both on first install
and when an upgrade replaces the installed link. It performs no device
or media I/O. The kernel suite also validates VFBOOT source, filesystem, label,
and USB-transport gating with mocked mount metadata.
