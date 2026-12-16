#!/usr/bin/env python3
#
# SPDX-FileCopyrightText: 2026 The LineageOS Project
# SPDX-License-Identifier: Apache-2.0
#
"""Audit the face README device table against Motorola dump evidence.

The device rows in aidl/face/hidl/README.md are easy to let drift when a codename
is rebranded, a dump moves from HIDL to a different AIDL version, or an engine
appears in a build the README describes as engine-less.  This script checks the
model, the vendor face service, the engine libraries and the AIDL version of
every row against tools/face-dump-evidence.json, which is checked in so the
normal run needs no network access.

Refresh the evidence from the public dumps with:

    python3 tools/face_readme_audit.py --refresh

The refresh reads the model, the AIDL version, the face services and the engine
libraries of the dumps for the codenames the README tables, so eight rows cost
eight dumps instead of a survey of the whole host, and writes them to the
evidence.  The engine list covers every stack the dumps ship: Qualcomm's Face3D
and Tetras, Spreadtrum's face ID, Megvii's unlock engine and ArcSoft's
libarcsoft_faceid.so.  The Vendor face service and Engine libraries cells of
every row are checked in both directions: a name in a cell must be shipped by
the dump, and every binary or library the dump ships must be named in the cell.
A row that declares a face-isv service must also carry its `(AIDL N)` label, so
an AIDL engine cannot be listed without its version.

The audit also reads device/motorola and fails when one of its trees has no
README row, so a new device cannot land there without being documented.  A dump
with neither a row nor a tree is out of scope, not a failure.

The script reads only the README, the evidence file and the names of the
device/motorola trees.  It never edits any of them; a refresh writes the
evidence file and then audits the README against it.
"""

from __future__ import annotations

import argparse
import datetime
import http.client
import json
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_README = ROOT / "aidl/face/hidl/README.md"
DEFAULT_EVIDENCE = ROOT / "tools/face-dump-evidence.json"
DEFAULT_DUMP_ROOT = "https://dumps.tadiphone.dev/dumps/motorola"
DEFAULT_DEVICES = ROOT.parents[1] / "device/motorola"
USER_AGENT = "lineage-face-readme-audit/1.0"

BRANCH_RE = re.compile(r"h=([A-Za-z0-9._%+-]+-release-keys)")
AIDL_RE = re.compile(r"\(AIDL\s+(\d+)\)", re.IGNORECASE)
SERVICE_RE = re.compile(r"face(?:@1\.0)?-service\.face-isv")
# Vendor face services: the binaries in vendor/bin/hw.  Motorola ships the HIDL
# shim, the Tetras AIDL service, MediaTek's and Spreadtrum's face services and,
# on pokerp, Tinno's HAL, which spells the name "faceunlock" rather than
# "face".
FACE_SERVICE_RE = re.compile(
    r"^(?:[\w.]+\.)?face(?:unlock)?(?:@[\d.]+)?-service[\w.@-]*$"
)
PACKAGE_PREFIX_RE = re.compile(r"^(?:\w+\.)+")
# The engine shared libraries the dumps actually ship: Qualcomm's Face3D stack
# with the Tetras TA and libFaceUnlock.so (the AIDL service's engine),
# Spreadtrum's face ID engine and its Trusty bridge, Megvii's unlock engine,
# and ArcSoft's libarcsoft_faceid.so, which the MediaTek face service links on
# penangf (the Moto app's copy sits in product/priv-app, outside the scanned
# dirs).  Detection, analysis and pose stages stay out even where a face
# service ships them: libfacealgapi.so links libsprdcamalgassist.so,
# libfacepose.so is linked by nothing in the Spreadtrum stack, and
# libFaceDetect*, libfaceanalyze_SDK.so, libAncFaceDetect.so,
# libmmcamera_faceproc*.so, libfeature.face.so, libsprdfacebeauty*.so and
# libfaceskinseg*.so are camera stages, not engines.
ENGINE_LIBRARY_RE = re.compile(
    r"^lib(?:"
    r"Face3DTA|Face3D_hlos|face3d_dev|FaceUnlock"  # Qualcomm, Tetras
    r"|sprdfaceid|faceid_ca"  # Spreadtrum engine and its Trusty bridge
    r"|megface|megface-new|MegviiUnlock"  # Megvii
    r"|arcsoft_faceid"  # ArcSoft face ID SDK, the engine on MediaTek
    r")\.so$"
)
AIDL_MANIFEST_RE = re.compile(r"face-default_(\d+)\.xml")
AIDL_NDK_RE = re.compile(r"android\.hardware\.biometrics\.face-V(\d+)-ndk")
AIDL_UNVERSIONED_RE = re.compile(
    r"(?:face-default\.xml|android\.hardware\.biometrics\.face-V1-ndk)"
)

