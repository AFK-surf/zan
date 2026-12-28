/**
 * Zero-dependency RFC 6455 localhost WebSocket + CDP client compatible with Node 18/20/22/24
 * (does not depend on Node 22+ global `WebSocket` or `--experimental-websocket`).
 */
import crypto from "node:crypto";
import fs from "node:fs";
import net from "node:net";

const WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

function encodeClientFrame(opcode, payloadBuf) {
  const len = payloadBuf.length;
  let headerLen = 2 + 4;
  if (len >= 126 && len < 65536) headerLen += 2;
  else if (len >= 65536) headerLen += 8;
  const out = Buffer.allocUnsafe(headerLen + len);
  out[0] = 0x80 | (opcode & 0x0f);
  let off = 2;
  if (len < 126) {
    out[1] = 0x80 | len;
  } else if (len < 65536) {
    out[1] = 0x80 | 126;
    out.writeUInt16BE(len, 2);
    off = 4;
  } else {
    out[1] = 0x80 | 127;
    out.writeBigUInt64BE(BigInt(len), 2);
    off = 10;
  }
  const mask = crypto.randomBytes(4);
  mask.copy(out, off);
  off += 4;
  for (let i = 0; i < len; i++) {
    out[off + i] = payloadBuf[i] ^ mask[i & 3];
  }
  return out;
}

class LocalWs {
  constructor(wsUrl, { onMessage, onClose, onError }) {
    this.wsUrl = wsUrl;
    this.onMessage = onMessage;
    this.onClose = onClose;
    this.onError = onError;
    this.socket = null;
    this.open = false;
    this.closed = false;
    this.rx = Buffer.alloc(0);
    this.fragChunks = [];
  }

  connect(timeoutMs = 10000) {
    const u = new URL(this.wsUrl);
    const host = u.hostname || "127.0.0.1";
    const port = Number(u.port || (u.protocol === "wss:" ? 443 : 80));
    const reqPath = `${u.pathname || "/"}${u.search || ""}`;
    const key = crypto.randomBytes(16).toString("base64");
    const expectedAccept = crypto.createHash("sha1").update(key + WS_GUID).digest("base64");

    return new Promise((resolve, reject) => {
      let settled = false;
      const timer = setTimeout(() => {
        if (!settled) {
          settled = true;
          this.close();
          reject(new Error(`CDP WS connect timed out: ${this.wsUrl}`));
        }
      }, timeoutMs);

      const sock = net.createConnection({ host, port });
      this.socket = sock;
      let upgraded = false;

      const fail = (err) => {
        clearTimeout(timer);
        if (!settled) {
          settled = true;
          reject(err);
        } else {
          this.onError?.(err);
        }
      };

      sock.on("connect", () => {
        sock.write(
          `GET ${reqPath} HTTP/1.1\r\n` +
            `Host: ${host}:${port}\r\n` +
            `Upgrade: websocket\r\n` +
            `Connection: Upgrade\r\n` +
            `Sec-WebSocket-Key: ${key}\r\n` +
            `Sec-WebSocket-Version: 13\r\n\r\n`,
        );
      });

      sock.on("data", (chunk) => {
        this.rx = this.rx.length === 0 ? chunk : Buffer.concat([this.rx, chunk]);
        if (!upgraded) {
          const sep = this.rx.indexOf("\r\n\r\n");
          if (sep < 0) return;
          const head = this.rx.subarray(0, sep).toString("latin1");
          this.rx = this.rx.subarray(sep + 4);
          if (!/^HTTP\/1\.1 101 /i.test(head)) {
            fail(new Error(`WebSocket upgrade failed: ${head.split("\r\n")[0]}`));
            sock.destroy();
            return;
          }
          const m = head.match(/sec-websocket-accept:\s*([^\r\n]+)/i);
          if (!m || m[1].trim() !== expectedAccept) {
            fail(new Error("WebSocket upgrade failed: invalid Sec-WebSocket-Accept"));
            sock.destroy();
            return;
          }
          upgraded = true;
          this.open = true;
          clearTimeout(timer);
          if (!settled) {
            settled = true;
            resolve();
          }
        }
        this.drainFrames();
      });

      sock.on("error", (err) => fail(err));
      sock.on("close", () => {
        this.open = false;
        this.closed = true;
        clearTimeout(timer);
        if (!settled) {
          settled = true;
          reject(new Error(`CDP WS closed before upgrade: ${this.wsUrl}`));
        } else {
          this.onClose?.();
        }
      });
    });
  }

  drainFrames() {
    while (this.rx.length >= 2) {
      const b0 = this.rx[0];
      const b1 = this.rx[1];
      const fin = (b0 & 0x80) !== 0;
      const opcode = b0 & 0x0f;
      const masked = (b1 & 0x80) !== 0;
      let payloadLen = b1 & 0x7f;
      let off = 2;
      if (payloadLen === 126) {
        if (this.rx.length < 4) return;
        payloadLen = this.rx.readUInt16BE(2);
        off = 4;
      } else if (payloadLen === 127) {
        if (this.rx.length < 10) return;
        payloadLen = Number(this.rx.readBigUInt64BE(2));
        off = 10;
      }
      const maskLen = masked ? 4 : 0;
      if (this.rx.length < off + maskLen + payloadLen) return;
      let payload = this.rx.subarray(off + maskLen, off + maskLen + payloadLen);
      if (masked) {
        const mask = this.rx.subarray(off, off + 4);
        const unmasked = Buffer.allocUnsafe(payloadLen);
        for (let i = 0; i < payloadLen; i++) unmasked[i] = payload[i] ^ mask[i & 3];
        payload = unmasked;
      }
      this.rx = this.rx.subarray(off + maskLen + payloadLen);

      if (opcode === 0x08) {
        this.close();
        return;
      }
      if (opcode === 0x09) {
        if (this.open && this.socket && !this.socket.destroyed) {
          this.socket.write(encodeClientFrame(0x0a, payload));
        }
        continue;
      }
      if (opcode === 0x0a) continue;

      if (opcode === 0x01 || opcode === 0x02) {
        if (fin) {
          this.onMessage?.(payload.toString("utf8"));
        } else {
          this.fragChunks = [Buffer.from(payload)];
        }
      } else if (opcode === 0x00) {
        this.fragChunks.push(Buffer.from(payload));
        if (fin) {
          const full = Buffer.concat(this.fragChunks).toString("utf8");
          this.fragChunks = [];
          this.onMessage?.(full);
        }
      }
    }
  }

