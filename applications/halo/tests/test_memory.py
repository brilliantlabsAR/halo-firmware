# /// script
# requires-python = ">=3.10,<3.14"
# dependencies = ["brilliant-ble>=3.3.0,<4"]
# ///
"""
Tests frame.memory() over Bluetooth: field shape, the invariants between the
fields, and that the numbers track a large Lua allocation and its release.
"""

import argparse
import asyncio
import sys
import time

from brilliant_ble import BrilliantBle
from halo_device_file import _Fenced, safe_teardown

# One line on purpose: a newline ends a REPL command. Flattens frame.memory()
# into "key=value" pairs so a single fenced reply carries every field.
LUA_HELPERS = (
    "function _mem() collectgarbage() local m = frame.memory() "
    "local i, t = m.regions.internal, m.regions.itcm "
    "return string.format('total=%d free=%d largest=%d peak=%d lua=%d "
    "i_total=%d i_free=%d i_largest=%d i_peak=%d "
    "t_total=%d t_free=%d t_largest=%d t_peak=%d gc=%d', "
    "m.total, m.free, m.largest, m.peak, m.lua, "
    "i.total, i.free, i.largest, i.peak, t.total, t.free, t.largest, t.peak, "
    "math.floor(collectgarbage('count') * 1024)) end"
)

BIG = 150_000


class Check:
    def __init__(self):
        self.passed = 0
        self.failed = 0

    def __call__(self, ok, what):
        if ok:
            self.passed += 1
            print(f"\033[92mPassed: {what}\033[0m")
        else:
            self.failed += 1
            print(f"\033[91mFAILED: {what}\033[0m")


async def mem(f):
    ok, value = await f.probe("return _mem()")
    if not ok:
        raise Exception(f"frame.memory() raised: {value}")
    return {k: int(v) for k, v in (kv.split("=") for kv in value.split())}


async def main():
    parser = argparse.ArgumentParser(
        description="Connect to a Halo device over BLE and run this test."
    )
    parser.add_argument(
        "--name",
        default=None,
        help='exact BLE device name, e.g. "Halo AB"; defaults to the nearest device',
    )
    args = parser.parse_args()

    b = BrilliantBle()
    await b.connect(name=args.name, print_response_handler=lambda s: None)
    check = Check()
    try:
        await b.send_break_signal()
        await b.send_lua(LUA_HELPERS)
        f = _Fenced(b)

        m = await mem(f)
        print("baseline:", m)

        check(m["total"] == m["i_total"] + m["t_total"], "total is the sum of the regions")
        check(m["free"] == m["i_free"] + m["t_free"], "free is the sum of the regions")
        check(m["largest"] == max(m["i_largest"], m["t_largest"]),
              "largest is the larger region's largest")
        for p in ("", "i_", "t_"):
            total = m[p + "total"] if p else m["total"]
            check(0 < m[p + "largest"] <= m[p + "free"] <= total,
                  f"{p or 'all '}0 < largest <= free <= total")
        check(m["peak"] >= m["total"] - m["free"], "peak >= bytes in use")
        check(m["peak"] <= m["i_peak"] + m["t_peak"], "combined peak <= sum of region peaks")
        check(abs(m["lua"] - m["gc"]) < 4096, "lua matches collectgarbage('count')")

        # A string of BIG bytes has to show up in free, lua and peak
        ok, value = await f.probe(f"_big = string.rep('x', {BIG}) return #_big")
        check(ok and value == str(BIG), f"allocate a {BIG} B string")
        held = await mem(f)
        print("holding:", held)
        check(held["free"] <= m["free"] - BIG, "free drops by at least the string")
        check(held["lua"] >= m["lua"] + BIG, "lua grows by at least the string")
        check(held["peak"] >= m["peak"], "peak never decreases")

        await f.probe("_big = nil return 0")
        after = await mem(f)
        print("released:", after)
        check(after["free"] >= m["free"] - 8192, "free recovers after release")
        check(after["largest"] >= held["largest"], "largest recovers after release")
        check(after["peak"] >= held["peak"], "peak keeps the high-water mark")

        # Cost of a call: trial-allocation searches, two per heap
        calls = 2000
        t0 = time.monotonic()
        ok, value = await f.probe(f"for _ = 1, {calls} do frame.memory() end return 'ok'",
                                  timeout=60)
        t1 = time.monotonic()
        await f.probe("return 'ok'")
        t2 = time.monotonic()
        per_call_ms = max(0.0, (t1 - t0) - (t2 - t1)) / calls * 1000
        check(ok, f"{calls} calls in a loop")
        print(f"about {per_call_ms:.2f} ms per frame.memory() call (host-timed, BLE overhead removed)")
    finally:
        await safe_teardown(b)

    print(f"\n{check.passed} passed, {check.failed} failed")
    return 1 if check.failed else 0


sys.exit(asyncio.run(main()))
