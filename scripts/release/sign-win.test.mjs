import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import {
  assertReusedRunSigned,
  buildSigning,
  SIGNATURE_CHECK_STEP,
  WINDOWS_JOB,
  winSigningRequired,
} from "./win-signing-gate.mjs";
import { packWinSfx } from "./package-win-sfx.mjs";
import {
  createWinSigner,
  CREDENTIAL_ENV_KEYS,
  DEFAULT_TIMESTAMP_URL,
  hasAuthenticodeSignature,
  jsignSignArgs,
  PUBLISHER,
  redactor,
  withoutSigningCredentials,
  resolveWinSigning,
  scanPeTree,
  SIGN_ATTEMPT_WAITS_MS,
  STOREPASS_ENV,
  verifyAuthenticode,
  withoutPsModulePath,
} from "./sign-win.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");

const USER = "signer@example.test";
const SEED = "JBSWY3DPEHPK3PXP";
const OTPAUTH = `otpauth://totp/Certum:zan?secret=${SEED}&issuer=Certum&algorithm=SHA256`;
const CREDS = { CERTUM_SIMPLYSIGN_USER: USER, CERTUM_SIMPLYSIGN_TOTP_SECRET: SEED };
const HELP = "sign:\n    --storetype <TYPE>\n      - CERTUMCLOUD: Certum Code Signing in the Cloud\n";

function securityEntryOffset(buf) {
  const opt = buf.readUInt32LE(0x3c) + 24;
  return opt + (buf.readUInt16LE(opt) === 0x20b ? 112 : 96) + 4 * 8;
}

function writePe(filePath, { pe32plus = true, signed = false } = {}) {
  const buf = Buffer.alloc(1024);
  buf.writeUInt16LE(0x5a4d, 0);
  buf.writeUInt32LE(0x80, 0x3c);
  buf.writeUInt32LE(0x4550, 0x80);
  buf.writeUInt16LE(0x8664, 0x84);
  const opt = 0x80 + 24;
  buf.writeUInt16LE(pe32plus ? 0x20b : 0x10b, opt);
  buf.writeUInt32LE(16, opt + (pe32plus ? 108 : 92));
  fs.mkdirSync(path.dirname(filePath), { recursive: true });
  fs.writeFileSync(filePath, buf);
  if (signed) markSigned(filePath);
  return filePath;
}

function markSigned(filePath) {
  const buf = fs.readFileSync(filePath);
  const entry = securityEntryOffset(buf);
  buf.writeUInt32LE(buf.length, entry);
  buf.writeUInt32LE(64, entry + 4);
  fs.writeFileSync(filePath, Buffer.concat([buf, Buffer.alloc(64, 0x53)]));
}

function withTmp(fn) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sign-win-"));
  return Promise.resolve()
    .then(() => fn(tmp))
    .finally(() => fs.rmSync(tmp, { recursive: true, force: true }));
}

function signedRow(publisher) {
  return { status: "Valid", message: "Signature verified.", publisher, signer: `CN="${publisher}"`, thumbprint: "AB12", timestamper: "CN=Certum TSA" };
}

// Stands in for java/jsign and powershell.exe: `sign(files, n)` plays the nth Jsign signing run, and the
// verification answers from what is on disk unless `verifyRow` says otherwise.
function fakeTools({ help = { status: 0, output: HELP }, sign = (files) => files.forEach(markSigned), verifyRow } = {}) {
  const calls = { help: 0, sign: [], verify: [], envs: [] };
  const run = (cmd, args, opts = {}) => {
    calls.envs.push({ cmd, env: opts.env });
    if (cmd === "powershell.exe") {
      const files = JSON.parse(opts.env.ZAN_VERIFY_FILES);
      calls.verify.push(files);
      const rows = files.map(
        (file) =>
          verifyRow?.(file) ??
          (hasAuthenticodeSignature(file)
            ? signedRow(path.basename(file) === "d3dcompiler_47.dll" ? "Microsoft Corporation" : PUBLISHER)
            : { status: "NotSigned", message: "The file is not digitally signed. More text.", publisher: null, signer: null, thumbprint: null, timestamper: null }),
      );
      return { status: 0, stdout: JSON.stringify(rows), output: JSON.stringify(rows), failure: "" };
    }
    if (args.includes("--help")) {
      calls.help += 1;
      return { status: "status" in help ? help.status : 0, stdout: help.output ?? "", output: help.output ?? "", failure: help.failure ?? "" };
    }
    const files = args.filter((a) => /\.(exe|dll)$/i.test(a));
    calls.sign.push({ cmd, args, env: opts.env, files });
    const res = sign(files, calls.sign.length) || {};
    return { status: "status" in res ? res.status : 0, stdout: "", output: res.output ?? "", failure: res.failure ?? "" };
  };
  return { run, calls };
}

function makeSigner(tools, overrides = {}) {
  const logs = [];
  const sleeps = [];
  const signer = createWinSigner({
    env: { ...CREDS, ZAN_JSIGN_JAR: fileURLToPath(import.meta.url), JAVA_HOME: "" },
    platform: "win32",
    run: tools.run,
    sleep: async (ms) => sleeps.push(ms),
    log: (line) => logs.push(line),
    ...overrides,
  });
  return { signer, logs, sleeps };
}

test("signing is skipped without credentials and --require-signing fails closed", () => {
  assert.deepEqual(resolveWinSigning({ env: {} }), {
    enabled: false,
    reason: "CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not configured",
  });
  assert.throws(() => resolveWinSigning({ env: {}, requireSigning: true }), /--require-signing set, but .* not configured \(refusing an unsigned build\)/);
  assert.deepEqual(resolveWinSigning({ env: CREDS, skipSigning: true }), { enabled: false, reason: "--skip-signing" });
  assert.throws(() => resolveWinSigning({ env: CREDS, requireSigning: true, skipSigning: true }), /cannot be combined/);
});

test("half-configured credentials are refused even when signing is optional", () => {
  assert.throws(() => resolveWinSigning({ env: { CERTUM_SIMPLYSIGN_USER: USER } }), /CERTUM_SIMPLYSIGN_TOTP_SECRET is not configured while the other half/);
  assert.throws(() => resolveWinSigning({ env: { CERTUM_SIMPLYSIGN_TOTP_SECRET: SEED } }), /CERTUM_SIMPLYSIGN_USER is not configured while the other half/);
});

test("the one-time-password seed is taken from a bare base32 value or an otpauth:// link, and never echoed when malformed", () => {
  assert.equal(resolveWinSigning({ env: CREDS }).seed, SEED);
  assert.equal(resolveWinSigning({ env: { ...CREDS, CERTUM_SIMPLYSIGN_TOTP_SECRET: ` ${SEED.slice(0, 8)} ${SEED.slice(8)}\n` } }).seed, SEED);
  const fromLink = resolveWinSigning({ env: { ...CREDS, CERTUM_SIMPLYSIGN_TOTP_SECRET: OTPAUTH } });
  assert.equal(fromLink.seed, SEED);
  assert.ok(fromLink.secrets.includes(OTPAUTH), "the whole link is redacted too");

  for (const bad of ["not base32 !!", "otpauth://totp/Certum?issuer=x", "otpauth:// bad url secret=LEAKME234567", `${USER}|${SEED}`]) {
    assert.throws(
      () => resolveWinSigning({ env: { ...CREDS, CERTUM_SIMPLYSIGN_TOTP_SECRET: bad } }),
      (err) => /neither a base32 seed nor an otpauth:\/\/ link/.test(err.message) && !err.message.includes(bad) && !/LEAKME/.test(`${err.message}${err.stack}`),
    );
  }
  assert.throws(
    () => resolveWinSigning({ env: { ...CREDS, CERTUM_SIMPLYSIGN_USER: `a|b@example.test` } }),
    (err) => /must be the email/.test(err.message) && !err.message.includes("a|b"),
  );
});

