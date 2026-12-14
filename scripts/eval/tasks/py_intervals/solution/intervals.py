"""Closed integer intervals as (start, end) tuples."""


def merge(intervals):
    items = [tuple(i) for i in intervals]
    for start, end in items:
        if start > end:
            raise ValueError(f"invalid interval {(start, end)}")
    out = []
    for start, end in sorted(items):
        if out and start <= out[-1][1]:
            out[-1] = (out[-1][0], max(out[-1][1], end))
        else:
            out.append((start, end))
    return out


def insert(intervals, new):
    return merge(list(intervals) + [new])


def total_length(intervals):
    return sum(end - start for start, end in merge(intervals))