PROP_PATHS = (
    ("product/etc/build.prop", "ro.product.product.model"),
    ("system/system/build.prop", "ro.product.system.model"),
    ("vendor/build.prop", "ro.product.vendor.model"),
    ("odm/etc/build.prop", "ro.product.odm.model"),
    ("system/build.prop", "ro.product.system.model"),
)


class AuditError(RuntimeError):
    """A dump or README structure could not be read."""


def fetch(url: str, *, timeout: float, attempts: int = 4) -> str | None:
    """Fetch a URL, returning None only for a 404."""
    last_error: Exception | None = None
    for attempt in range(attempts):
        request = urllib.request.Request(url, headers={"User-Agent": USER_AGENT})
        delay = 1.5 * (attempt + 1)
        try:
            with urllib.request.urlopen(request, timeout=timeout) as response:
                return response.read().decode("utf-8", "replace")
        except urllib.error.HTTPError as error:
            if error.code == 404:
                return None
            if error.code == 429:
                retry_after = error.headers.get("Retry-After")
                delay = float(retry_after) if retry_after else 10.0 * (attempt + 1)
            last_error = error
        except (
            urllib.error.URLError,
            TimeoutError,
            ConnectionError,
            http.client.HTTPException,
        ) as error:
            last_error = error
        if attempt + 1 < attempts:
            time.sleep(delay)
    raise AuditError(f"could not fetch {url}: {last_error}")


def dump_url(
    root: str, codename: str, path: str, branch: str | None = None
) -> str:
    path = urllib.parse.quote(path, safe="/")
    url = f"{root.rstrip('/')}/{codename}/plain/{path}"
    if branch is None:
        return url
    return f"{url}?h={urllib.parse.quote(branch, safe='')}"


def choose_branch(branches: set[str]) -> str:
    """Pick the newest user build, using the Android release number first."""
    def key(branch: str) -> tuple[int, str]:
        match = re.search(r"user-(\d+)", branch)
        return (int(match.group(1)) if match else -1, branch)

    return max(branches, key=key)


def discover_branch(root: str, codename: str, timeout: float) -> str:
    page = fetch(f"{root.rstrip('/')}/{codename}/", timeout=timeout)
    if page is None:
        raise AuditError(f"{codename}: dump directory not found")

    branches = {
        urllib.parse.unquote(branch) for branch in BRANCH_RE.findall(page)
    }
    if not branches:
        raise AuditError(f"{codename}: no release-keys branch found")
    return choose_branch(branches)


def face_services(
    root: str, codename: str, branch: str | None, timeout: float
) -> list[str]:
    """The face service binaries in a dump's vendor/bin/hw."""
    tree = fetch(
        dump_url(root, codename, "vendor/bin/hw/", branch), timeout=timeout
    )
    if tree is None:
        return []
    names = re.findall(r"<a href='[^']*'>([^<]+)</a>", tree)
    return sorted(name for name in names if FACE_SERVICE_RE.match(name))


def engine_libraries(
    root: str, codename: str, branch: str | None, timeout: float
) -> list[str]:
    """The face engine shared libraries in a dump's vendor lib directories."""
    libraries: set[str] = set()

    for directory in ("vendor/lib64/", "vendor/lib/"):
        tree = fetch(dump_url(root, codename, directory, branch), timeout=timeout)
        if tree is None:
            continue
        names = re.findall(r"<a href='[^']*'>([^<]+)</a>", tree)
        libraries.update(name for name in names if ENGINE_LIBRARY_RE.match(name))

    return sorted(libraries)