test("Jsign arguments: CERTUMCLOUD, storepass read from the environment, SHA-256, RFC 3161 with fallback servers, files last", () => {
  const config = resolveWinSigning({ env: CREDS });
  assert.equal(config.timestampUrl, DEFAULT_TIMESTAMP_URL);
  assert.deepEqual(jsignSignArgs(config, ["C:\\p\\chrome.exe", "C:\\p\\chrome.dll"]), [
    "--storetype", "CERTUMCLOUD",
    "--storepass", `env:${STOREPASS_ENV}`,
    "--alg", "SHA-256",
    "--tsaurl", "http://time.certum.pl,http://timestamp.digicert.com",
    "--tsmode", "RFC3161",
    "--tsretries", "3",
    "--tsretrywait", "10",
    "C:\\p\\chrome.exe",
    "C:\\p\\chrome.dll",
  ]);

  const full = resolveWinSigning({
    env: {
      ...CREDS,
      CERTUM_SIMPLYSIGN_CARD: "1234567890123456",
      CERTUM_SIMPLYSIGN_ALIAS: "Open Source Developer",
      ZAN_WIN_TIMESTAMP_URL: "http://timestamp.sectigo.com",
    },
  });
  const args = jsignSignArgs(full, ["a.exe"]);
  assert.deepEqual(args.slice(0, 8), [
    "--storetype", "CERTUMCLOUD",
    "--storepass", `env:${STOREPASS_ENV}`,
    "--keystore", "1234567890123456",
    "--alias", "Open Source Developer",
  ]);
  assert.equal(args[args.indexOf("--tsaurl") + 1], "http://timestamp.sectigo.com");
  assert.equal(args.at(-1), "a.exe");
  for (const secret of [USER, SEED]) {
    assert.ok(!args.some((a) => a.includes(secret)), "credentials never reach the command line");
  }
});

test("the PE scan tells signed from unsigned files and leaves everything else out", () =>
  withTmp((tmp) => {
    const unsigned64 = writePe(path.join(tmp, "chrome.exe"));
    const unsigned32 = writePe(path.join(tmp, "sub", "helper.DLL"), { pe32plus: false });
    const signed64 = writePe(path.join(tmp, "d3dcompiler_47.dll"), { signed: true });
    const signed32 = writePe(path.join(tmp, "sub", "vendor.exe"), { pe32plus: false, signed: true });
    fs.writeFileSync(path.join(tmp, "resources.pak"), "not a PE");
    fs.writeFileSync(path.join(tmp, "notes.dll.txt"), "not a PE");

    assert.equal(hasAuthenticodeSignature(unsigned64), false);
    assert.equal(hasAuthenticodeSignature(unsigned32), false);
    assert.equal(hasAuthenticodeSignature(signed64), true);
    assert.equal(hasAuthenticodeSignature(signed32), true);
    assert.deepEqual(scanPeTree(tmp), {
      unsigned: [unsigned64, unsigned32].sort(),
      alreadySigned: [signed64, signed32].sort(),
    });

    const fake = path.join(tmp, "fake.exe");
    fs.writeFileSync(fake, Buffer.alloc(256, 0x41));
    assert.throws(() => hasAuthenticodeSignature(fake), /is not a Windows PE file/);
    assert.throws(() => scanPeTree(tmp), /is not a Windows PE file/);
  }));

test("signing a tree signs only the unsigned files in one Jsign run, then verifies every PE file including the vendor-signed ones", () =>
  withTmp(async (tmp) => {
    const chromeExe = writePe(path.join(tmp, "chrome.exe"));
    const shellDll = writePe(path.join(tmp, "zan_invar_shell.dll"));
    const vendorDll = writePe(path.join(tmp, "d3dcompiler_47.dll"), { signed: true });
    const vendorBytes = fs.readFileSync(vendorDll);
    const tools = fakeTools();
    const { signer, logs, sleeps } = makeSigner(tools);

    assert.equal(signer.enabled, true);
    assert.equal(tools.calls.help, 1, "Jsign is probed for CERTUMCLOUD when the signer is built");
    await signer.signTree(tmp);

    assert.equal(tools.calls.sign.length, 1);
    const call = tools.calls.sign[0];
    assert.equal(call.cmd, "java");
    assert.deepEqual(call.args.slice(0, 2), ["-jar", fileURLToPath(import.meta.url)]);
    assert.deepEqual(call.files, [chromeExe, shellDll].sort());
    assert.equal(call.env[STOREPASS_ENV], `${USER}|${SEED}`);
    assert.ok(!call.args.some((a) => a.includes(SEED) || a.includes(USER)));
    assert.deepEqual(fs.readFileSync(vendorDll), vendorBytes, "a vendor-signed file is not signed again");
    assert.deepEqual(tools.calls.verify, [[chromeExe, shellDll].sort(), [vendorDll]]);
    assert.deepEqual(sleeps, []);
    assert.ok(!logs.join("\n").includes(SEED) && !logs.join("\n").includes(USER));
  }));

test("JAVA_HOME picks the java that runs ZAN_JSIGN_JAR, and without a jar `jsign` is taken from PATH", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "a.exe"));
    const withHome = fakeTools();
    const jar = fileURLToPath(import.meta.url);
    await makeSigner(withHome, { env: { ...CREDS, ZAN_JSIGN_JAR: jar, JAVA_HOME: path.join(tmp, "jdk") } }).signer.signFiles([target]);
    assert.equal(withHome.calls.sign[0].cmd, path.join(tmp, "jdk", "bin", "java"));

    const other = writePe(path.join(tmp, "b.exe"));
    const onPath = fakeTools();
    await makeSigner(onPath, { env: { ...CREDS } }).signer.signFiles([other]);
    assert.equal(onPath.calls.sign[0].cmd, "jsign");
    assert.equal(onPath.calls.sign[0].args[0], "--storetype");

    assert.throws(
      () => makeSigner(fakeTools(), { env: { ...CREDS, ZAN_JSIGN_JAR: path.join(tmp, "missing.jar") } }),
      /ZAN_JSIGN_JAR points at a missing file/,
    );
  }));

test("building the signer fails closed on a Jsign without CERTUMCLOUD, a missing Jsign, or a non-Windows host", () => {
  assert.throws(
    () => makeSigner(fakeTools({ help: { status: 0, output: "- CRYPTOCERTUM: CryptoCertum card\n" } })),
    /no CERTUMCLOUD keystore: Certum SimplySign signing needs Jsign 8\.0 or newer/,
  );
  assert.throws(() => makeSigner(fakeTools({ help: { status: null, failure: "ENOENT" } })), /Cannot run Jsign .*ENOENT/);
  assert.throws(() => makeSigner(fakeTools(), { platform: "linux" }), /needs Windows \(running on linux\)/);
  assert.throws(() => makeSigner(fakeTools(), { env: {}, requireSigning: true }), /refusing an unsigned build/);
});

