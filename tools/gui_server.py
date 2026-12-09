"""Serve noVNC and carry the guest's dedicated PCM console to browser viewers."""
import asyncio
import os
from pathlib import Path
import struct
import sys

from aiohttp import WSMsgType, web


NOVNC = Path("/usr/share/novnc")
AUDIO_JS = Path("/usr/local/share/solin/gui_audio.js")
PCM_HEADER = struct.Struct("<4sI")
PCM_MAGIC = b"PCM"
PCM_TIMESTAMPS = struct.Struct("<QQ")
MAX_FRAMES = 1152


def check_origin(request):
    origin = request.headers.get("Origin")
    if origin and origin != f"{request.scheme}://{request.host}":
        raise web.HTTPForbidden()


async def viewer(request):
    page = (NOVNC / "vnc.html").read_text()
    if "audio" in request.app.router:
        script = '<script src="/solin-audio.js" defer></script>'
        page = page.replace("</head>", f"{script}\n</head>", 1)
    return web.Response(text=page, content_type="text/html")


async def audio_script(request):
    return web.FileResponse(AUDIO_JS)


async def vnc(request):
    check_origin(request)
    try:
        reader, writer = await asyncio.open_connection(
            os.getenv("SOLIN_VNC_HOST", "127.0.0.1"), int(os.getenv("SOLIN_VNC_BACKEND_PORT", "5900")))
    except OSError as error:
        raise web.HTTPServiceUnavailable() from error
    ws = web.WebSocketResponse(protocols=("binary",), compress=False)

    async def from_guest():
        try:
            while chunk := await reader.read(65536):
                await ws.send_bytes(chunk)
        except OSError:
            pass
        finally:
            await ws.close()

    relay = None
    try:
        await ws.prepare(request)
        relay = asyncio.create_task(from_guest())
        async for message in ws:
            if message.type != WSMsgType.BINARY:
                break
            writer.write(message.data)
            await writer.drain()
    except OSError:
        pass
    finally:
        if relay:
            relay.cancel()
            await asyncio.gather(relay, return_exceptions=True)
        writer.close()
        await ws.close()
    return ws


class Audio:
    def __init__(self, connect):
        self.connect = connect
        self.listeners = set()

    async def websocket(self, request):
        check_origin(request)
        ws = web.WebSocketResponse(compress=False, heartbeat=20)
        await ws.prepare(request)
        # Allow a short burst after decode or resume. The browser timestamps
        # every block, and a stalled write still has its own timeout.
        queue = asyncio.Queue(maxsize=16)
        self.listeners.add(queue)

        async def send():
            try:
                while (packet := await queue.get()) is not None:
                    await asyncio.wait_for(ws.send_bytes(packet), timeout=0.25)
            except (OSError, asyncio.TimeoutError):
                pass
            finally:
                await ws.close()

        task = asyncio.create_task(send())
        try:
            async for _ in ws:
                await ws.close()
        finally:
            self.listeners.discard(queue)
            task.cancel()
            await asyncio.gather(task, return_exceptions=True)
        return ws

    def broadcast(self, pcm):
        for queue in self.listeners:
            if not pcm or queue.full():
                while not queue.empty():
                    queue.get_nowait()
                if pcm:
                    # Discard stale playout and continue on the same connection.
                    queue.put_nowait(b"")
            queue.put_nowait(pcm)

    async def receive(self, reader):
        pending = bytearray()
        while chunk := await reader.read(16384):
            pending.extend(chunk)
            while len(pending) >= PCM_HEADER.size:
                start = pending.find(PCM_MAGIC)
                if start < 0:
                    del pending[:-(len(PCM_MAGIC) - 1)]
                    break
                del pending[:start]
                if len(pending) < PCM_HEADER.size:
                    break
                magic, frames = PCM_HEADER.unpack_from(pending)
                if magic not in (b"PCM1", b"PCM2") or frames > MAX_FRAMES:
                    del pending[0]
                    continue
                stamp_bytes = PCM_TIMESTAMPS.size if magic == b"PCM2" else 0
                end = PCM_HEADER.size + stamp_bytes + frames * 4
                if len(pending) < end:
                    break
                packet = bytes(pending[PCM_HEADER.size:end])
                if not stamp_bytes:
                    packet = bytes(PCM_TIMESTAMPS.size) + packet
                self.broadcast(packet if frames else b"")
                del pending[:end]

    async def run(self):
        while True:
            try:
                reader, writer = await self.connect()
            except OSError:
                await asyncio.sleep(0.1)
                continue
            try:
                await self.receive(reader)
            except OSError:
                pass
            finally:
                writer.close()
                self.broadcast(b"")
            await asyncio.sleep(0.1)

    async def services(self, app):
        task = asyncio.create_task(self.run())
        yield
        task.cancel()
        await asyncio.gather(task, return_exceptions=True)


def main(path=None):
    app = web.Application()
    app.router.add_get("/", viewer)
    app.router.add_get("/vnc.html", viewer)
    app.router.add_get("/websockify", vnc)
    port = os.getenv("SOLIN_AUDIO_BACKEND_PORT")
    if port or path:
        if path:
            def connect():
                return asyncio.open_unix_connection(path)
        else:
            def connect():
                return asyncio.open_connection(os.getenv("SOLIN_AUDIO_HOST", "127.0.0.1"), int(port))
        audio = Audio(connect)
        app.cleanup_ctx.append(audio.services)
        app.router.add_get("/solin-audio.js", audio_script)
        app.router.add_get("/audio", audio.websocket, name="audio")
    app.router.add_static("/", NOVNC)
    web.run_app(app, host="0.0.0.0", port=6080, print=None, access_log=None)


if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else None)
