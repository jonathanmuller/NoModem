#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Estimate a receiver's location from nearby LTE cells without GPS.

1. Prepare the host computer and map

    python3 -m pip install numpy scipy
    python3 -m pip install pyserial    # only for a live scan

Download an OpenCellID tower CSV from https://opencellid.org/downloads.php.
Keep the header. A regional file usually makes the search much faster.
The script accepts .csv and .csv.gz and performs the lookup locally.
Map data from OpenCelliD (https://opencellid.org/) under CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/).

2. Collect one scan while stationary

For a board running apps/cell_scan, close other serial monitors and replace
PORT with the console device. The default scans all bands the board supports.

    python3 scripts/lte_geolocate.py --towers cell_towers.csv.gz --port PORT

Alternatively, save the console output including the JSON lines and run

    python3 scripts/lte_geolocate.py --towers country.csv --scan scan.log

Other receivers can provide one JSON object per line via --scan or stdin.
These synthetic examples illustrate the input formats for a decoded cell,
a physical cell ID (PCI) on a known channel, and a locally tracked signal.

    {"plmn":["001-01"],"tac":1,"cell_id":1,"signal_db":-50}
    {"pci":2,"mhz":2140.0,"signal_db":-60}
    {"track":"a","x_m":0,"y_m":0,"signal_db":-55}

Use the same signal metric throughout a scan. A PCI needs the map's "unit"
column. For strength alone, supply a small candidate map and give each
transmitter a distinct track label that stays the same across stops.

3. Optionally add motion from odometry

For a short route, tag every reading with the receiver's x_m and y_m in
metres in one local frame. Give all readings at a stop the same coordinates.
List stops in time order. The script estimates the last stop's location and
the rotation of the local x-axis counterclockwise from east. Without motion,
it only estimates position. Untagged readings all belong to one stop.

4. Interpret the JSON output

    relative_signal_registration  Position fitted to the station layout
    coarse_cell                   One mapped cell's location
    coarse_centroid               Signal-weighted centre of mapped cells
    no_fix                        Insufficient or ambiguous evidence

A fit needs at least four distinct sites at one stop. Three can suffice
with odometry. Similar transmit powers and a shared path-loss exponent are
assumptions. Buildings, antenna patterns and inaccurate map points can cause
large errors. A lower score_db means a closer signal fit. It cannot tell
you the position error in metres.
Exit codes are 0 for an estimate, 1 for no fix and 2 for input errors.

Privacy matters even without GPS. Keep scan logs and result JSON private.
The script prints coordinates and tower_rows to stdout. Someone with the
same export can identify the cells from those row numbers alone.
"""

import argparse
import csv
import gzip
import itertools
import json
import math
import re
import sys
import time
from collections import defaultdict
from dataclasses import dataclass
from statistics import median

import numpy as np
from scipy.optimize import least_squares
from scipy.spatial import cKDTree


EARTH_M = 6371008.8
ANSI = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")


class NoFix(Exception):
    """The available measurements do not support a unique location."""


# Step 1. Keep the serial protocol separate from the positioning code.
# A different receiver can bypass this function and feed read_scan() directly.
# For the console protocol see apps/lab_shell.c and apps/cell_scan/main/scan.c.
def live_scan(port, baud, band, timeout):
    """Ask the NoModem console for one scan. Do not send keys while it runs."""
    try:
        import serial
    except ImportError:
        raise ValueError("live scans require pyserial (python3 -m pip install pyserial)") from None

    def reply(seconds):
        # A scan can be quiet for a long time. The prompt marks completion
        # and may arrive split across USB reads without a trailing newline.
        deadline = time.monotonic() + seconds
        data = bytearray()
        while time.monotonic() < deadline:
            data.extend(device.read(device.in_waiting or 1))
            if data.rstrip().endswith(b"lte>"):
                return data.decode("utf-8", "replace")
        raise TimeoutError("no lte> prompt, check the cell_scan console, baud rate and timeout")

    device = serial.Serial(baudrate=baud, timeout=0.25, write_timeout=2)
    device.port = port
    device.dtr = device.rts = False  # request inactive control lines before opening
    with device:
        device.reset_input_buffer()
        device.write(b"\x03")  # cancel a partial command and get a fresh prompt
        reply(10)
        # Let the firmware select its supported frequencies. Sending another
        # character (even a progress probe) can stop the scan prematurely.
        command = "scan" if band is None else f"scan {band}"
        device.write((command + "\r").encode("ascii"))
        output = reply(timeout)
        if "scan: " not in output or "not available" in output or "not an FDD band" in output:
            raise NoFix("scan failed, check the cell_scan firmware and supported bands")
        return output.splitlines()


# Step 2. Identify observations before looking at any map coordinates.
# Use the strongest identity the receiver has. The three key types below
# carry different information and must not be treated as interchangeable.
@dataclass(frozen=True)
class Cell:
    """A hashable observation key shared across readings and receiver stops."""

    # A shared cell may advertise several public land mobile networks (PLMNs).
    # They give alternative lookup keys for one signal, never several votes.
    identities: tuple = ()
    pci: int = None
    mhz: float = None
    track: str = ""


def physical_key(row):
    """Group a PCI and its channel over a short route where reuse is unlikely."""
    # LTE has just 504 PCI values. Even PCI plus frequency can repeat in
    # another area. The spatial match below must resolve the map ambiguity.
    pci = row["pci"]
    if type(pci) is not int or not 0 <= pci <= 503:
        raise ValueError
    mhz = float(row["mhz"]) if "mhz" in row else None
    if mhz is not None and not (math.isfinite(mhz) and mhz > 0):
        raise ValueError
    return Cell(pci=pci, mhz=mhz)


def cell_key(row):
    """Prefer a decoded network identity, then a PCI, then a caller's label."""
    # System Information Block 1 (SIB1) gives the tracking area code (TAC),
    # 28-bit E-UTRAN cell identity (ECI) and PLMNs. Keep the entire ECI so
    # sectors on one base station can still match different CSV records.
    # Reject malformed full identities instead of silently trusting a PCI.
    if "cell_id" in row:
        tac, eci = row["tac"], row["cell_id"]
        if not (type(tac) is int and 0 <= tac < 2**16 and type(eci) is int and 0 <= eci < 2**28):
            raise ValueError
        networks = row["plmn"]
        if isinstance(networks, str):
            networks = [networks]
        ids = set()
        for network in networks:
            # The country code (MCC) has three digits. The network code
            # (MNC) has two or three. Parse them separately before converting
            # to the numeric representation used by the tower export.
            match = re.fullmatch(r"([0-9]{3})[-/]([0-9]{2,3})", network)
            if not match:
                raise ValueError
            ids.add((int(match[1]), int(match[2]), tac, eci))
        if not ids:
            raise ValueError
        return Cell(tuple(sorted(ids)))
    if "pci" in row:
        # The current scanner attempts SIB1 on 10 MHz, two-port cells.
        # Other detected cells often have only PCI and frequency available.
        return physical_key(row)
    if "track" in row and row["track"] is not None and str(row["track"]):
        return Cell(track=str(row["track"]))
    raise ValueError


def read_scan(lines):
    """Return scans[cell][(x_m, y_m)] in dB and the last valid receiver stop."""
    readings = []
    decoded = defaultdict(set)
    last = None
    for number, line in enumerate(lines, 1):
        # scan_print() emits a human-readable table followed by one JSON
        # record per cell. Parsing only the latter avoids counting it twice.
        line = ANSI.sub("", line).strip()
        if "JSON {" in line:
            line = line.partition("JSON ")[2]
        elif not line.startswith("{"):
            continue
        try:
            row = json.loads(line)
            if not isinstance(row, dict) or row.get("radio", "LTE") != "LTE":
                continue
            # The origin is arbitrary. Require both components if either is
            # supplied so a missing coordinate cannot fabricate motion.
            xy = (float(row["x_m"]), float(row["y_m"])) if "x_m" in row or "y_m" in row else (0., 0.)
            # NoModem measures relative primary synchronisation signal (PSS)
            # power. Keep it in dB. The receiver's absolute gain is unknown.
            db = float(row["signal_db"])
            if not all(map(math.isfinite, (*xy, db))):
                raise ValueError
            cell = cell_key(row)
            if cell.identities and "pci" in row and "mhz" in row:
                decoded[physical_key(row)].add(cell)
            readings.append((cell, xy, db))
            last = xy
        except (ValueError, KeyError, TypeError, OverflowError):
            print(f"Skipping invalid scan record on line {number}", file=sys.stderr)
    if not readings:
        raise NoFix("no usable LTE readings, supply signal_db with identity, PCI or a local track label")
    # Look back across the route because SIB1 may decode at just one stop.
    # Link a partial reading to a full ID only on the same MHz and only if
    # all decodes on that (PCI, MHz) agree. Reuse can still occur on long trips.
    links = {key: next(iter(ids)) for key, ids in decoded.items() if len(ids) == 1}
    samples = defaultdict(lambda: defaultdict(list))
    for cell, xy, db in readings:
        samples[links.get(cell, cell)][xy].append(db)
    # Give each cell one value per stop. The median resists short fades and
    # prevents a long recording of one cell from dominating the fit.
    return {cell: {p: median(v) for p, v in stops.items()} for cell, stops in samples.items()}, last


# Step 3. Turn each observation into a set of possible map locations.
def load_map(path, cells, mcc):
    """Stream the CSV and return candidates[cell][(latitude, longitude)] = line number."""
    # Build small lookup tables from the scan so a world file can be read
    # one row at a time. An arbitrary track label only links observations.
    # Every LTE row is a candidate for it, so use a small map for such tracks.
    exact, physical, anonymous = defaultdict(list), defaultdict(list), []
    for cell in cells:
        if cell.identities:
            for identity in cell.identities:
                exact[identity].append(cell)
        elif cell.pci is not None:
            physical[cell.pci].append(cell)
        else:
            anonymous.append(cell)

    candidates = defaultdict(dict)
    opener = gzip.open if str(path).lower().endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8-sig", newline="") as stream:
        reader = csv.reader(stream)
        columns = [s.strip().lower() for s in next(reader, [])]
        # OpenCellID calls the MNC "net", the LTE TAC "area", the ECI "cell"
        # and the PCI "unit". Read coordinates by name since lon precedes lat
        # in a standard export. The map supplies positions. Signal measurements
        # come from the receiver, so the CSV averageSignal field is unused.
        try:
            radio, country, net, area, cid, lat, lon = (
                columns.index(name) for name in "radio mcc net area cell lat lon".split())
        except ValueError:
            raise ValueError("expected an OpenCellID CSV header (radio,mcc,net,area,cell,lon,lat)") from None
        unit = columns.index("unit") if "unit" in columns else None
        count = 0
        for row in reader:
            try:
                if row[radio].upper() != "LTE" or (mcc is not None and int(row[country]) != mcc):
                    continue
                matches = anonymous.copy()
                # Full identities must agree on all four fields. With only
                # PCI, retain all possible matches. The standard export has
                # no carrier frequency to distinguish cells sharing that PCI.
                if exact:
                    key = (int(row[country]), int(row[net]), int(row[area]), int(row[cid]))
                    matches.extend(exact.get(key, ()))
                if physical and unit is not None and row[unit].isdigit():
                    matches.extend(physical.get(int(row[unit]), ()))
                if not matches:
                    continue
                point = float(row[lat]), float(row[lon])
                if not (-90 <= point[0] <= 90 and -180 <= point[1] <= 180):
                    continue
            except (ValueError, IndexError):
                continue
            for cell in matches:
                # Duplicate map rows at the same point add no new geometry.
                # Retain the first source line so users can inspect the match.
                if point not in candidates[cell]:
                    candidates[cell][point] = reader.line_num
                    count += 1
            if count > 250000:
                if not exact or not (physical or anonymous):
                    raise NoFix("too many candidate cells, use a regional export or --mcc")
                # Do not lose decoded identities near the end of a world export
                # just because popular PCIs exhausted the candidate budget.
                print("Too many weak candidates, using only full IDs. Try a regional export.", file=sys.stderr)
                physical.clear()
                anonymous.clear()
                for cell in list(candidates):
                    if not cell.identities:
                        count -= len(candidates.pop(cell))
    if not candidates:
        raise NoFix("no LTE matches, check map coverage and the unit (PCI) column for scans without SIB1")
    return candidates


def earth(points):
    """Earth-centred metres keep neighbourhood searches valid at the date line."""
    # On a sphere, nearby stations on opposite sides of the longitude wrap
    # have a short 3D chord. A search on raw degrees would put them far apart.
    lat, lon = np.radians(list(points)).T
    return EARTH_M * np.column_stack((np.cos(lat) * np.cos(lon), np.cos(lat) * np.sin(lon), np.sin(lat)))


# Step 4. Data association. Each proposed layout fixes one correspondence
# per included cell. Step 5 tests the whole layout against the measurements.
def layouts(candidates, span, limit):
    """Prefer a full ID as anchor, then the cell with the fewest map candidates."""
    cells = sorted(candidates, key=lambda c: (not c.identities, len(candidates[c])))
    if len(cells) < 3:
        return []
    anchor = cells[0]
    # Try each possible position of the anchor. The trees find candidate
    # stations within span metres of that position without a GPS seed.
    # span limits the search area. It is not a measured radio range.
    trees = {c: cKDTree(earth(candidates[c])) for c in cells[1:]}
    points = {c: list(candidates[c]) for c in cells}
    proposals = []
    for point, xyz in zip(points[anchor], earth(points[anchor])):
        nearby = {anchor: [point]}
        for cell, tree in trees.items():
            indices = tree.query_ball_point(xyz, span)
            if indices:
                nearby[cell] = [points[cell][i] for i in indices]
            elif cell.identities:
                break  # never discard a decoded identity in favour of a PCI
        else:
            # The loop reaches here only if every full ID with a map hit has
            # a nearby candidate. A PCI with no nearby match can be missing
            # from the export, so it need not rule out the whole neighbourhood.
            if len(nearby) < 3:
                continue
            # Candidate counts multiply. Bound both the raw combinations
            # and the one-to-one assignments sent to the numerical solver.
            # Stopping with a warning avoids bias towards the first CSV rows.
            if math.prod(map(len, nearby.values())) > 100000:
                raise NoFix("too many possible assignments, narrow the map or search span")
            for combo in itertools.product(*nearby.values()):
                pairs = dict(zip(nearby, combo))
                rows = {candidates[c][p] for c, p in pairs.items()}
                if len(rows) != len(pairs):  # one map record cannot explain two cells
                    continue
                proposals.append(pairs)
                if len(proposals) > limit:
                    raise NoFix("too many layouts, narrow the map or search span, or raise --max-layouts")
    # Compare layouts explaining the most observations, even if the map has holes.
    support = max(map(len, proposals), default=0)
    return [p for p in proposals if len(p) == support]


# Step 5. Register receiver stops against fixed base stations. This is a
# pose fit for one proposed assignment. Only odometry supplies relative
# motion. Signal strength by itself supplies neither bearing nor heading.
def register(pairs, scans, last, exponent, span):
    """Fit the receiver translation and (with odometry) rotation for one layout."""
    # If multiple sectors have exactly the same map coordinates, keep the
    # strongest at each stop. They provide only one geometric constraint.
    readings = {}
    sites = list(dict.fromkeys(pairs.values()))
    for cell, point in pairs.items():
        for pose, db in scans[cell].items():
            key = sites.index(point), pose
            readings[key] = max(db, readings.get(key, -math.inf))
    site, poses = zip(*readings)
    stops, stop, counts = np.unique(poses, axis=0, return_inverse=True, return_counts=True)
    stop = stop.ravel()
    moving = len(stops) > 1
    dimensions = 3 if moving else 2
    # Each stop costs one unknown common gain. With N sites at one stop,
    # only N-1 independent differences constrain two position coordinates.
    # Requiring a spare constraint to check fit quality gives N >= 4.
    # Multiple stops add observations and one more parameter, the rotation.
    if len(sites) < 3 or len(readings) - len(stops) <= dimensions:
        return
    if not moving and tuple(stops[0]) != last:
        return

    # Build a local east/north tangent plane at the mean station direction.
    # In this small area, map points and odometry now share metre units.
    xyz = earth(sites)
    center = xyz.mean(axis=0)
    up = center / np.linalg.norm(center)
    lon = math.atan2(up[1], up[0])
    east = np.array([-math.sin(lon), math.cos(lon), 0.])
    axes = np.stack((east, np.cross(up, east)))
    towers = xyz @ axes.T
    # The singular values measure spread along the two principal directions.
    # Nearly collinear stations can yield mirror solutions across their line.
    major, minor = np.linalg.svd(towers, compute_uv=False)
    if minor < 0.02 * major or major < 1:
        return  # nearly collinear or coincident landmarks

    # One row per (site, stop) reading. Shifting the last stop to the local
    # origin makes the fitted translation its position in the map plane.
    targets = towers[list(site)]
    local = stops[stop] - last
    signal = np.array(list(readings.values()))

    def offsets(angle):
        c, s = math.cos(angle), math.sin(angle)
        return local @ np.array([[c, s], [-s, c]])

    def residual(params):
        # For site i and stop j, the log-distance model in dB is
        #   distance_ij = ||R(angle) * local_j + translation - tower_i||
        #   signal_ij   = gain_j - 10 * exponent * log10(distance_ij / 1 m)
        # At a good pose each tower predicts a similar gain for that stop.
        # Subtract its mean so a board reporting every signal 8 dB higher
        # gives the same residuals. Unequal transmit powers, band-dependent
        # gain and shadowing can still bias the result. The 1 m floor keeps
        # the logarithm finite when a trial point lands on a station.
        antenna = params[:2] + (offsets(params[2]) if moving else local)
        distance = np.linalg.norm(antenna - targets, axis=1)
        gain = signal + 10 * exponent * np.log10(np.maximum(distance, 1.))
        return gain - (np.bincount(stop, gain) / counts)[stop]

    # Several initial poses help expose competing local minima. For motion
    # start at eight headings, each with the route centred near the towers.
    if moving:
        starts = [np.r_[-offsets(a).mean(axis=0), a] for a in np.arange(8) * math.pi / 4]
    else:
        # With one stop, let r_i be d_i^2 divided by the largest d^2.
        # Signal differences determine r_i under the model, while the
        # scale k is unknown. Expand ||t - tower_i||^2 = k * r_i and
        # subtract the mean equation to cancel ||t||^2. The resulting
        # linear solve for (east, north, k) gives a starting position.
        ratios = 10 ** ((signal.min() - signal) / (5 * exponent))
        radii2 = (targets ** 2).sum(axis=1)
        design = np.column_stack((2 * targets, ratios - ratios.mean()))
        seed = np.linalg.lstsq(design, radii2 - radii2.mean(), rcond=None)[0][:2]
        strongest = targets[signal.argmax()]
        starts = [seed, np.zeros(2), strongest * 0.8, strongest * 2]
    for start in starts:
        # The soft L1 loss reduces the influence of large residuals. The
        # 3 dB transition is a tuning choice shared across receivers.
        fit = least_squares(residual, start, loss="soft_l1", f_scale=3., x_scale="jac", max_nfev=100)
        if not fit.success or np.linalg.norm(fit.x[:2]) > span:
            continue
        # Check that moving each parameter changes the predictions in a
        # distinguishable way. Normalise columns before comparing metres
        # and radians. A poorly constrained solution can have a tiny cost.
        scales = np.linalg.norm(fit.jac, axis=0)
        if np.any(scales < 1e-8) or np.linalg.cond(fit.jac / scales) > 100:
            continue
        # Convert the robust cost to a per-reading score in dB, then lift
        # the east/north translation back into Earth-centred coordinates.
        score = math.sqrt(2 * fit.cost / len(signal))
        position = EARTH_M * up + fit.x[:2] @ axes
        angle = math.degrees(fit.x[2]) % 360 if moving else None
        yield score, position, angle


# Step 6. Compare the assignments and their fitted poses before reporting a fix.
def locate(scans, last, candidates, exponent, span, limit):
    """Require a distinct best match. Fall back only to unambiguous full IDs."""
    def result(method, position, pairs, **details):
        # Convert the direction from Earth's centre to latitude and longitude.
        # tower_rows follows first-seen cell order after grouping repeats.
        # The CSV header is line 1. A null means that cell was unused.
        x, y, z = position
        return dict(method=method, latitude=math.degrees(math.atan2(z, math.hypot(x, y))),
                    longitude=math.degrees(math.atan2(y, x)), sites=len(set(pairs.values())),
                    tower_rows=[candidates[c][pairs[c]] if c in pairs else None for c in scans], **details)

    try:
        fits = []
        for pairs in layouts(candidates, span, limit):
            for score, position, angle in register(pairs, scans, last, exponent, span):
                fits.append((score, position, angle, pairs))
        if not fits:
            raise NoFix("insufficient independent signals or station geometry")
        fits.sort(key=lambda f: f[0])
        score, position, angle, pairs = fits[0]
        # Reject a poor fit above 6 dB. Within 1 dB of the best score, a
        # different assignment or a pose over 100 m or 20 degrees away is
        # ambiguous. These are heuristics, not confidence bounds.
        if score > 6:
            raise NoFix("signals do not fit the map")
        for other, xyz, heading, assignment in fits[1:]:
            if other > score + 1:
                break
            if (assignment != pairs or np.linalg.norm(xyz - position) > 100
                    or (angle is not None and abs(math.remainder(heading - angle, 360)) > 20)):
                raise NoFix("ambiguous station layouts or receiver poses")
        fix = result("relative_signal_registration", position, pairs, score_db=round(score, 3))
        if angle is not None:
            fix["rotation_deg_ccw_from_east"] = angle
        return fix
    except NoFix as error:
        # An ambiguous PCI should not spoil a usable fit from decoded cells.
        known = {c: opts for c, opts in candidates.items() if c.identities}
        if 3 <= len(known) < len(candidates):
            fix = locate(scans, last, known, exponent, span, limit)
            fix.setdefault("warning", f"using full IDs only, {error}")
            return fix
        # With too few decoded sites the scan can still give a coarse area.
        ids = {c: next(iter(opts)) for c, opts in candidates.items()
               if c.identities and len(opts) == 1 and last in scans[c]}
        if not ids:
            raise
        powers = {}
        for c, point in ids.items():
            powers[point] = max(scans[c][last], powers.get(point, -math.inf))
        xyz = earth(powers)
        if np.max(np.linalg.norm(xyz - xyz[0], axis=1)) > span:
            raise NoFix("decoded cells are too far apart for one scan") from None
        db = np.array(list(powers.values()))
        # Under the same path-loss model these weights are proportional
        # to inverse distance. Subtract the strongest signal to keep the
        # largest weight at one. This fallback estimates a coverage area.
        weights = 10 ** ((db - db.max()) / (10 * exponent))
        center = np.average(xyz, axis=0, weights=weights)
        return result("coarse_cell" if len(powers) == 1 else "coarse_centroid", center, ids,
                      warning=str(error))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--towers", required=True, help="OpenCellID CSV or CSV.gz with header")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--scan", default="-", help="console log or JSON lines, default stdin")
    source.add_argument("--port", help="cell_scan serial port, e.g. /dev/ttyACM0 or COM5")
    parser.add_argument("--baud", type=int, default=115200, help="console baud rate (default 115200)")
    parser.add_argument("--band", type=int, help="scan just this LTE band (default all supported bands)")
    parser.add_argument("--timeout", type=int, default=1200, help="live scan timeout in seconds (default 1200)")
    parser.add_argument("--mcc", type=int, help="optionally restrict map candidates to a country code")
    parser.add_argument("--span-km", type=float, default=40, help="search radius around an anchor cell (default 40)")
    parser.add_argument("--path-loss", type=float, default=3, help="path-loss exponent (default 3)")
    parser.add_argument("--max-layouts", type=int, default=256, help="limit on associations to test (default 256)")
    args = parser.parse_args()
    if args.band is not None and (not args.port or args.band < 1):
        parser.error("--band requires a live --port and a positive band number")
    if not all(math.isfinite(x) and x > 0 for x in
               (args.path_loss, args.span_km, args.max_layouts, args.baud, args.timeout)):
        parser.error("path loss, span, layout limit, baud and timeout must be positive and finite")
    try:
        if args.port:
            scans, last = read_scan(live_scan(args.port, args.baud, args.band, args.timeout))
        elif args.scan == "-":
            scans, last = read_scan(sys.stdin)
        else:
            with open(args.scan, encoding="utf-8-sig", errors="replace") as stream:
                scans, last = read_scan(stream)
        candidates = load_map(args.towers, scans, args.mcc)
        fix = locate(scans, last, candidates, args.path_loss, args.span_km * 1000, args.max_layouts)
        print(json.dumps(fix, allow_nan=False))
    except NoFix as error:
        print(json.dumps({"method": "no_fix", "reason": str(error)}))
        return 1
    except (OSError, EOFError, ValueError, csv.Error) as error:
        parser.error(str(error))
    return 0


if __name__ == "__main__":
    sys.exit(main())