test("without credentials the signer does nothing on any platform and never starts a tool", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "chrome.exe"));
    const before = fs.readFileSync(target);
    const tools = fakeTools();
    const { signer } = makeSigner(tools, { env: {}, platform: "linux" });
    assert.equal(signer.enabled, false);
    assert.match(signer.reason, /not configured/);
    await signer.signTree(tmp);
    await signer.signFiles([target]);
    assert.deepEqual(fs.readFileSync(target), before);
    assert.deepEqual(signer.credentialEnv, {});
    assert.deepEqual(tools.calls, { help: 0, sign: [], verify: [], envs: [] });
  }));

test("a failed Jsign run is retried after the one-time-password step has passed, signing only what is still unsigned", () =>
  withTmp(async (tmp) => {
    const first = writePe(path.join(tmp, "a.exe"));
    const second = writePe(path.join(tmp, "b.dll"));
    const tools = fakeTools({
      sign: (files, n) => {
        if (n === 1) {
          markSigned(files[0]);
          return { status: 1, output: `jsign: Couldn't sign ${files[1]}\njava.io.IOException: Connection reset\n\tat net.jsign.Foo.bar(Foo.java:1)\n` };
        }
        if (n === 2) return { status: null, failure: "ETIMEDOUT", output: "" };
        files.forEach(markSigned);
        return { status: 0, output: "Adding Authenticode signature to b.dll\n" };
      },
    });
    const { signer, logs, sleeps } = makeSigner(tools);
    await signer.signFiles([first, second]);

    assert.deepEqual(tools.calls.sign.map((c) => c.files), [[first, second], [second], [second]]);
    assert.deepEqual(sleeps, [35_000, 70_000]);
    assert.ok(sleeps.every((ms) => ms > 30_000), "each retry waits past the 30 s one-time-password step");
    assert.deepEqual(tools.calls.verify, [[first, second]]);
    assert.ok(logs.some((l) => /Connection reset/.test(l)) && !logs.some((l) => /net\.jsign\.Foo/.test(l)), "Java stack frames are dropped");
  }));

test("retries are bounded and what Jsign printed is redacted in the logs and in the error", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "a.exe"));
    const leaky = `Certum authentication failed for ${USER} with ${USER}|${SEED} (seed ${SEED}, link ${OTPAUTH})`;
    const tools = fakeTools({ sign: () => ({ status: 1, output: leaky }) });
    const { signer, logs, sleeps } = makeSigner(tools, {
      env: { ...CREDS, CERTUM_SIMPLYSIGN_TOTP_SECRET: OTPAUTH, ZAN_JSIGN_JAR: fileURLToPath(import.meta.url) },
    });

    let error;
    await signer.signFiles([target]).catch((err) => (error = err));
    assert.match(error.message, /Authenticode signing still failing after 3 attempts/);
    assert.match(error.message, /Certum authentication failed for \*\*\* with \*\*\* \(seed \*\*\*, link \*\*\*\)/);
    assert.equal(tools.calls.sign.length, SIGN_ATTEMPT_WAITS_MS.length);
    assert.equal(tools.calls.sign.length, 3);
    assert.deepEqual(sleeps, [35_000, 70_000]);
    assert.deepEqual(tools.calls.verify, [], "nothing is verified, and nothing reported as signed, after a failed signing");
    const everything = `${logs.join("\n")}\n${error.message}\n${error.stack}`;
    for (const secret of [SEED, USER, OTPAUTH]) {
      assert.ok(!everything.includes(secret), "no credential in logs or errors");
    }
    assert.ok(!JSON.stringify(tools.calls.sign.map((c) => c.args)).includes(SEED));
  }));

test("a Jsign configuration error is not retried", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "a.exe"));
    const tools = fakeTools({
      sign: () => ({ status: 1, output: "jsign: storepass option must specify the Certum account email\njava.lang.IllegalArgumentException: storepass option" }),
    });
    const { signer, sleeps } = makeSigner(tools);
    await assert.rejects(signer.signFiles([target]), (err) => /storepass option must specify/.test(err.message) && !/still failing/.test(err.message));
    assert.equal(tools.calls.sign.length, 1);
    assert.deepEqual(sleeps, []);
  }));

test("verification fails on a signature that is not Valid, has no timestamp, or cannot be read", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "a.exe"));
    const untrusted = fakeTools({ verifyRow: () => ({ status: "UnknownError", message: "A certificate chain processed, but terminated in a root certificate which is not trusted. Extra.", signer: "CN=x", thumbprint: "1", timestamper: "CN=tsa" }) });
    await assert.rejects(makeSigner(untrusted).signer.signFiles([target]), /a\.exe: signature status UnknownError \(A certificate chain processed, but terminated in a root certificate which is not trusted\)/);

    const other = writePe(path.join(tmp, "b.exe"));
    const noTimestamp = fakeTools({ verifyRow: () => ({ status: "Valid", message: "Signature verified.", signer: "CN=x", thumbprint: "1", timestamper: null }) });
    await assert.rejects(makeSigner(noTimestamp).signer.signFiles([other]), /b\.exe: signature has no timestamp/);

    const stillUnsigned = writePe(path.join(tmp, "c.exe"));
    const noop = fakeTools({ sign: () => ({ status: 0 }) });
    await assert.rejects(makeSigner(noop).signer.signFiles([stillUnsigned]), /c\.exe: signature status NotSigned \(The file is not digitally signed\)/);

    const garbage = (stdout, status = 0) => () => ({ status, stdout, output: stdout, failure: "" });
    assert.throws(() => verifyAuthenticode([target], { run: garbage("#< CLIXML"), log: () => {} }), /did not report on 1 file\(s\)/);
    assert.throws(() => verifyAuthenticode([target, other], { run: garbage('[{"status":"Valid","timestamper":"t"}]'), log: () => {} }), /did not report on 2 file\(s\)/);
    assert.throws(() => verifyAuthenticode([target], { run: garbage('[{"status":"Valid","timestamper":"t"}]', 1), log: () => {} }), /did not report on 1 file\(s\) \(exit 1\)/);
    assert.doesNotThrow(() => verifyAuthenticode([], { run: () => assert.fail("nothing to verify") }));
  }));

test("powershell.exe verification does not inherit the PSModulePath that pwsh 7 exports", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "a.exe"));
    markSigned(target);
    const tools = fakeTools();
    const env = { PATH: "C:\\Windows\\System32", PSModulePath: "C:\\Program Files\\PowerShell\\7\\Modules", psmodulepath: "x", PSMODULEPATH: "y", SystemRoot: "C:\\Windows" };
    verifyAuthenticode([target], { run: tools.run, env, log: () => {} });
    const child = tools.calls.envs.find((c) => c.cmd === "powershell.exe").env;
    assert.deepEqual(Object.keys(child).filter((k) => /^psmodulepath$/i.test(k)), []);
    assert.equal(child.PATH, env.PATH);
    assert.equal(child.SystemRoot, env.SystemRoot);
    assert.deepEqual(JSON.parse(child.ZAN_VERIFY_FILES), [target]);
    assert.ok("PSModulePath" in env, "the caller's env is left untouched");
    assert.deepEqual(withoutPsModulePath({ PSModulePath: "a", Path: "b" }), { Path: "b" });
  }));

