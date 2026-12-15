from .money import fmt


def invoice_lines(order):
    """One dict per order line: sku, name, qty, gross, discount, net, tax, total (cents)."""
    rows = []
    for line in order.lines:
        rows.append({"sku": line.product.sku, "name": line.product.name, "qty": line.qty, **order.line_figures(line)})
    return rows


def render_invoice(order):
    out = [f"Invoice for {order.customer}"]
    for r in invoice_lines(order):
        out.append(f"{r['qty']:>3} x {r['name']:<20} {fmt(r['total']):>10}")
    t = order.totals()
    out.append(f"{'Total':<26} {fmt(t['total']):>10}")
    return "\n".join(out)
