# /// script
# requires-python = ">=3.10,<3.14"
# dependencies = ["brilliant-ble>=3.3.0,<4", "lz4>=4"]
# ///
import asyncio
import struct
from brilliant_ble import BrilliantBle
from halo_device_file import connect_and_break, preserve_main_lua
import argparse
import lz4.block


def lz4_frame(blocks):
    """Hand-build an LZ4 frame with one compressed block per entry.

    frame.compression.decompress() walks the block list itself, so the
    per-block size limit of the real frame format does not apply and small
    blocks let a multi-block frame fit one BLE write.
    """
    hdr = b"\x04\x22\x4d\x18" + b"\x60" + b"\x40" + b"\x00"  # magic, FLG, BD, HC (unchecked)
    body = b""
    for blk in blocks:
        c = lz4.block.compress(blk, store_size=False)
        body += struct.pack("<I", len(c)) + c
    return hdr + body + b"\x00\x00\x00\x00"


async def main():
    parser = argparse.ArgumentParser(
        description="Connect to a Halo/Frame device over BLE and run this test."
    )
    parser.add_argument(
        "--name",
        default=None,
        help='exact BLE device name, e.g. "Halo AB" or "Frame 4F"; defaults to the nearest device',
    )
    args = parser.parse_args()


    b = BrilliantBle()

    prints = []

    def on_print(s):
        prints.append(s)
        print(s)

    name = await connect_and_break(b, name=args.name, print_response_handler=on_print)
    fw = await b.send_lua("print(frame.FIRMWARE_VERSION)", await_print=True)
    tag = await b.send_lua("print(frame.GIT_TAG)", await_print=True)
    batt = await b.send_lua("print(frame.battery_level())", await_print=True)
    print(f"{name} | firmware {fw} | git {tag} | battery {batt}%")

    # Upload the Lua script
    lua_script = """
        -- Decompression function
        function decomp_func(data)
            print(data)
        end

        -- Register the decompression function
        frame.compression.process_function(decomp_func)

        -- Function to handle the compressed data received from Bluetooth
        function ble_func(data)    
            frame.compression.decompress(data, 1024)
        end

        -- Register the Bluetooth receive callback
        frame.bluetooth.receive_callback(ble_func)

    """

    # This test has to be main.lua (the reset path runs whatever is there), so
    # keep the device's own application and put it back afterwards. Previously
    # it was overwritten and then deleted outright.
    async with preserve_main_lua(b):
        await b.upload_file_from_string(lua_script, "main.lua")
        await b.send_reset_signal()

        await asyncio.sleep(1)

        # Send the compressed data. Here the total size of the data is is pretty small,
        # but usually you would want to split the data into MTU sized chunks and stitch
        # them together on the device side before decompressing.
        compressed_data = bytearray(
            b"\x04\x22\x4d\x18\x64\x40\xa7\x6f\x00\x00\x00\xf5\x3d\x48\x65\x6c\x6c\x6f\x21\x20\x49\x20\x77\x61\x73\x20\x73\x6f\x6d\x65\x20\x63\x6f\x6d\x70\x72\x65\x73\x73\x65\x64\x20\x64\x61\x74\x61\x2e\x20\x49\x6e\x20\x74\x68\x69\x73\x20\x63\x61\x73\x65\x2c\x20\x73\x74\x72\x69\x6e\x67\x73\x20\x61\x72\x65\x6e\x27\x74\x20\x70\x61\x72\x74\x69\x63\x75\x6c\x61\x72\x6c\x79\x3b\x00\xf1\x01\x69\x62\x6c\x65\x2c\x20\x62\x75\x74\x20\x73\x70\x72\x69\x74\x65\x49\x00\xa0\x20\x77\x6f\x75\x6c\x64\x20\x62\x65\x2e\x00\x00\x00\x00\x5f\xd0\xa3\x47"
        )

        await b.send_data(compressed_data)
        await asyncio.sleep(10)

        # Multi-block frame: process_function must run once per block, in
        # order.
        blocks = [b"block-one ", b"block-two ", b"block-three"]
        prints.clear()
        await b.send_data(lz4_frame(blocks))
        await asyncio.sleep(3)
        got = [p for p in prints if p.startswith("block-")]
        want = [blk.decode() for blk in blocks]
        if got == want:
            print(f"Passed: multi-block decompress delivered {len(got)} blocks in order")
        else:
            print(f"FAILED: multi-block decompress => {got!r}, wanted {want!r}")

    # preserve_main_lua() has removed this test's main.lua and restored the
    # original, so its receive callback no longer re-registers at every boot
    # and cannot feed a later test's send_data() into decompress().
    await b.send_break_signal()
    await b.disconnect()


asyncio.run(main())
