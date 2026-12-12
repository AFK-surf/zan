import assert from "node:assert/strict";
import test from "node:test";
import { CdpClient, closeBrowserGracefully } from "./e2e-cdp-client.mjs";

const exited = { code: 0, signal: null };
const pending = new Promise(() => {});

function fixture(t, { connect = async () => {}, send = async () => {} } = {}) {
  const child = { exitCode: null, kill: t.mock.fn() };
  const close = t.mock.method(CdpClient.prototype, "close");
  t.mock.method(CdpClient.prototype, "connect", connect);
  t.mock.method(CdpClient.prototype, "send", send);
  // Use real timer callbacks with a short deadline, including for the 3s CDP race.
  const timers = [];
  const schedule = globalThis.setTimeout;
  t.mock.method(globalThis, "setTimeout", (fn, ms) => {
    const timer = schedule(fn, 5);
    timers.push([ms, timer]);
    return timer;
  });
  const clear = t.mock.method(globalThis, "clearTimeout");
  function verify(delays, signals = [], closes = 1) {
    assert.deepEqual(timers.map(([ms]) => ms), delays);
    assert.equal(clear.mock.callCount(), timers.length);
    timers.forEach(([, timer], i) => assert.equal(clear.mock.calls[i].arguments[0], timer));
    assert.equal(close.mock.callCount(), closes);
    assert.deepEqual(child.kill.mock.calls.map(call => call.arguments[0]), signals);
  }
  return { child, verify };
}

test("normal exit clears both timers and returns the original result", async t => {
  const { child, verify } = fixture(t);
  assert.equal(await closeBrowserGracefully("mock", child, Promise.resolve(exited)), exited);
  verify([3000, 10000]);
});

test("a rejected close command still waits for exit", async t => {
  const { child, verify } = fixture(t, { send: async () => { throw Error("socket closed"); } });
  assert.equal(await closeBrowserGracefully("mock", child, Promise.resolve(exited)), exited);
  verify([3000, 10000]);
});

test("a rejected exit clears its timer and propagates the error", async t => {
  const { child, verify } = fixture(t);
  const error = Error("exit failed");
  await assert.rejects(closeBrowserGracefully("mock", child, Promise.reject(error)), error);
  verify([3000, 10000]);
});

test("a connection failure closes the client without starting either race", async t => {
  const { child, verify } = fixture(t, { connect: async () => { throw Error("connect failed"); } });
  await assert.rejects(closeBrowserGracefully("mock", child, pending), /connect failed/);
  verify([]);
});

test("both deadlines can fire, preserving the timeout result and kill fallback", async t => {
  const { child, verify } = fixture(t, { send: () => pending });
  assert.deepEqual(await closeBrowserGracefully("mock", child, pending, 27), { code: -1, signal: "TIMEOUT" });
  verify([3000, 27], ["SIGKILL"]);
});

test("without CDP, only a live child receives the initial termination request", async t => {
  const { child, verify } = fixture(t);
  assert.equal(await closeBrowserGracefully(null, child, Promise.resolve(exited)), exited);
  child.exitCode = 0;
  assert.deepEqual(await closeBrowserGracefully(null, child, pending, 21), { code: -1, signal: "TIMEOUT" });
  verify([10000, 21], ["SIGTERM"], 0);
});
