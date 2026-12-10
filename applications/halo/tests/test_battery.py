# /// script
# requires-python = ">=3.10,<3.14"
# dependencies = ["brilliant-ble>=3.3.0,<4"]
# ///
"""
Tests the Frame specific Lua libraries over Bluetooth.
"""

import asyncio
from brilliant_ble import BrilliantBle
from halo_device_file import connect_and_break, safe_teardown
import argparse


async def main():
    parser = argparse.ArgumentParser(
        description="Connect to a Halo/Frame device over BLE and run this test."
    )
    parser.add_argument(
        "--name",
        default=None,
        help='exact BLE device name, e.g. "Halo AB" or "Frame 4F"; defaults to the nearest device',
    )
    parser.add_argument(
        "--duration",
        type=float,
        default=30.0,
        help="seconds to run for; 0 runs until interrupted (default: 30)",
    )
    args = parser.parse_args()

    b = BrilliantBle()

    name = await connect_and_break(b, name=args.name, print_response_handler=lambda s: print(s))
    fw = await b.send_lua("print(frame.FIRMWARE_VERSION)", await_print=True)
    tag = await b.send_lua("print(frame.GIT_TAG)", await_print=True)
    batt = await b.send_lua("print(frame.battery_level())", await_print=True)
    print(f"{name} | firmware {fw} | git {tag} | battery {batt}%")
    
    
    try:
        loop = asyncio.get_running_loop()
        deadline = None if args.duration <= 0 else loop.time() + args.duration
        while deadline is None or loop.time() < deadline:
            await b.send_lua("print(frame.battery_level())")
            await b.send_lua("print(frame.battery_voltage())")
            await b.send_lua("print(frame.battery_charging())")
            await asyncio.sleep(10)
    finally:
        await safe_teardown(b)


asyncio.run(main())
