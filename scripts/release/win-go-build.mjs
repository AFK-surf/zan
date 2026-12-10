// Builds one of Zan's Go Windows executables with the Zan icon and a filled-in
// VERSIONINFO block (FileDescription, ProductName, CompanyName, versions) linked
// in, so Explorer, Task Manager and third-party tools identify it as Zan.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const updaterDir = path.resolve(scriptDir, "..", "..", "updater");

// `go build` only links a resource object that sits in the package directory
// (`-overlay` does not cover .syso files), so each build runs in its own
// throwaway copy of the module: the checkout is never written to, and two
// packaging runs from one checkout cannot link or delete each other's object.
// Same module path + -trimpath keeps the output byte-identical across copies.
export function buildWinGoExe({ pkg, out, ldflags, version, description, filename }) {
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-go-"));
  try {
    const mod = path.join(work, "updater");
    fs.cpSync(updaterDir, mod, { recursive: true });
    execFileSync(
      "go",
      [
        "run", "./cmd/zan-release-tool", "winres",
        "--pkg-dir", pkg,
        "--ico", path.join(scriptDir, "zan.ico"),
        "--version", version,
        "--description", description,
        "--filename", filename,
      ],
      { cwd: mod, stdio: "inherit" },
    );
    execFileSync("go", ["build", "-trimpath", "-ldflags", ldflags, "-o", path.resolve(out), pkg], {
      cwd: mod,
      stdio: "inherit",
      env: { ...process.env, GOOS: "windows", GOARCH: "amd64", CGO_ENABLED: "0" },
    });
  } finally {
    fs.rmSync(work, { recursive: true, force: true });
  }
}
