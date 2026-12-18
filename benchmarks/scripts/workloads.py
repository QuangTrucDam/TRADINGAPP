"""Public workload names and reproducible pipeline configurations."""
from typing import NamedTuple


class Plan(NamedTuple):
    mode: str = "equity"
    model: str = "fixed"
    rate: int = 5000
    warm_ms: int = 1000
    measure_ms: int = 5000
    segment_bytes: int = 67108864
    control: bool = False

    def command(self, seed):
        return ("pipeline_control" if self.control else "pipeline_bench",
                self.mode, self.model, self.rate, self.warm_ms, self.measure_ms,
                seed, self.segment_bytes)


CATEGORIES = {
    "marketdata": ("processing", "classification", "containers", "order-book"),
    "analytics": ("microstructure",),
    "execution": ("orders", "accounting", "lookup"),
    "pipeline": ("equity", "crypto", "control", "burst", "crypto-burst", "variable",
                 "recovery", "throughput", "mixed", "depth-burst"),
    "storage": ("archive", "depth-replay", "rotation", "slow-writer", "historical"),
    "gui": ("render",),
    "memory": ("allocations", "layout"),
}

PLANS = {
    "equity": Plan(),
    "crypto": Plan("crypto"),
    "control": Plan(control=True),
    "burst": Plan("equity", "burst", 1000, 200, 2050),
    "crypto-burst": Plan("crypto", "burst"),
    "variable": Plan("equity", "variable", 1000, 200, 2050),
    "recovery": Plan("equity", "recovery", 1000, 200, 2050),
    "throughput": Plan("equity", "max", 100000, 0, 300),
    "rotation": Plan(rate=1500, warm_ms=200, measure_ms=1200, segment_bytes=32768),
    "slow-writer": Plan("slow", "fixed", 5000, 0, 3000),
}


def command(name, size, seed):
    if name in PLANS:
        plan = PLANS[name]
        if size == "quick":
            # Keep two sealed bars and a post-spike interval for recovery.
            rate, warm, duration = {
                "max": (100000, 0, 6),
                "recovery": (1000, 100, 1500),
            }.get(plan.model, (1000, 100, 700))
            if name == "slow-writer":
                rate, warm, duration = 5000, 0, 160
            plan = plan._replace(rate=rate, warm_ms=warm, measure_ms=duration)
        return plan.command(seed)
    if name == "mixed":
        program = "pipeline_control"
    elif name in ("containers", "order-book", "depth-replay", "depth-burst", "render"):
        program = "depth_bench"
    else:
        program = "component_bench"
    return program, name, seed, size


def presets(rate):
    """Fixed plans use their own durations, independent of quick/full scaling."""
    def sweep(rates):
        return [Plan(rate=r, warm_ms=100, measure_ms=max(500, 530000 // r)) for r in rates]

    matrix = Plan(rate=1500, warm_ms=200, measure_ms=1200)
    return {
        "sweep": sweep([100, 1000, 5000, 10000, 25000, 50000, 100000]),
        "fixed": sweep([100, 1000, 1500, 2000, *range(3000, 10001, 1000), 25000, 50000, 100000]),
        "refine": [Plan(rate=r, warm_ms=200, measure_ms=1000) for r in (1500, 2000, 2500, 3500)],
        "boundary": [Plan(rate=r, warm_ms=200, measure_ms=800) for r in (3000, 4000, 4500, 5500, 6500)],
        "steady": [Plan(rate=2000, warm_ms=2000, measure_ms=8000)],
        "matrix": [matrix._replace(mode=m) for m in ("core", "record", "telemetry", "publish", "equity")]
                  + [matrix._replace(control=True), PLANS["rotation"]],
        "load": [PLANS[n] for n in ("burst", "variable", "recovery", "throughput", "slow-writer")],
        "telemetry": [Plan(m, "fixed", 25000, 500, 4500) for m in ("telemetry", "publish")],
        "pulses": [Plan("equity", "pulse" + m, rate, 500, 3000) for m in ("125", "150", "2", "5")],
        "soak": [Plan(rate=1200, warm_ms=5000, measure_ms=180000)],
        "rolling": [Plan("telemetry", "fixed", 25000, 500, 12000)],
        "sustained": [Plan(rate=rate, warm_ms=5000, measure_ms=30000)],
        "providers": [Plan(m, "fixed", 5000, 5000, 30000) for _ in range(3) for m in ("equity", "crypto")],
        "recording": [Plan(), Plan("record"), Plan("crypto", rate=1000), Plan("crypto")]
                     + [PLANS["crypto-burst"]] * 3,
        "crypto-overload": [Plan("crypto", "max", 100000, 0, 300)],
    }
