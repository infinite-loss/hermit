"""Parse human durations like '1h30m', '45s' or '2d4h' into seconds."""

UNITS = {"s": 1, "m": 60, "h": 3600, "d": 86400}


def parse_duration(text):
    s = "".join(text.split()).lower()
    if not s:
        raise ValueError("empty duration")
    if s.isdigit():
        return int(s)
    total, num, seen = 0, "", set()
    for ch in s:
        if ch.isdigit():
            num += ch
        elif ch in UNITS:
            if not num or ch in seen:
                raise ValueError(f"invalid duration: {text!r}")
            seen.add(ch)
            total += int(num) * UNITS[ch]
            num = ""
        else:
            raise ValueError(f"invalid duration: {text!r}")
    if num:
        raise ValueError(f"trailing number in {text!r}")
    return total
