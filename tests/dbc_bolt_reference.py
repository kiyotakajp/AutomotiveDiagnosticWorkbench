"""Optional, independent Bolt EUV oracle. See docs/dbc-decoding.md."""

import argparse
from collections import Counter
import hashlib
import math
from pathlib import Path

import cantools


DBC_SHA256 = "7087641652d31d98c5b97a34fb0910fe23bb9294353a42be069daf8d61d62c30"
LOG_SHA256 = "591d91db0322fc66946b52b1d9e2d0b44f8f894cf3d5dafc1e1801a8d6b9dcaa"

# name, first byte offset, signed, scaling factor, unit, DLC, count, first raw and physical
SIGNALS = {
    0x1E5: ("SteeringWheelAngle", 1, True, 0.0625, "deg", 8, 5999, -7, -0.4375),
    0x348: ("FLWheelSpd", 0, False, 0.0311, "km/h", 5, 1200, 525, 16.3275),
    0x34A: ("RLWheelSpd", 0, False, 0.0311, "km/h", 5, 1200, 522, 16.2342),
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(profile, capture):
    require(cantools.__version__ == "41.0.2", "Use cantools==41.0.2")
    require(hashlib.sha256(profile.read_bytes()).hexdigest() == DBC_SHA256, "Wrong GM DBC")
    require(hashlib.sha256(capture.read_bytes()).hexdigest() == LOG_SHA256, "Wrong Bolt fragment")
    database = cantools.database.load_file(profile, strict=True)
    counts = Counter()
    with capture.open(encoding="ascii") as source:
        for row, line in enumerate(source, 1):
            _, channel, packet = line.split()
            identifier, hex_payload = packet.split("#")
            can_id = int(identifier, 16)
            payload = bytes.fromhex(hex_payload)
            name, byte, signed, factor, unit, dlc, _, first_raw, first_value = SIGNALS[can_id]
            require(channel == "can0" and len(payload) == dlc, f"Wrong bus or DLC at row {row}")

            message = database.get_message_by_frame_id(can_id)
            require(not message.is_extended_frame and message.get_signal_by_name(name).unit == unit,
                    f"Wrong ID format or unit at row {row}")
            raw = message.decode(payload, decode_choices=False, scaling=False)[name]
            scaled = message.decode(payload, decode_choices=False, scaling=True)[name]
            manual = int.from_bytes(payload[byte:byte + 2], "big", signed=signed)
            require(raw == manual and math.isclose(scaled, manual * factor, rel_tol=0, abs_tol=1e-10),
                    f"Raw or physical mismatch at row {row} ({name})")
            if counts[can_id] == 0:
                require(raw == first_raw and math.isclose(scaled, first_value, rel_tol=0, abs_tol=1e-10),
                        f"First control point mismatch at row {row} ({name})")
                print(f"{name}: {raw} -> {scaled:g} {unit}")
            counts[can_id] += 1
    require(counts == {can_id: signal[6] for can_id, signal in SIGNALS.items()}, "Frame counts differ")
    print(f"cantools {cantools.__version__}: {sum(counts.values())} frames match manual byte extraction")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("profile", type=Path)
    parser.add_argument("capture", type=Path)
    args = parser.parse_args()
    verify(args.profile, args.capture)