test("a valid, timestamped signature of another publisher is refused on chrome.exe, Setup.exe and Uninstall.exe", () =>
  withTmp(async (tmp) => {
    const stranger = fakeTools({ verifyRow: () => signedRow("Some Other Publisher") });
    const payload = path.join(tmp, "Zan");
    writePe(path.join(payload, "chrome.exe"));
    await assert.rejects(
      makeSigner(stranger).signer.signTree(payload),
      (err) => err.message.includes(`chrome.exe: signed by "Some Other Publisher" [AB12], expected "${PUBLISHER}"`),
    );
    for (const name of ["Zan-Setup-0.4.7-win32-x64.exe", "Uninstall.exe"]) {
      const target = writePe(path.join(tmp, name));
      await assert.rejects(makeSigner(stranger).signer.signFiles([target]), new RegExp(`${name.replaceAll(".", "\\.")}: signed by "Some Other Publisher"`));
      assert.throws(
        () => verifyAuthenticode([target], { run: stranger.run, env: {}, log: () => {} }),
        /signed by "Some Other Publisher"/,
        "the check of the installed files refuses it as well",
      );
    }

    const renamed = writePe(path.join(tmp, "renewed", "chrome.exe"));
    const renewed = fakeTools({ verifyRow: () => signedRow("Zan Next Publisher") });
    await makeSigner(renewed, { env: { ...CREDS, ZAN_WIN_SIGN_PUBLISHER: "Zan Next Publisher" } }).signer.signFiles([renamed]);
    await assert.rejects(
      makeSigner(renewed).signer.signFiles([writePe(path.join(tmp, "renewed", "chrome_proxy.exe"))]),
      new RegExp(`signed by "Zan Next Publisher" \\[AB12\\], expected "${PUBLISHER}"`),
      "without ZAN_WIN_SIGN_PUBLISHER the publisher in this file is the one expected",
    );
  }));

test("only the listed vendor-signed files may arrive signed, and only by that vendor", () =>
  withTmp(async (tmp) => {
    const presigned = path.join(tmp, "presigned");
    writePe(path.join(presigned, "chrome.exe"), { signed: true });
    writePe(path.join(presigned, "zan-updater.exe"));
    const tools = fakeTools();
    await assert.rejects(makeSigner(tools).signer.signTree(presigned), /chrome\.exe arrived already signed and is not one of the vendor-signed files/);
    assert.deepEqual(tools.calls.sign, [], "nothing is signed next to a file with a foreign signature");

    const vendor = path.join(tmp, "vendor");
    const dll = writePe(path.join(vendor, "D3DCompiler_47.dll"), { signed: true });
    await makeSigner(fakeTools({ verifyRow: () => signedRow("Microsoft Corporation") })).signer.signTree(vendor);
    await assert.rejects(
      makeSigner(fakeTools({ verifyRow: () => signedRow(PUBLISHER) })).signer.signTree(vendor),
      (err) => err.message.includes(`${dll}: signed by "${PUBLISHER}" [AB12], expected "Microsoft Corporation"`),
    );
  }));

test("the Certum credentials reach Jsign as its storepass and no other process", () =>
  withTmp(async (tmp) => {
    const target = writePe(path.join(tmp, "chrome.exe"));
    const tools = fakeTools();
    const env = {
      ...CREDS,
      certum_simplysign_card: "1234567890123456",
      CERTUM_SIMPLYSIGN_ALIAS: "Zan",
      ZAN_JSIGN_STOREPASS: "stale",
      ZAN_JSIGN_JAR: fileURLToPath(import.meta.url),
      PATH: "kept",
    };
    const { signer } = makeSigner(tools, { env });
    await signer.signFiles([target]);

    assert.deepEqual(tools.calls.envs.map((c) => c.cmd), ["java", "java", "powershell.exe"]);
    for (const { cmd, env: childEnv } of tools.calls.envs) {
      assert.equal(childEnv.PATH, "kept");
      const leaked = Object.keys(childEnv).filter((key) => CREDENTIAL_ENV_KEYS.includes(key.toUpperCase()));
      assert.deepEqual(leaked, cmd === "java" && childEnv[STOREPASS_ENV] !== undefined ? [STOREPASS_ENV] : [], `${cmd} environment`);
      assert.ok(!JSON.stringify({ ...childEnv, [STOREPASS_ENV]: "" }).includes(SEED));
    }
    assert.equal(tools.calls.envs[0].env[STOREPASS_ENV], undefined, "the --help probe gets no storepass");
    assert.equal(tools.calls.envs[1].env[STOREPASS_ENV], `${USER}|${SEED}`);
    assert.deepEqual(signer.credentialEnv, {
      CERTUM_SIMPLYSIGN_USER: USER,
      CERTUM_SIMPLYSIGN_TOTP_SECRET: SEED,
      CERTUM_SIMPLYSIGN_ALIAS: "Zan",
    });
    assert.deepEqual(withoutSigningCredentials(env), { ZAN_JSIGN_JAR: env.ZAN_JSIGN_JAR, PATH: "kept" });
  }));

test("a publishing run requires signed Windows artifacts on a new build, a tag and a reused run; a smoke build without credentials stays unsigned", () => {
  const dispatch = (publish, require = "false") => ({ GITHUB_EVENT_NAME: "workflow_dispatch", INPUT_PUBLISH_RELEASE: publish, INPUT_REQUIRE_WIN_SIGNING: require });
  const tag = { GITHUB_EVENT_NAME: "push", INPUT_PUBLISH_RELEASE: "", INPUT_REQUIRE_WIN_SIGNING: "" };
  assert.equal(winSigningRequired(tag), true);
  assert.equal(winSigningRequired(dispatch("true")), true);
  assert.equal(winSigningRequired(dispatch("false", "true")), true);
  assert.equal(winSigningRequired(dispatch("false")), false);

  assert.deepEqual(buildSigning(dispatch("false")), { sign: false }, "a smoke build without credentials goes on unsigned");
  assert.deepEqual(buildSigning({ ...dispatch("false"), ...CREDS }), { sign: true });
  assert.deepEqual(buildSigning({ ...tag, ...CREDS }), { sign: true });
  for (const publishing of [tag, dispatch("true"), dispatch("false", "true")]) {
    assert.throws(() => buildSigning(publishing), /refusing unsigned Windows artifacts/);
  }
  assert.throws(() => buildSigning({ ...dispatch("false"), CERTUM_SIMPLYSIGN_USER: USER }), /only one of CERTUM_SIMPLYSIGN_USER/);

  const run = (conclusion) => ({
    jobs: [
      { name: "macOS arm64 (Native GPU UI + DMG + AFK Signing)", steps: [{ name: SIGNATURE_CHECK_STEP, conclusion: "success" }] },
      { name: WINDOWS_JOB, steps: [{ name: "Package Windows one-click Setup.exe & portable zip", conclusion: "success" }, ...(conclusion ? [{ name: SIGNATURE_CHECK_STEP, conclusion }] : [])] },
    ],
  });
  assert.doesNotThrow(() => assertReusedRunSigned(run("success"), dispatch("true")), "a reused run that verified its signatures is published");
  assert.throws(() => assertReusedRunSigned(run("skipped"), dispatch("true")), /concluded 'skipped', not 'success': refusing unsigned Windows artifacts/);
  assert.throws(() => assertReusedRunSigned(run(null), dispatch("true")), /concluded 'missing'/);
  assert.throws(() => assertReusedRunSigned({ jobs: [] }, tag), /concluded 'missing'/);
  assert.doesNotThrow(() => assertReusedRunSigned(run("skipped"), dispatch("false")));
});