def collect_dump(
    root: str, codename: str, timeout: float
) -> tuple[dict[str, Any], list[str], list[str]]:
    """Read one dump: the device facts, its face services and its engines."""
    branch = discover_branch(root, codename, timeout)

    found: list[tuple[str, str]] = []
    for path, key in PROP_PATHS:
        text = fetch(dump_url(root, codename, path, branch), timeout=timeout)
        if not text:
            continue
        for line in text.splitlines():
            line = line.strip()
            if not line.startswith(f"{key}="):
                continue
            model = line.split("=", 1)[1].strip()
            if (
                model
                and " for arm64" not in model.lower()
                and model.lower() != codename.lower()
            ):
                found.append((path, model))

    # Product and system props carry the retail model.  Vendor/ODM props can
    # carry a platform build name or a stale carrier model (dubai's vendor
    # partition says moto g200 5G while product/system say motorola edge 30).
    marketing_paths = {
        "product/etc/build.prop",
        "system/system/build.prop",
        "system/build.prop",
    }
    models = [model for path, model in found if path in marketing_paths]
    if not models:
        models = [model for _path, model in found]
    models = list(dict.fromkeys(models))
    if not models:
        raise AuditError(f"{codename}: no ro.product.*.model property")

    all_files = fetch(
        dump_url(root, codename, "all_files.txt", branch), timeout=timeout
    )
    if all_files is None:
        raise AuditError(f"{codename}: all_files.txt not found")

    services = face_services(root, codename, branch, timeout)

    versions = {
        int(version) for version in AIDL_MANIFEST_RE.findall(all_files)
    }
    versions.update(int(version) for version in AIDL_NDK_RE.findall(all_files))

    aidl = None
    if any(SERVICE_RE.search(service) for service in services):
        if not versions:
            if not AIDL_UNVERSIONED_RE.search(all_files):
                raise AuditError(
                    f"{codename}: AIDL face service found but no version file"
                )
            versions = {1}
        if len(versions) != 1:
            raise AuditError(
                f"{codename}: conflicting AIDL versions {sorted(versions)}"
            )
        aidl = next(iter(versions))

    libraries = engine_libraries(root, codename, branch, timeout)
    return {"branch": branch, "models": models, "aidl": aidl}, services, libraries


def refresh_evidence(
    readme: Path, evidence_path: Path, root: str, timeout: float
) -> None:
    """Fetch the dumps of the tabulated codenames only and rewrite evidence."""
    codenames = sorted(
        {
            row["Codename"].strip("`")
            for row in readme_rows(readme.read_text())
        }
    )
    devices: dict[str, Any] = {}
    services_by_dump: dict[str, list[str]] = {}
    libraries_by_dump: dict[str, list[str]] = {}
    errors: list[str] = []

    # The dump host rate-limits parallel clients (HTTP 429), so fetch serially.
    for codename in codenames:
        try:
            device, services, libraries = collect_dump(
                root, codename, timeout
            )
        except AuditError as error:
            errors.append(str(error))
            continue
        devices[codename] = device
        if services:
            services_by_dump[codename] = services
        libraries_by_dump[codename] = libraries

    if errors:
        raise AuditError("refresh failed:\n  " + "\n  ".join(sorted(errors)))

    evidence = {
        "generated_at": datetime.datetime.now(
            datetime.timezone.utc
        ).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "source": root,
        "devices": dict(sorted(devices.items())),
        "face_services": dict(sorted(services_by_dump.items())),
        "face_libraries": dict(sorted(libraries_by_dump.items())),
    }
    evidence_path.write_text(json.dumps(evidence, indent=2) + "\n")


def split_row(line: str) -> list[str]:
    return [cell.strip() for cell in line.strip().strip("|").split("|")]


