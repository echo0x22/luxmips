#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The Debian packages that files copied from a Debian root (build-rootfs.sh's DONOR) belong to,
with their source packages and where those sources are kept (snapshot.debian.org).

    debian-sources.py DONOR_ROOT < paths-relative-to-the-root > list

Reads the donor's dpkg database only; a path that no package lists is reported as such."""
import pathlib
import sys
import urllib.parse


def norm(path):
    # a merged-/usr root: /bin, /sbin and /lib are /usr/bin, /usr/sbin and /usr/lib
    path = path.strip().lstrip("/")
    return path[4:] if path.startswith("usr/") else path


def main():
    donor = pathlib.Path(sys.argv[1])
    dpkg = donor / "var/lib/dpkg"
    owner = {}
    for listing in sorted((dpkg / "info").glob("*.list")):
        package = listing.name[:-len(".list")].split(":")[0]
        for line in listing.read_text(errors="replace").splitlines():
            owner.setdefault(norm(line), package)
    status = {}
    for block in (dpkg / "status").read_text(errors="replace").split("\n\n"):
        fields = dict(line.split(": ", 1) for line in block.splitlines() if ": " in line and not line.startswith(" "))
        if fields.get("Status", "").endswith(" installed") and "Package" in fields:
            status[fields["Package"]] = fields
    used, unowned = {}, []
    for path in sys.stdin.read().split("\n"):
        if not path.strip():
            continue
        package = owner.get(norm(path))
        if package:
            used.setdefault(package, 0)
            used[package] += 1
        else:
            unowned.append(path.strip())
    print("# Debian 11 (bullseye) mipsel binaries in this root filesystem, copied from a Debian root by")
    print("# luxmips/distro/build-rootfs.sh: binary package, version, architecture, files taken; source")
    print("# package and version; the source package (.dsc, original tarball, Debian changes) on")
    print("# snapshot.debian.org. `apt-get source PACKAGE=VERSION` on a bullseye system fetches the same.")
    for package in sorted(used):
        fields = status[package]
        version = fields["Version"]
        source, _, source_version = fields.get("Source", package).partition(" ")
        source_version = source_version.strip("()") or version
        url = "https://snapshot.debian.org/package/%s/%s/" % (source, urllib.parse.quote(source_version, safe=""))
        print("%s %s %s %d  source %s %s  %s" % (package, version, fields.get("Architecture", "?"),
                                                 used[package], source, source_version, url))
    for path in unowned:
        print("# not in any package (made by a maintainer script): %s" % path)


if __name__ == "__main__":
    main()