test("win-signing-gate.mjs writes the build decision for release.yml and fails a publishing run that would be unsigned", () =>
  withTmp((tmp) => {
    const gate = (args, env) => {
      const output = path.join(tmp, `out-${Math.random().toString(36).slice(2)}`);
      const cleanEnv = Object.fromEntries(Object.entries(process.env).filter(([k]) => !/^(CERTUM_SIMPLYSIGN_|INPUT_|GITHUB_)/.test(k)));
      const res = spawnSync(process.execPath, [path.join(scriptDir, "win-signing-gate.mjs"), ...args], {
        encoding: "utf8",
        env: { ...cleanEnv, GITHUB_OUTPUT: output, ...env },
      });
      return { status: res.status, out: `${res.stdout}\n${res.stderr}`, output: fs.existsSync(output) ? fs.readFileSync(output, "utf8") : "" };
    };
    const smoke = { GITHUB_EVENT_NAME: "workflow_dispatch", INPUT_PUBLISH_RELEASE: "false", INPUT_REQUIRE_WIN_SIGNING: "false" };
    const publish = { ...smoke, INPUT_PUBLISH_RELEASE: "true" };

    assert.deepEqual(gate(["required"], smoke).output, "required=false\n");
    assert.deepEqual(gate(["required"], publish).output, "required=true\n");
    assert.deepEqual(gate(["required"], { ...smoke, INPUT_REQUIRE_WIN_SIGNING: "true" }).output, "required=true\n");
    assert.deepEqual(gate(["required"], { GITHUB_EVENT_NAME: "push" }).output, "required=true\n");

    const unsigned = gate(["build"], smoke);
    assert.deepEqual([unsigned.status, unsigned.output], [0, "enabled=0\n"]);
    assert.match(unsigned.out, /::warning title=Unsigned Windows build::/);
    const signed = gate(["build"], { ...publish, ...CREDS });
    assert.deepEqual([signed.status, signed.output], [0, "enabled=1\n"]);
    assert.ok(!signed.out.includes(SEED) && !signed.out.includes(USER));
    const refused = gate(["build"], publish);
    assert.deepEqual([refused.status, refused.output], [1, ""]);
    assert.match(refused.out, /ERROR: this run publishes .* refusing unsigned Windows artifacts/);

    const jobsFile = path.join(tmp, "jobs.json");
    fs.writeFileSync(jobsFile, JSON.stringify({ jobs: [{ name: WINDOWS_JOB, steps: [{ name: SIGNATURE_CHECK_STEP, conclusion: "success" }] }] }));
    assert.equal(gate(["reuse", jobsFile], publish).status, 0);
    fs.writeFileSync(jobsFile, JSON.stringify({ jobs: [{ name: WINDOWS_JOB, steps: [{ name: SIGNATURE_CHECK_STEP, conclusion: "skipped" }] }] }));
    const reuseUnsigned = gate(["reuse", jobsFile], publish);
    assert.equal(reuseUnsigned.status, 1);
    assert.match(reuseUnsigned.out, /refusing unsigned Windows artifacts/);
    assert.equal(gate(["reuse"], publish).status, 1);
  }));

test("redaction replaces every credential, longest first", () => {
  const redact = redactor([SEED, `${USER}|${SEED}`, "", USER]);
  assert.equal(redact(`a ${USER}|${SEED} b ${SEED} c ${USER} d`), "a *** b *** c *** d");
});

