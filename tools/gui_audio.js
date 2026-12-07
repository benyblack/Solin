// Forward guest stereo S16LE PCM to the browser's audio output.
(() => {
    const Audio = window.AudioContext || window.webkitAudioContext;
    if (!Audio) return;

    const rate = 48000;
    const timestampBytes = 16;
    const frameBytes = 4;
    // Let the composited framebuffer traverse QEMU's VNC refresh and noVNC's
    // paint before its corresponding audio reaches the output device.
    const presentationDelay = 47;
    const schedulingHorizon = 0.600;
    const sources = new Set();
    let context, queuedUntil = 0, clockOffset, lastSubmission;

    function flush() {
        for (const source of sources) source.stop();
        sources.clear();
        queuedUntil = 0;
    }

    function outputTime(arrival) {
        const timestamp = context.getOutputTimestamp?.();
        if (timestamp?.performanceTime > 0) {
            return timestamp.contextTime + (arrival - timestamp.performanceTime) / 1000;
        }
        return context.currentTime - (context.baseLatency || 0) - (context.outputLatency || 0);
    }

    function play(event) {
        if (!event.data.byteLength) {
            flush();
            return;
        }
        const pcmBytes = event.data.byteLength - timestampBytes;
        if (context.state !== "running" || pcmBytes <= 0 || pcmBytes % frameBytes) return;
        const pcm = new DataView(event.data);
        const submitted = Number(pcm.getBigUint64(0, true));
        const presentation = Number(pcm.getBigUint64(8, true));
        const arrival = performance.now();
        const offset = arrival - submitted;
        // The lowest observed offset excludes transport delay. Slowly relax old
        // observations to follow clock drift without treating stalls as drift.
        if (clockOffset === undefined || submitted < lastSubmission) {
            flush();
            clockOffset = offset;
        } else {
            clockOffset = Math.min(offset, clockOffset + (submitted - lastSubmission) * 0.002);
        }
        lastSubmission = submitted;

        const now = context.currentTime;
        const output = outputTime(arrival);
        const delay = Math.max(presentationDelay / 1000, now - output + 0.008);
        const deadline = presentation
            ? output + delay + (presentation + clockOffset - arrival) / 1000
            : queuedUntil >= now ? queuedUntil : now + 0.012;
        // Cover codec read-ahead, VNC presentation delay and device latency.
        if (deadline > now + schedulingHorizon) return;
        // Each packet has its own media deadline. Trim samples already past
        // that deadline rather than shifting subsequent playback after a stall.
        const skip = presentation
            ? Math.max(0, Math.ceil((Math.max(now + 0.003, queuedUntil) - deadline) * rate))
            : 0;
        const frames = pcmBytes / frameBytes - skip;
        if (frames <= 0) return;
        const buffer = context.createBuffer(2, frames, rate);
        const left = buffer.getChannelData(0);
        const right = buffer.getChannelData(1);
        for (let frame = 0; frame < frames; ++frame) {
            const offset = timestampBytes + (skip + frame) * frameBytes;
            left[frame] = pcm.getInt16(offset, true) / 32768;
            right[frame] = pcm.getInt16(offset + 2, true) / 32768;
        }

        const source = context.createBufferSource();
        source.buffer = buffer;
        source.connect(context.destination);
        sources.add(source);
        source.onended = () => {
            sources.delete(source);
            source.disconnect();
        };
        const start = deadline + skip / rate;
        source.start(start);
        queuedUntil = start + buffer.duration;
    }

    function connect() {
        const url = new URL("/audio", location.href);
        url.protocol = location.protocol === "https:" ? "wss:" : "ws:";
        const socket = new WebSocket(url);
        socket.binaryType = "arraybuffer";
        socket.onmessage = play;
        socket.onclose = () => {
            flush();
            clockOffset = undefined;
            setTimeout(connect, 500);
        };
    }

    function unlock() {
        if (!context) {
            context = new Audio({latencyHint: "interactive"});
            context.addEventListener("statechange", () => {
                if (context.state !== "running") flush();
            });
            connect();
        }
        if (context.state !== "running") context.resume().catch(() => {});
    }

    // Audio starts with the same gesture the user already makes to use the desktop.
    for (const event of ["pointerup", "keydown"])
        window.addEventListener(event, unlock, {capture: true});
})();
