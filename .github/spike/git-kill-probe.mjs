// SPIKE (never merged): what is left running on Windows after runGit's time limit kills `git`.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

const { runGit, GitTimeout } = await import(pathToFileURL(path.resolve("engine/scripts/patch-manifest.mjs")).href);
const ps = (cmd) => execFileSync("powershell", ["-NoProfile", "-NonInteractive", "-Command", cmd],
  { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], timeout: 60_000 }).trim();
const list = (mark) => ps(`Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -like '*${mark}*' -and $_.Name -ne 'powershell.exe' -and $_.Name -ne 'node.exe' } | ForEach-Object { "$($_.ProcessId) ppid=$($_.ParentProcessId) $($_.Name) path=$($_.ExecutablePath) cmd=$($_.CommandLine)" }`);
const where = (env) => { try { return execFileSync("where.exe", ["git"], { encoding: "utf8", env }).trim().split(/\r?\n/).join(" | "); } catch (e) { return `where failed: ${e.message}`; } };

console.log(`KILLPROBE node=${process.version} pid=${process.pid} where git: ${where(process.env)}`);
const root = "C:\\Program Files\\Git";
const cases = [["path-default", null], ["launcher-cmd", `${root}\\cmd`], ["wrapper-bin", `${root}\\bin`], ["real-mingw64", `${root}\\mingw64\\bin`]];
let n = 0;
for (const [name, dir] of cases) {
  n += 1;
  const mark = `sleep 4${n}`;
  if (dir && !fs.existsSync(path.join(dir, "git.exe"))) { console.log(`KILLPROBE case=${name} skipped: no ${dir}\\git.exe`); continue; }
  const pathKey = Object.keys(process.env).find((k) => k.toUpperCase() === "PATH") ?? "PATH";
  const env = dir ? { ...process.env, [pathKey]: `${dir};${process.env[pathKey]}` } : { ...process.env };
  console.log(`KILLPROBE case=${name} first git on PATH: ${where(env).split(" | ")[0]}`);
  const t0 = Date.now();
  let outcome = "returned";
  try {
    runGit(["-c", `alias.zanhang=!${mark}`, "zanhang"], { limitMs: 3000, env, encoding: "utf8" });
  } catch (err) {
    outcome = err instanceof GitTimeout ? `GitTimeout: ${err.message}` : `other error: ${err.code ?? ""} ${String(err.message).split("\n")[0]}`;
  }
  const ms = Date.now() - t0;
  console.log(`KILLPROBE case=${name} runGit ended after ${ms} ms (limit 3000 ms): ${outcome}`);
  const left = list(mark);
  console.log(`KILLPROBE case=${name} processes still alive right after:\n${left || "(none)"}`);
  const pids = left.split(/\r?\n/).map((l) => Number(l.split(" ")[0])).filter((p) => p > 0);
  const gitLeft = left.split(/\r?\n/).filter((l) => / git\.exe /.test(l)).length;
  console.log(`KILLPROBE case=${name} SUMMARY git_left=${gitLeft} all_left=${pids.length} run_ms=${ms}`);
  for (const pid of pids) { try { execFileSync("taskkill", ["/PID", String(pid), "/F"], { stdio: "ignore" }); } catch { /* already gone */ } }
  console.log(`KILLPROBE case=${name} after cleanup by exact pid: ${list(mark) || "(none)"}`);
}