  sendText(str) {
    if (!this.open || this.closed || !this.socket || this.socket.destroyed) {
      throw new Error("CDP WS not open");
    }
    this.socket.write(encodeClientFrame(0x01, Buffer.from(str, "utf8")));
  }

  close() {
    this.open = false;
    this.closed = true;
    try {
      this.socket?.destroy();
    } catch {}
  }
}

export class CdpClient {
  constructor(wsUrl) {
    this.wsUrl = wsUrl;
    this.nextId = 1;
    this.pending = new Map();
    this.eventListeners = new Map();
    this.errors = [];
    this.closed = false;
    this.ws = null;
  }

  onEvent(method, handler) {
    if (!this.eventListeners.has(method)) this.eventListeners.set(method, new Set());
    const set = this.eventListeners.get(method);
    set.add(handler);
    return () => set.delete(handler);
  }

  rejectAll(err) {
    for (const { reject, timer } of this.pending.values()) {
      clearTimeout(timer);
      reject(err);
    }
    this.pending.clear();
  }

  async connect({ enablePageDomains = true, timeoutMs = 10000 } = {}) {
    this.ws = new LocalWs(this.wsUrl, {
      onMessage: (raw) => {
        const msg = JSON.parse(raw);
        if (msg.id && this.pending.has(msg.id)) {
          const { resolve, reject, timer } = this.pending.get(msg.id);
          clearTimeout(timer);
          this.pending.delete(msg.id);
          if (msg.error) reject(new Error(msg.error.message || JSON.stringify(msg.error)));
          else resolve(msg.result);
        } else {
          if (msg.method === "Runtime.exceptionThrown") {
            this.errors.push(msg.params?.exceptionDetails?.text || "exception");
          }
          if (msg.method && this.eventListeners.has(msg.method)) {
            for (const fn of this.eventListeners.get(msg.method)) {
              try {
                fn(msg.params || {});
              } catch {}
            }
          }
        }
      },
      onClose: () => {
        this.closed = true;
        this.rejectAll(new Error(`CDP socket closed: ${this.wsUrl}`));
      },
      onError: (err) => {
        this.closed = true;
        this.rejectAll(err);
      },
    });
    await this.ws.connect(timeoutMs);
    if (enablePageDomains) {
      await this.send("Runtime.enable");
      await this.send("Page.enable");
    }
  }

  send(method, params = {}, timeoutMs = 15000) {
    if (this.closed || !this.ws?.open) {
      return Promise.reject(new Error(`CDP socket not open for ${method}`));
    }
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`CDP ${method} timed out after ${timeoutMs}ms`));
      }, timeoutMs);
      this.pending.set(id, { resolve, reject, timer });
      try {
        this.ws.sendText(JSON.stringify({ id, method, params }));
      } catch (err) {
        clearTimeout(timer);
        this.pending.delete(id);
        reject(err);
      }
    });
  }

  async eval(expression, timeoutMs = 15000) {
    const res = await this.send(
      "Runtime.evaluate",
      { expression, awaitPromise: true, returnByValue: true },
      timeoutMs,
    );
    if (res.exceptionDetails) {
      throw new Error(
        `Eval error: ${res.exceptionDetails.exception?.description || res.exceptionDetails.text}`,
      );
    }
    return res.result?.value;
  }

  async screenshot(outPath) {
    const res = await this.send("Page.captureScreenshot", { format: "png" });
    const buf = Buffer.from(res.data, "base64");
    fs.writeFileSync(outPath, buf);
    const sha256 = crypto.createHash("sha256").update(buf).digest("hex");
    return { path: outPath, bytes: buf.length, sha256 };
  }

  close() {
    this.closed = true;
    this.rejectAll(new Error("CDP client closed"));
    this.ws?.close();
  }
}

export async function closeBrowserGracefully(browserWsUrl, child, exitPromise, timeoutMs = 10000) {
  let browserCdp = null;
  try {
    if (browserWsUrl) {
      browserCdp = new CdpClient(browserWsUrl);
      await browserCdp.connect({ enablePageDomains: false, timeoutMs: 5000 });
      let closeTimer;
      try {
        await Promise.race([
          browserCdp.send("Browser.close", {}, 5000).catch(() => {}),
          new Promise((resolve) => { closeTimer = setTimeout(resolve, 3000); }),
        ]);
      } finally {
        clearTimeout(closeTimer);
      }
    } else if (child.exitCode === null) {
      child.kill("SIGTERM");
    }
  } finally {
    browserCdp?.close();
  }

  let exitTimer;
  try {
    return await Promise.race([
      exitPromise,
      new Promise((resolve) => {
        exitTimer = setTimeout(() => {
          if (child.exitCode === null) {
            try {
              child.kill("SIGKILL");
            } catch {}
          }
          resolve({ code: -1, signal: "TIMEOUT" });
        }, timeoutMs);
      }),
    ]);
  } finally {
    clearTimeout(exitTimer);
  }
}
