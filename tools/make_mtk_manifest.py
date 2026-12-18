"""Generate the MTK sidecar from the final standalone release ZIP."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import stat
from zipfile import ZipFile

PLUGIN = "FSCB738TQ-Nextgen"


def build_manifest(archive):
    match = re.fullmatch(rf"{PLUGIN}\.v(\d+(?:\.\d+)+)\.zip", archive.name)
    if not match:
        raise ValueError(f"Expected {PLUGIN}.v<version>.zip")
    version = match.group(1)
    files = []
    seen = set()
    with ZipFile(archive) as package:
        for entry in package.infolist():
            parts = entry.filename.rstrip("/").split("/")
            if (parts[0] != PLUGIN or any(x in ("", ".", "..") for x in parts)
                    or "\\" in entry.filename or ":" in entry.filename
                    or stat.S_ISLNK(entry.external_attr >> 16)):
                raise ValueError(f"Unsafe or unexpected ZIP entry: {entry.filename}")
            if entry.is_dir():
                continue
            path = "/".join(parts[1:])
            if not path or path.casefold() in seen:
                raise ValueError(f"Missing or duplicate path: {entry.filename}")
            seen.add(path.casefold())
            with package.open(entry) as stream:
                digest = hashlib.file_digest(stream, "sha256").hexdigest()
            files.append(dict(path=path, size=entry.file_size, sha256=digest))
    required = {"64/mac.xpl", "64/lin.xpl", "64/win.xpl", "profiles/FSC_zibo_b738.json"}
    if not required.issubset({f["path"] for f in files}):
        raise ValueError("Missing FSC plugin binary or factory profile")
    with archive.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    return dict(schemaVersion=1, packageId="wahltho.fscb738tq-nextgen", packageVersion=version,
                releaseTag="v" + version, channel="stable", repository=f"https://github.com/wahltho/{PLUGIN}",
                installScope="xPlaneInstallation", layout="directory", targetPath=f"Resources/plugins/{PLUGIN}",
                supportedProducts=["zibo-737ng"], supportedPlatforms=["win-x64", "osx-x64", "osx-arm64", "linux-x64"],
                restartRequired=True, archive=dict(fileName=archive.name, rootPath=PLUGIN, size=archive.stat().st_size,
                                                  sha256=digest),
                protectedPaths=["profiles/**", "log/**"], files=sorted(files, key=lambda f: f["path"]))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    archive = parser.parse_args().archive
    manifest = build_manifest(archive)
    out = archive.with_name(f"{PLUGIN}-{manifest['packageVersion']}-manifest.json")
    out.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(out)