def is_separator(cells: list[str]) -> bool:
    return bool(cells) and all(
        re.fullmatch(r":?-{3,}:?", cell.replace(" ", "")) for cell in cells
    )


def readme_rows(text: str) -> list[dict[str, str]]:
    """Return rows from Markdown tables that have Device and Codename columns."""
    rows: list[dict[str, str]] = []
    header: list[str] | None = None

    for line_number, line in enumerate(text.splitlines(), start=1):
        if not line.lstrip().startswith("|"):
            header = None
            continue

        cells = split_row(line)
        if header is None:
            header = cells
            continue
        if is_separator(cells) or len(cells) != len(header):
            continue

        row = dict(zip(header, cells))
        if "Device" in row and "Codename" in row:
            row["_line"] = str(line_number)
            rows.append(row)

    return rows


def canonical_model(value: str) -> str:
    value = value.lower().replace("motorola", "moto")
    value = re.sub(r"\bg\s*\(\s*(\d+)\s*\)", r"g\1", value)
    value = re.sub(r"\bedge\s*\(\s*(\d{4})\s*\)", r"edge \1", value)
    value = re.sub(r"[^a-z0-9]+", " ", value)
    return " ".join(value.split())


def model_matches(device: str, evidence_model: str) -> bool:
    alternatives = re.split(r"\s*/\s*", device)
    expected = canonical_model(evidence_model)
    return any(canonical_model(alternative) == expected for alternative in alternatives)


def binary_names(name: str) -> set[str]:
    """The ways a README cell may name one dumped binary.

    A cell drops the AIDL package prefix (``android.hardware.biometrics.``),
    so a name is whole when it is the file name or the file name without that
    prefix, never a shorter piece of either: ``face@1.0-service.face`` is not
    ``face@1.0-service.faceauth``.
    """
    return {name, PACKAGE_PREFIX_RE.sub("", name)}


def service_failures(
    readme: Path, line: str, codename: str, cell: str, dump: list[str]
) -> list[str]:
    """Check a row's Vendor face service cell against the dump's binaries."""
    failures: list[str] = []
    covered: set[str] = set()

    for token in re.findall(r"`([^`]+)`", cell):
        matches = [name for name in dump if token in binary_names(name)]
        if not matches:
            failures.append(
                f"{readme}:{line}: {codename}: README service {token!r} "
                f"but the dump ships {dump!r}"
            )
        covered.update(matches)

    for name in dump:
        if name not in covered:
            failures.append(
                f"{readme}:{line}: {codename}: dump ships {name} but the "
                "Vendor face service cell does not mention it"
            )

    return failures


def library_failures(
    readme: Path, line: str, codename: str, cell: str, dump: list[str]
) -> list[str]:
    """Check a row's Engine libraries cell against the dump's libraries."""
    failures: list[str] = []
    covered: set[str] = set()

    for token in re.findall(r"`([^`]+)`", cell):
        # The cell is prose: it also names source trees, model directories and
        # trustlets in backticks.  Only library names are checked.
        if not token.endswith(".so"):
            continue
        if token in dump:
            covered.add(token)
        else:
            failures.append(
                f"{readme}:{line}: {codename}: README engine library "
                f"{token!r} but the dump ships {dump!r}"
            )

    for name in dump:
        if name not in covered:
            failures.append(
                f"{readme}:{line}: {codename}: dump ships {name} but the "
                "Engine libraries cell does not mention it"
            )

    return failures


def device_codenames(device_dir: Path) -> list[str]:
    """The devices device/motorola has a tree for.

    Common trees are shared by several devices and need no row of their own.
    """
    return sorted(
        entry.name
        for entry in device_dir.iterdir()
        if entry.is_dir()
        and not entry.name.startswith(".")
        and not entry.name.endswith("-common")
    )


