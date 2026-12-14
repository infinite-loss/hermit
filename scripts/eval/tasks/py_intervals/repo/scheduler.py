from intervals import merge


def free_slots(busy, day_start, day_end):
    """Gaps between busy intervals within [day_start, day_end]."""
    free = []
    cursor = day_start
    for start, end in merge(busy):
        if start > cursor:
            free.append((cursor, min(start, day_end)))
        cursor = max(cursor, end)
    if cursor < day_end:
        free.append((cursor, day_end))
    return free