test("package-win.mjs signs the payload before hashing and packing it, and Setup.exe before its .sha256", () => {
  const src = fs.readFileSync(path.join(scriptDir, "package-win.mjs"), "utf8");
  const at = (needle, from = 0) => {
    const idx = src.indexOf(needle, from);
    assert.ok(idx >= 0, `package-win.mjs must contain ${needle}`);
    return idx;
  };
  const lastPayloadWrite = at('path.join(payloadDir, "zan.cmd")');
  const signTree = at("await signer.signTree(payloadDir);");
  const treeHash = at('"tree-hash"');
  const zip = at("const zipPromise");
  const makensis = at("await runAsync(makensis, nsisArgs, { env: { ...process.env, ...signer.credentialEnv } });");
  const signSetup = at("await signer.signFiles([exeOut]);");
  const setupSha = at("writeSha256(exeOut)", makensis);
  assert.ok(lastPayloadWrite < signTree, "the payload is complete before it is signed");
  assert.ok(signTree < treeHash && signTree < zip && signTree < makensis, "tree hash, zip and installer are made from the signed payload");
  assert.ok(makensis < signSetup && signSetup < setupSha, "Setup.exe is signed after makensis and before its .sha256 is written");
  assert.equal(src.split("await signer.signFiles([exeOut]);").length, 2);

  const uninstDefine = at("-DUNINST_SIGN_CMD=");
  assert.match(src.slice(src.lastIndexOf("\n", src.lastIndexOf("if (", uninstDefine)), uninstDefine), /if \(signer\.enabled\) \{\s*nsisArgs\.push\(`$/);
  assert.ok(src.includes('"sign-win.mjs")}" --require-signing`'), "the uninstaller hook fails closed");
  assert.ok(at("createWinSigner({") < at("assertNativeInvarLib(invarLibPath"), "signing is refused before anything is built");
  // The ZANSFX02 installer goes through the same signer, in this process: packWinSfx signs what it packs and
  // the installer, and nothing it starts is handed the credentials.
  assert.ok(!src.includes("not supported with --installer-format sfx"), "a signed ZANSFX02 installer is no longer refused");
  const packSfx = at('await packWinSfx({ src: payloadDir, version, outPath: exeOut, uiExe: sfxUiPath, scope: "machine", signer });');
  assert.ok(signTree < packSfx && packSfx < at("writeSha256(exeOut)", packSfx), "the ZANSFX02 installer is packed from the signed payload and signed before its .sha256 is written");
  assert.ok(!src.includes('"package-win-sfx.mjs")'), "package-win-sfx.mjs is not started as a process of its own, which would need the credentials");

  const dropCredentials = at("for (const key of CREDENTIAL_ENV_KEYS) {\n  delete process.env[key];\n}");
  assert.ok(at("createWinSigner({") < dropCredentials, "the signer reads the credentials before they are dropped");
  for (const child of ["function run(", "function runAsync(", "assertNativeInvarLib(invarLibPath", "ensureWinHostCache()", "buildWinPionExe({", "buildPionTool({", "packWinSfx({"]) {
    assert.ok(dropCredentials < at(child), `the credentials leave the environment before ${child}`);
  }
  assert.equal(src.split("credentialEnv").length, 2, "only makensis is handed the credentials back");

  const nsi = fs.readFileSync(path.join(scriptDir, "zan-installer.nsi"), "utf8");
  assert.match(nsi, /!ifdef UNINST_SIGN_CMD\r?\n\s*!uninstfinalize '\$\{UNINST_SIGN_CMD\} "%1"' = 0\r?\n!endif/);
});

test("package-win.mjs and the sign-win.mjs CLI refuse to continue unsigned when signing is required", () => {
  const cleanEnv = { ...process.env };
  for (const key of Object.keys(cleanEnv)) {
    if (/^(CERTUM_SIMPLYSIGN_|ZAN_JSIGN_JAR$)/.test(key)) delete cleanEnv[key];
  }
  const runNode = (script, args, env = {}) => {
    const res = spawnSync(process.execPath, [path.join(scriptDir, script), ...args], { encoding: "utf8", env: { ...cleanEnv, ...env } });
    return { status: res.status, out: `${res.stdout}\n${res.stderr}` };
  };

  const required = runNode("package-win.mjs", ["--skip-build", "--require-signing"]);
  assert.equal(required.status, 1);
  assert.match(required.out, /ERROR: --require-signing set, but CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not configured/);
  assert.ok(!/Staging Windows payload/.test(required.out));

  const both = runNode("package-win.mjs", ["--skip-build", "--require-signing", "--skip-signing"]);
  assert.equal(both.status, 1);
  assert.match(both.out, /cannot be combined/);

  const half = runNode("package-win.mjs", ["--skip-build"], { CERTUM_SIMPLYSIGN_TOTP_SECRET: SEED });
  assert.equal(half.status, 1);
  assert.match(half.out, /refusing a half-configured signing setup/);
  assert.ok(!half.out.includes(SEED));

  const noJsign = runNode("package-win.mjs", ["--skip-build", "--require-signing"], {
    ...CREDS,
    ZAN_JSIGN_JAR: path.join(os.tmpdir(), "zan-no-such-jsign.jar"),
  });
  assert.equal(noJsign.status, 1);
  assert.match(noJsign.out, /needs Windows|ZAN_JSIGN_JAR points at a missing file/);
  assert.ok(!noJsign.out.includes(SEED) && !noJsign.out.includes(USER));

  const cliRequired = runNode("sign-win.mjs", ["--require-signing", "Uninstall.exe"]);
  assert.equal(cliRequired.status, 1);
  assert.match(cliRequired.out, /refusing an unsigned build/);
  const cliOptional = runNode("sign-win.mjs", ["Uninstall.exe"]);
  assert.equal(cliOptional.status, 0);
  assert.match(cliOptional.out, /Authenticode signing skipped: .* not configured/);
  const cliNoFile = runNode("sign-win.mjs", ["--require-signing"]);
  assert.equal(cliNoFile.status, 1);
  assert.match(cliNoFile.out, /Usage: node scripts\/release\/sign-win\.mjs/);

  // Each of these stops before anything is packed, and none may leave the installer of an earlier run at --out.
  const sfxDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sfx-cli-"));
  try {
    const sfxOut = path.join(sfxDir, "Zan-Setup-1.2.3-win32-x64.exe");
    const sfxArgs = ["--src", sfxDir, "--version", "1.2.3", "--out", sfxOut];
    const withStaleOut = (args, env) => {
      fs.writeFileSync(sfxOut, "installer of an earlier run");
      const res = runNode("package-win-sfx.mjs", args, env);
      assert.equal(res.status, 1);
      assert.ok(!fs.existsSync(sfxOut), `a run that failed (${args.join(" ")}) must not leave an earlier installer at --out`);
      assert.ok(!/Packed |Verified /.test(res.out), "nothing is built or packed before signing is settled");
      return res;
    };
    const sfxRequired = withStaleOut([...sfxArgs, "--require-signing"]);
    assert.match(sfxRequired.out, /ERROR: --require-signing set, but .* \(refusing an unsigned build\)/);
    const sfxHalf = withStaleOut(sfxArgs, { CERTUM_SIMPLYSIGN_TOTP_SECRET: SEED });
    assert.match(sfxHalf.out, /refusing a half-configured signing setup/);
    assert.ok(!sfxHalf.out.includes(SEED));
    const sfxNoJsign = withStaleOut([...sfxArgs, "--require-signing"], { ...CREDS, ZAN_JSIGN_JAR: path.join(sfxDir, "no-such-jsign.jar") });
    assert.match(sfxNoJsign.out, /needs Windows|ZAN_JSIGN_JAR points at a missing file/);
    assert.ok(!sfxNoJsign.out.includes(SEED) && !sfxNoJsign.out.includes(USER));
    const sfxBoth = withStaleOut([...sfxArgs, "--require-signing", "--skip-signing"]);
    assert.match(sfxBoth.out, /cannot be combined/);
    const sfxNoSrc = withStaleOut(["--version", "1.2.3", "--out", sfxOut]);
    assert.match(sfxNoSrc.out, /ERROR: Usage: node scripts\/release\/package-win-sfx\.mjs/);
  } finally {
    fs.rmSync(sfxDir, { recursive: true, force: true });
  }
  const sfxNoArgs = runNode("package-win-sfx.mjs", ["--require-signing"]);
  assert.equal(sfxNoArgs.status, 1);
  assert.match(sfxNoArgs.out, /ERROR: Usage: node scripts\/release\/package-win-sfx\.mjs/);
});

// packWinSfx refuses to start anything while the environment holds a Certum credential; a developer's or a
// release shell's must not decide what these tests see.
async function withoutCredentialEnv(fn) {
  const saved = Object.fromEntries(CREDENTIAL_ENV_KEYS.map((key) => [key, process.env[key]]));
  for (const key of CREDENTIAL_ENV_KEYS) delete process.env[key];
  try {
    return await fn();
  } finally {
    for (const key of CREDENTIAL_ENV_KEYS) {
      if (saved[key] !== undefined) process.env[key] = saved[key];
    }
  }
}

// A test PE file without what markSigned added: its 1024 bytes with an empty certificate table entry.
function unsignedImage(filePath) {
  const buf = Buffer.from(fs.readFileSync(filePath).subarray(0, 1024));
  buf.fill(0, securityEntryOffset(buf), securityEntryOffset(buf) + 8);
  return buf;
}

// Stands in for the Pion builds and `zan-release-tool setup-pack`: the "installer" it packs is a copy of the
// stub, so the signer has a PE file to sign. Every step is recorded with what was signed at that moment.
function fakeSfxTools(events, { failVerify = false } = {}) {
  const arg = (args, name) => args[args.indexOf(name) + 1];
  const credentialsInEnv = () => CREDENTIAL_ENV_KEYS.some((key) => process.env[key] !== undefined);
  return {
    buildWinPionExe: (opts) => {
      if (opts.pkg === ".") {
        events.push({ step: "build-packer", version: opts.version, credentialsInEnv: credentialsInEnv() });
        return;
      }
      events.push({ step: "build-stub", pkg: opts.pkg, version: opts.version, credentialsInEnv: credentialsInEnv() });
      writePe(opts.out);
    },
    execFileSync: (cmd, rawArgs, opts = {}) => {
      assert.equal(opts.env, undefined, "the tools inherit the environment, which holds no credentials");
      assert.match(path.basename(cmd), /^zan-release-tool(?:\.exe)?$/);
      assert.equal(rawArgs[0], "setup-pack");
      const args = rawArgs.slice(1);
      if (args[0] === "--verify") {
        events.push({ step: "verify", args, installerSigned: hasAuthenticodeSignature(args[1]) });
        if (failVerify) throw new Error("setup-pack --verify failed");
      } else {
        const stub = arg(args, "--stub");
        const ui = args.includes("--ui") ? arg(args, "--ui") : "";
        const uninstaller = args.includes("--uninstaller") ? arg(args, "--uninstaller") : "";
        events.push({
          step: "pack",
          args,
          stub,
          uninstaller,
          ui,
          stubSigned: hasAuthenticodeSignature(stub),
          uninstallerSigned: uninstaller ? hasAuthenticodeSignature(uninstaller) : null,
          uninstallerIsTheStub: uninstaller ? unsignedImage(uninstaller).equals(unsignedImage(stub)) : null,
          uiSigned: ui ? hasAuthenticodeSignature(ui) : null,
          credentialsInEnv: credentialsInEnv(),
        });
        fs.copyFileSync(stub, arg(args, "--out"));
      }
    },
  };
}

test("packWinSfx signs Uninstall.exe and the UI before packing them, the installer after, and reads the signed installer back", () =>
  withoutCredentialEnv(() => withTmp(async (tmp) => {
    const tools = fakeTools();
    const { signer } = makeSigner(tools);
    const events = [];
    const callerUi = writePe(path.join(tmp, "ui", "zan-setup-ui.exe"));
    const outPath = path.join(tmp, "out", "Zan-Setup-1.2.3-win32-x64.exe");
    fs.mkdirSync(path.dirname(outPath));
    fs.writeFileSync(outPath, "stale installer of an earlier run");

    await packWinSfx({ src: tmp, version: "1.2.3", outPath, uiExe: callerUi, signer, tools: fakeSfxTools(events) });

    assert.deepEqual(events.map((e) => e.step), ["build-stub", "build-packer", "pack", "verify"]);
    const [build, , pack, verify] = events;
    assert.deepEqual([build.pkg, build.version], ["setup", "1.2.3"]);
    assert.deepEqual(
      tools.calls.sign.map((s) => s.files.map((f) => path.basename(f))),
      [["Uninstall.exe", "zan-setup-ui.exe"], [path.basename(outPath)]],
      "one Jsign run for what goes into the installer, one for the installer",
    );
    assert.deepEqual(tools.calls.verify.map((files) => files.map((f) => path.basename(f))), [["Uninstall.exe", "zan-setup-ui.exe"], [path.basename(outPath)]]);
    assert.deepEqual(
      { stubSigned: pack.stubSigned, uninstallerSigned: pack.uninstallerSigned, uninstallerIsTheStub: pack.uninstallerIsTheStub, uiSigned: pack.uiSigned },
      { stubSigned: false, uninstallerSigned: true, uninstallerIsTheStub: true, uiSigned: true },
      "the stub is packed unsigned; the uninstaller is its separately signed copy",
    );
    assert.notEqual(pack.uninstaller, pack.stub);
    assert.deepEqual(pack.args, ["--stub", pack.stub, "--src", tmp, "--version", "1.2.3", "--out", outPath, "--ui", pack.ui, "--uninstaller", pack.uninstaller]);
    assert.notEqual(pack.ui, callerUi);
    assert.equal(hasAuthenticodeSignature(callerUi), false, "the caller's UI build is not modified");
    assert.deepEqual(verify.args, ["--verify", outPath, "--version", "1.2.3", "--require-signature"]);
    assert.equal(verify.installerSigned, true, "the installer is read back after it was signed");
    assert.equal(hasAuthenticodeSignature(outPath), true);
    assert.ok(!fs.existsSync(path.dirname(pack.stub)), "the unsigned stub and the packer do not outlive the run");
    assert.ok(events.every((e) => !e.credentialsInEnv));
    assert.ok(tools.calls.sign.every((s) => s.env[STOREPASS_ENV] === `${USER}|${SEED}`));
    assert.equal(tools.calls.envs.filter((c) => c.env[STOREPASS_ENV] !== undefined).length, 2, "only the two Jsign signing runs are handed the storepass");
  })));

test("packWinSfx without a signer runs the packer exactly as before signing existed, and reads the installer back", () =>
  withoutCredentialEnv(() => withTmp(async (tmp) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const callerUi = writePe(path.join(tmp, "ui", "zan-setup-ui.exe"));
    const uiBefore = fs.readFileSync(callerUi);
    // Not signing takes three forms: no signer given, a signer without credentials, and --skip-signing.
    const noCredentials = createWinSigner({ env: {} });
    const skipped = createWinSigner({ env: CREDS, skipSigning: true });
    for (const signer of [undefined, noCredentials, skipped]) {
      const events = [];
      await packWinSfx({ src: tmp, version: "1.2.3", outPath, uiExe: callerUi, ...(signer ? { signer } : {}), tools: fakeSfxTools(events) });
      assert.deepEqual(events.map((e) => e.step), ["build-stub", "build-packer", "pack", "verify"]);
      const [, , pack, verify] = events;
      // The arguments package-win-sfx.mjs has always passed: no uninstaller in the payload, the caller's UI as it is.
      assert.deepEqual(pack.args, ["--stub", pack.stub, "--src", tmp, "--version", "1.2.3", "--out", outPath, "--ui", callerUi]);
      assert.equal(pack.stubSigned, false);
      assert.deepEqual(verify.args, ["--verify", outPath, "--version", "1.2.3"]);
      assert.equal(hasAuthenticodeSignature(outPath), false);
    }
    assert.ok(fs.readFileSync(callerUi).equals(uiBefore));

    const noUi = [];
    await packWinSfx({ src: tmp, version: "1.2.3", outPath, tools: fakeSfxTools(noUi) });
    assert.deepEqual(noUi[2].args, ["--stub", noUi[2].stub, "--src", tmp, "--version", "1.2.3", "--out", outPath]);
  })));

test("packWinSfx links the machine-scope stub only when asked, for the installer and its Uninstall.exe alike", () =>
  withoutCredentialEnv(() => withTmp(async (tmp) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const user = [];
    await packWinSfx({ src: tmp, version: "1.2.3", outPath, tools: fakeSfxTools(user) });
    assert.equal(user[0].pkg, "setup");
    const machine = [];
    const { signer } = makeSigner(fakeTools());
    await packWinSfx({ src: tmp, version: "1.2.3", outPath, scope: "machine", signer, tools: fakeSfxTools(machine) });
    assert.equal(machine[0].pkg, "setup/machine");
    const pack = machine.find((e) => e.step === "pack");
    assert.equal(pack.uninstallerIsTheStub, true, "the signed Uninstall.exe is the machine-scope stub");
    const none = [];
    await assert.rejects(packWinSfx({ src: tmp, version: "1.2.3", outPath, scope: "global", tools: fakeSfxTools(none) }), /unknown installer scope/);
    assert.deepEqual(none, []);
  })));

test("packWinSfx leaves no installer behind when signing it or reading it back fails", () =>
  withoutCredentialEnv(() => withTmp(async (tmp) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const unreadable = makeSigner(fakeTools()).signer;
    await assert.rejects(
      packWinSfx({ src: tmp, version: "1.2.3", outPath, signer: unreadable, tools: fakeSfxTools([], { failVerify: true }) }),
      /setup-pack --verify failed/,
    );
    assert.ok(!fs.existsSync(outPath), "an installer its own stub cannot read is not left in the output directory");

    // Jsign signs the uninstaller and then fails on the installer, on every attempt.
    const failing = makeSigner(fakeTools({ sign: (files, n) => (n === 1 ? files.forEach(markSigned) : { status: 1, output: "Certum said no" }) })).signer;
    const events = [];
    await assert.rejects(packWinSfx({ src: tmp, version: "1.2.3", outPath, signer: failing, tools: fakeSfxTools(events) }), /Authenticode signing still failing/);
    assert.deepEqual(events.map((e) => e.step), ["build-stub", "build-packer", "pack"]);
    assert.ok(!fs.existsSync(outPath), "an unsigned installer is not left where a signed one was asked for");

    // Signing that fails before packing packs nothing, and an installer of an earlier run does not survive it.
    const refused = makeSigner(fakeTools({ sign: () => ({ status: 1, output: "Certum said no" }) })).signer;
    const early = [];
    fs.writeFileSync(outPath, "installer of an earlier run");
    await assert.rejects(packWinSfx({ src: tmp, version: "1.2.3", outPath, signer: refused, tools: fakeSfxTools(early) }), /Authenticode signing still failing/);
    assert.deepEqual(early.map((e) => e.step), ["build-stub", "build-packer"]);
    assert.ok(!fs.existsSync(outPath));
  })));