def audit(
    readme: Path, evidence_path: Path, device_dir: Path = DEFAULT_DEVICES
) -> list[str]:
    if not evidence_path.exists():
        return [
            f"{evidence_path}: missing; run "
            f"`python3 {Path(__file__).relative_to(ROOT)} --refresh`"
        ]

    evidence = json.loads(evidence_path.read_text())
    devices = evidence.get("devices", {})
    services_by_dump = evidence.get("face_services", {})
    libraries_by_dump = evidence.get("face_libraries", {})
    text = readme.read_text()
    rows = readme_rows(text)
    failures: list[str] = []

    # Every device tree needs a row: a dump no row mentions is survey data, but
    # a tree this repository builds is not.
    if not device_dir.is_dir():
        failures.append(f"{device_dir}: device tree directory not found")
    else:
        listed = {row["Codename"].strip("`") for row in rows}
        for codename in device_codenames(device_dir):
            if codename not in listed:
                failures.append(
                    f"{device_dir}: {codename}: the tree has no README row"
                )

    for row in rows:
        line = row["_line"]
        codename = row["Codename"].strip("`")
        device = row["Device"]
        service = row.get("Vendor face service", "")
        evidence_device = devices.get(codename)

        if evidence_device is None:
            failures.append(
                f"{readme}:{line}: {codename}: no evidence; refresh the audit"
            )
            continue

        evidence_models = evidence_device.get("models", [])
        if not any(model_matches(device, model) for model in evidence_models):
            failures.append(
                f"{readme}:{line}: {codename}: README model {device!r} "
                f"does not match dump models {evidence_models!r} "
                f"({evidence_device['branch']})"
            )

        expected_aidl = AIDL_RE.search(service)
        if expected_aidl:
            expected = int(expected_aidl.group(1))
            actual = evidence_device.get("aidl")
            if actual != expected:
                failures.append(
                    f"{readme}:{line}: {codename}: README says AIDL {expected}, "
                    f"dump says {actual} ({evidence_device['branch']})"
                )
        elif SERVICE_RE.search(service):
            failures.append(
                f"{readme}:{line}: {codename}: README declares a face-isv "
                "service but no (AIDL N) label"
            )

        failures.extend(
            service_failures(
                readme,
                line,
                codename,
                service,
                services_by_dump.get(codename, []),
            )
        )

        if codename not in libraries_by_dump:
            failures.append(
                f"{readme}:{line}: {codename}: no engine library evidence; "
                "refresh the audit"
            )
        else:
            failures.extend(
                library_failures(
                    readme,
                    line,
                    codename,
                    row.get("Engine libraries", ""),
                    libraries_by_dump[codename],
                )
            )

    return failures


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--refresh",
        action="store_true",
        help="re-fetch the dumps and rewrite the evidence file before auditing",
    )
    parser.add_argument(
        "--readme", type=Path, default=DEFAULT_README, help="README to audit"
    )
    parser.add_argument(
        "--evidence",
        type=Path,
        default=DEFAULT_EVIDENCE,
        help="checked-in dump evidence JSON",
    )
    parser.add_argument(
        "--dump-root",
        default=DEFAULT_DUMP_ROOT,
        help="tadiphone Motorola dump root",
    )
    parser.add_argument(
        "--devices",
        type=Path,
        default=DEFAULT_DEVICES,
        help="device tree directory every codename of which needs a README row",
    )
    parser.add_argument(
        "--timeout", type=float, default=30.0, help="per-request timeout in seconds"
    )
    return parser.parse_args()


def main() -> int:
    args = parse_args()
    readme = args.readme.resolve()
    evidence = args.evidence.resolve()

    try:
        if args.refresh:
            refresh_evidence(readme, evidence, args.dump_root, args.timeout)
        failures = audit(readme, evidence, args.devices.resolve())
    except (AuditError, json.JSONDecodeError) as error:
        print(f"face README audit: {error}", file=sys.stderr)
        return 1

    if failures:
        print("face README audit failed:", file=sys.stderr)
        for failure in failures:
            print(f"  {failure}", file=sys.stderr)
        return 1

    rows = len(readme_rows(readme.read_text()))
    print(f"face README audit: {rows} rows match the dump evidence")
    return 0


if __name__ == "__main__":
    sys.exit(main())
