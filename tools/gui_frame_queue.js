// noVNC calls this after its rendering queue has finished a framebuffer update.
// Keep enough complete snapshots for a brief delivery gap and discard the
// oldest pending snapshot when the producer runs faster than the display.
const MAX_PENDING_FRAMES = 3;

export default class FrameQueue {
    constructor(target) {
        this.target = target;
        this.context = target.getContext('2d');
        this.pending = [];
        this.spare = [];
        this.viewport = null;
        this.callback = null;
        this.lastPaint = null;
    }

    present(source, viewport) {
        const {x, y, w, h} = viewport;
        const previous = this.viewport;
        if (!previous || previous.x !== x || previous.y !== y ||
            previous.w !== w || previous.h !== h) {
            this.spare.push(...this.pending.splice(0));
            this.viewport = {x, y, w, h};
        }
        if (document.hidden && this.pending.length) {
            this.spare.push(...this.pending.splice(0));
        }
        const frame = this.pending.length === MAX_PENDING_FRAMES ? this.pending.shift() :
                      this.spare.pop() || document.createElement('canvas');
        if (frame.width !== w || frame.height !== h) {
            frame.width = w;
            frame.height = h;
        }
        const context = frame.getContext('2d');
        context.globalCompositeOperation = 'copy';
        context.drawImage(source, x, y, w, h, 0, 0, w, h);
        this.pending.push(frame);
        this.schedule();
    }

    schedule() {
        if (this.callback === null && this.pending.length) {
            this.callback = requestAnimationFrame(timestamp => this.paint(timestamp));
        }
    }

    paint(timestamp) {
        this.callback = null;
        if (this.lastPaint !== null && timestamp - this.lastPaint > 100) {
            // Return from an inactive tab or a stalled renderer on the newest scene.
            this.spare.push(...this.pending.splice(0, this.pending.length - 1));
        }
        const frame = this.pending.shift();
        if (frame.width === this.target.width && frame.height === this.target.height) {
            this.context.globalCompositeOperation = 'copy';
            this.context.drawImage(frame, 0, 0);
            this.lastPaint = timestamp;
        }
        this.spare.push(frame);
        this.schedule();
    }
}