test("packWinSfx starts nothing while the Certum credentials are still in the environment", () =>
  withTmp(async (tmp) => {
    const saved = Object.fromEntries(CREDENTIAL_ENV_KEYS.map((key) => [key, process.env[key]]));
    const events = [];
    try {
      for (const key of CREDENTIAL_ENV_KEYS) delete process.env[key];
      process.env.CERTUM_SIMPLYSIGN_TOTP_SECRET = SEED;
      process.env[STOREPASS_ENV] = `${USER}|${SEED}`;
      const outPath = path.join(tmp, "Zan-Setup.exe");
      fs.writeFileSync(outPath, "installer of an earlier run");
      await assert.rejects(
        packWinSfx({ src: tmp, version: "1.2.3", outPath, tools: fakeSfxTools(events) }),
        (err) => /take CERTUM_SIMPLYSIGN_TOTP_SECRET, ZAN_JSIGN_STOREPASS out of it first/.test(err.message) && !err.message.includes(SEED),
      );
      assert.deepEqual(events, []);
      assert.ok(!fs.existsSync(outPath));
    } finally {
      for (const key of CREDENTIAL_ENV_KEYS) {
        if (saved[key] === undefined) delete process.env[key];
        else process.env[key] = saved[key];
      }
    }
  }));

test("release.yml signs on the Windows job from the release environment's secrets with a Jsign pinned by commit", () => {
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const winJob = yml.slice(yml.indexOf("\n  windows-x64:"), yml.indexOf("\n  publish-release:"));
  assert.ok(
    winJob.includes("\n    environment: ${{ needs.resolve-version.outputs.win_signing_required == 'true' && 'release' || '' }}\n"),
    "windows-x64 enters the release environment exactly when its artifacts must be signed",
  );
  const resolveJob = yml.slice(yml.indexOf("\n  resolve-version:"), yml.indexOf("\n  test-updater:"));
  assert.ok(resolveJob.includes("\n      win_signing_required: ${{ steps.winsign.outputs.required }}\n"));
  assert.ok(resolveJob.includes("\n        id: winsign\n") && resolveJob.includes("run: node scripts/release/win-signing-gate.mjs required\n"));
  assert.ok(/\n  JSIGN_REV: [0-9a-f]{40}\n/.test(yml), "Jsign must be pinned by a full commit SHA");
  assert.ok(winJob.includes('fetch -q --depth 1 https://github.com/ebourg/jsign.git "$JSIGN_REV"'));
  assert.ok(winJob.includes('rev-parse HEAD)" = "$JSIGN_REV"'), "the built Jsign commit is checked against the pin");
  for (const name of ["CERTUM_SIMPLYSIGN_USER", "CERTUM_SIMPLYSIGN_TOTP_SECRET", "CERTUM_SIMPLYSIGN_CARD", "CERTUM_SIMPLYSIGN_ALIAS"]) {
    assert.ok(winJob.includes(`${name}: \${{ secrets.${name} }}`), `windows-x64 must read ${name} from secrets`);
  }
  assert.ok(!/CERTUM_SIMPLYSIGN_[A-Z_]+: \$\{\{ secrets\./.test(yml.replace(winJob, "")), "the Certum credentials stay on the Windows job");
  assert.ok(winJob.includes("--require-signing"), "a signing release build must fail closed");
  assert.ok(winJob.includes("ZAN_JSIGN_JAR"));
  assert.ok(!/actions\/cache[^\n]*\n(?:[^\n]*\n){0,4}[^\n]*jsign/i.test(winJob) && !winJob.includes("jsign-cache"), "the Jsign jar is built from the pinned source on every run, never restored from a cache");

  assert.ok(winJob.includes(`\n    name: ${WINDOWS_JOB}\n`), "win-signing-gate.mjs looks the Windows job up by this name");
  assert.ok(winJob.includes(`\n      - name: ${SIGNATURE_CHECK_STEP}\n        if: steps.winsign.outputs.enabled == '1'\n`));
  assert.ok(winJob.includes("node scripts/release/sign-win.mjs --verify"), "the installed files are checked with the packaging script's own policy");
  for (const rel of ["Uninstall.exe", "ZanLauncher.exe", "Application/chrome.exe", "Application/zan_invar_shell.dll", "Application/zan-updater.exe"]) {
    assert.ok(winJob.includes(`"\${INSTALL_DIR}/${rel}"`), `${rel} must be there to be verified`);
  }
  const gateEnv = "INPUT_PUBLISH_RELEASE: ${{ inputs.publish_release }}\n          INPUT_REQUIRE_WIN_SIGNING: ${{ inputs.require_win_signing }}\n";
  assert.ok(winJob.includes(`${gateEnv}        run: node scripts/release/win-signing-gate.mjs build\n`));
  const publishJob = yml.slice(yml.indexOf("\n  publish-release:"));
  assert.ok(publishJob.includes(gateEnv) && publishJob.includes('node scripts/release/win-signing-gate.mjs reuse "${RUNNER_TEMP}/reused-run-jobs.json"'));
  assert.ok(resolveJob.includes(gateEnv));
  assert.equal(yml.split("win-signing-gate.mjs").length, 4, "one rule, asked for the environment, by the build and by the reuse path");
  assert.ok(yml.includes("scripts/release/sign-win.test.mjs"), "release.yml must run the signing unit tests");
  const ci = fs.readFileSync(path.join(rootDir, ".github/workflows/ci.yml"), "utf8");
  assert.ok(ci.includes("scripts/release/sign-win.test.mjs") && ci.includes("node --check scripts/release/sign-win.mjs"));
});
