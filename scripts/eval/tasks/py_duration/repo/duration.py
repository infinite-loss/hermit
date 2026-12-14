"""Parse human durations like '1h30m', '45s' or '2d4h' into seconds."""

UNITS = {"s": 1, "m": 60, "h": 3600, "d": 86400}


def parse_duration(text):
    total = 0
    num = ""
    for ch in text:
        if ch.isdigit():
            num += ch
        else:
            total += int(num) * UNITS[ch]
    return total
