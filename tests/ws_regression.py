"""Exercise the direct relay with masked, fragmented and pipelined text."""
import asyncio
import json
import os
from pathlib import Path
from types import SimpleNamespace

import websockets

from ws_bench import HOST, MODEL, OPTS, gateway

EXE = Path(__file__).resolve().parents[1] / "build" / ("pulse.exe" if os.name == "nt" else "pulse")
HEADERS = {"Authorization": "Bearer bench-client", "x-session-id": "regression"}


def encode(data):
    return json.dumps(data, ensure_ascii=False, separators=(",", ":"))


async def main():
    frames = []

    async def echo(ws):
        async for wire in ws:
            frames.append(json.loads(wire))
            # Require the gateway to quote a response ID containing special bytes.
            response = {"id": f'r"\\{len(frames)}', "output": []}
            await ws.send(encode({"type": "response.completed", "response": response}))

    async with websockets.serve(echo, HOST, 0, **OPTS) as server:
        port = server.sockets[0].getsockname()[1]
        with gateway(EXE, port, SimpleNamespace(stats=True, threads=None)) as (_, url):
            async with websockets.connect(url, additional_headers=HEADERS, proxy=None, **OPTS) as ws:
                history, prior = [], None
                for i, text in enumerate(["a", "b", "x" * 65536, "中文🙂", "after", "new", "deny", "deny2"]):
                    history.append(text)
                    model = MODEL if i < 6 else "unlisted"
                    # Model and type after input force exact checks on both sides.
                    req = dict(input=history, type="response.create", model=model, instructions=str(i // 5))
                    wire = encode(req).encode()
                    if i == 3:
                        cut = wire.index("🙂".encode()) + 1
                        await ws.send([wire[:cut], wire[cut:]], text=True)
                    else:
                        await ws.send(wire, text=True)
                    reply = json.loads(await asyncio.wait_for(ws.recv(), 5))
                    expected = req if i in (0, 5, 6, 7) else dict(req, input=[text], previous_response_id=prior)
                    assert frames[-1] == expected, i
                    prior = reply["response"]["id"]

                # Two complete frames in flight may share a single receive buffer.
                for value in ("one", "two"):
                    await ws.send(encode(dict(type="response.create", model=MODEL, input=[value])))
                for _ in range(2):
                    await asyncio.wait_for(ws.recv(), 5)
                assert [f["input"] for f in frames[-2:]] == [["one"], ["two"]]

            # A validated non-ASCII prefix must not hide invalid new text.
            async with websockets.connect(url, additional_headers=HEADERS, proxy=None, **OPTS) as ws:
                history = []
                for text in ("重" * 128, "试", "invalid"):
                    history.append(text)
                    wire = encode(dict(type="response.create", model=MODEL, input=history)).encode()
                    if text != "invalid":
                        await ws.send(wire, text=True)
                        await asyncio.wait_for(ws.recv(), 5)
                    else:
                        await ws.send(wire.replace(b"invalid", b"\x80"), text=True)
                        await asyncio.wait_for(ws.wait_closed(), 5)
                        assert ws.close_code == 1007, ws.close_code

            for bad in (b"\xc0\x80" + b"x" * 128, b"x" * 64 + b"\x80", b"x" * 7 + b"\xf0"):
                async with websockets.connect(url, additional_headers=HEADERS, proxy=None, **OPTS) as ws:
                    await ws.send(bad, text=True)
                    await asyncio.wait_for(ws.wait_closed(), 5)
                    assert ws.close_code == 1007, ws.close_code
            assert len(frames) == 12

            # A one-byte change at any SIMD lane or in the final scalar
            # bytes must invalidate the checkpoint. Exercise each mask phase.
            async with websockets.connect(url, additional_headers=HEADERS, proxy=None, **OPTS) as ws:
                for i in range(32):
                    history = ["a" * (512 + i)]
                    for turn in range(3):
                        if turn == 1:
                            history.append("s")
                        elif turn == 2:
                            text = history[0]
                            pos = 256 + i if i < 16 else len(text) - 1
                            history[0] = text[:pos] + "b" + text[pos + 1:]
                            history.append("third")
                        req = dict(type="response.create", model=MODEL, input=history)
                        await ws.send(encode(req))
                        reply = json.loads(await asyncio.wait_for(ws.recv(), 5))
                        expected = req if turn != 1 else dict(req, input=["s"], previous_response_id=prior)
                        assert frames[-1] == expected, (i, turn)
                        prior = reply["response"]["id"]

                # Exact prefix, but compaction requires the complete original.
                history = ["a" * 512]
                for text in ("first", "second", "compacted into the following summary"):
                    history.append(text)
                    req = dict(type="response.create", model=MODEL, input=history)
                    await ws.send(encode(req))
                    await asyncio.wait_for(ws.recv(), 5)
                assert frames[-1] == req

    print("PASS WebSocket history, permissions, fragmentation, masking and invalid UTF-8")


if __name__ == "__main__":
    asyncio.run(main())
