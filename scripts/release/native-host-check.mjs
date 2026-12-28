import fs from "node:fs";
import path from "node:path";

export const NATIVE_GPU_HOST_MARKER = "ZAN_DEFAULT_NATIVE_GPU_V1";

const CPU_TYPE_ARM64 = 0x0100000c;
const MH_DYLIB = 6;
const IMAGE_FILE_MACHINE_AMD64 = 0x8664;
const IMAGE_FILE_DLL = 0x2000;

export function fileContainsMarkerInRange(
  filePath,
  marker = NATIVE_GPU_HOST_MARKER,
  startOffset = 0,
  length = null,
) {
  if (!filePath || !fs.existsSync(filePath) || !fs.statSync(filePath).isFile()) {
    return false;
  }
  const st = fs.statSync(filePath);
  const endOffset = length === null ? st.size : Math.min(st.size, startOffset + length);
  if (startOffset < 0 || startOffset >= endOffset) return false;

  const needle = Buffer.from(marker, "utf8");
  const chunkSize = 8 * 1024 * 1024;
  const overlap = Math.max(needle.length - 1, 0);
  const fd = fs.openSync(filePath, "r");
  try {
    const buf = Buffer.allocUnsafe(chunkSize + overlap);
    let carry = 0;
    let pos = startOffset;
    while (pos < endOffset) {
      const toRead = Math.min(chunkSize, endOffset - pos);
      const n = fs.readSync(fd, buf, carry, toRead, pos);
      if (n <= 0) return false;
      pos += n;
      const total = carry + n;
      if (buf.subarray(0, total).indexOf(needle) >= 0) {
        return true;
      }
      if (overlap > 0 && total >= overlap) {
        buf.copy(buf, 0, total - overlap, total);
        carry = overlap;
      } else {
        carry = total;
      }
    }
    return false;
  } finally {
    fs.closeSync(fd);
  }
}

export function fileContainsMarker(filePath, marker = NATIVE_GPU_HOST_MARKER) {
  return fileContainsMarkerInRange(filePath, marker, 0, null);
}

function readMachOHeader64(fd, offset) {
  const hdr = Buffer.alloc(32);
  if (fs.readSync(fd, hdr, 0, 32, offset) < 32) return null;
  const magic = hdr.readUInt32BE(0);
  if (magic === 0xcffaedfe) {
    return {
      isLE: true,
      cpuType: hdr.readUInt32LE(4),
      fileType: hdr.readUInt32LE(12),
      ncmds: hdr.readUInt32LE(16),
      sizeofcmds: hdr.readUInt32LE(20),
    };
  }
  if (magic === 0xfeedfacf) {
    return {
      isLE: false,
      cpuType: hdr.readUInt32BE(4),
      fileType: hdr.readUInt32BE(12),
      ncmds: hdr.readUInt32BE(16),
      sizeofcmds: hdr.readUInt32BE(20),
    };
  }
  return null;
}

/**
 * Locates the exact `{ offset, size, fileType }` of the `arm64` slice inside a
 * 64-bit Mach-O or Universal Fat binary; returns `null` for non-Mach-O or x86_64-only files.
 */
function findMachOArm64Slice(fd, fileSize) {
  const hdr = Buffer.alloc(4096);
  const n = fs.readSync(fd, hdr, 0, hdr.length, 0);
  if (n < 32) return null;
  const magic = hdr.readUInt32BE(0);
  if (magic === 0xcffaedfe || magic === 0xfeedfacf) {
    const info = readMachOHeader64(fd, 0);
    if (!info || info.cpuType !== CPU_TYPE_ARM64) return null;
    return { offset: 0, size: fileSize, ...info };
  }
  if (magic === 0xcafebabe || magic === 0xbebafeca) {
    // Fat header is big-endian on disk.
    const nfat = Math.min(hdr.readUInt32BE(4), 16);
    for (let i = 0; i < nfat; i++) {
      const off = 8 + i * 20;
      if (off + 20 > n) break;
      const sliceCpu = hdr.readUInt32BE(off);
      const sliceOffset = hdr.readUInt32BE(off + 8);
      const sliceSize = hdr.readUInt32BE(off + 12);
      if (sliceCpu !== CPU_TYPE_ARM64) continue;
      const info = readMachOHeader64(fd, sliceOffset);
      if (info && info.cpuType === CPU_TYPE_ARM64) {
        return { offset: sliceOffset, size: sliceSize, ...info };
      }
    }
  }
  return null;
}

// Thin 64- and 32-bit, universal, and universal with 64-bit offsets (fat64), each in both byte orders.
const MACHO_MAGICS = new Set([0xcffaedfe, 0xfeedfacf, 0xcefaedfe, 0xfeedface, 0xcafebabe, 0xbebafeca, 0xcafebabf, 0xbfbafeca]);

/**
 * The LC_UUID of the arm64 slice of a Mach-O file (thin or universal), as `dwarfdump --uuid` prints it. A dSYM's
 * DWARF file carries the UUID of the binary it was made from, which is how a debugger or Sentry pairs the two.
 * Returns null for a file that is not Mach-O and "" for a Mach-O without an arm64 slice or without LC_UUID.
 */
export function readMachOUuid(binPath) {
  const fileSize = fs.statSync(binPath).size;
  const fd = fs.openSync(binPath, "r");
  try {
    const magic = Buffer.alloc(4);
    if (fs.readSync(fd, magic, 0, 4, 0) < 4 || !MACHO_MAGICS.has(magic.readUInt32BE(0))) return null;
    const slice = findMachOArm64Slice(fd, fileSize);
    if (!slice || slice.ncmds === 0 || slice.sizeofcmds === 0 || slice.sizeofcmds > 1024 * 1024) return "";
    const readU32 = (b, off) => (slice.isLE ? b.readUInt32LE(off) : b.readUInt32BE(off));
    const cmdBuf = Buffer.alloc(slice.sizeofcmds);
    const n = fs.readSync(fd, cmdBuf, 0, slice.sizeofcmds, slice.offset + 32);
    for (let i = 0, pos = 0; i < slice.ncmds && pos + 8 <= n; i++) {
      const cmd = readU32(cmdBuf, pos);
      const cmdsize = readU32(cmdBuf, pos + 4);
      if (cmdsize < 8 || pos + cmdsize > n) break;
      if (cmd === 0x1b && cmdsize >= 24) {
        const hex = cmdBuf.subarray(pos + 8, pos + 24).toString("hex").toUpperCase();
        return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`;
      }
      pos += cmdsize;
    }
    return "";
  } finally {
    fs.closeSync(fd);
  }
}

/**
 * The size in bytes of one section of the arm64 slice of a Mach-O file, as its segment load command states it
 * (`__DWARF`, `__debug_line` of a dSYM's DWARF file is its line table: empty, and addresses get no file or line).
 * Returns 0 when the file has no such section, and null when it is not Mach-O with an arm64 slice.
 */
export function readMachOSectionSize(binPath, segmentName, sectionName) {
  const fileSize = fs.statSync(binPath).size;
  const fd = fs.openSync(binPath, "r");
  try {
    const slice = findMachOArm64Slice(fd, fileSize);
    if (!slice || slice.ncmds === 0 || slice.sizeofcmds === 0 || slice.sizeofcmds > 1024 * 1024) return null;
    const readU32 = (b, off) => (slice.isLE ? b.readUInt32LE(off) : b.readUInt32BE(off));
    const readU64 = (b, off) => Number(slice.isLE ? b.readBigUInt64LE(off) : b.readBigUInt64BE(off));
    const name = (b, off) => {
      const raw = b.subarray(off, off + 16);
      const nul = raw.indexOf(0);
      return (nul >= 0 ? raw.subarray(0, nul) : raw).toString("latin1");
    };
    const cmdBuf = Buffer.alloc(slice.sizeofcmds);
    const n = fs.readSync(fd, cmdBuf, 0, slice.sizeofcmds, slice.offset + 32);
    for (let i = 0, pos = 0; i < slice.ncmds && pos + 8 <= n; i++) {
      const cmd = readU32(cmdBuf, pos);
      const cmdsize = readU32(cmdBuf, pos + 4);
      if (cmdsize < 8 || pos + cmdsize > n) break;
      if (cmd === 0x19 && cmdsize >= 72 && name(cmdBuf, pos + 8) === segmentName) {
        const nsects = readU32(cmdBuf, pos + 64);
        for (let s = 0, at = pos + 72; s < nsects && at + 80 <= pos + cmdsize; s++, at += 80) {
          if (name(cmdBuf, at) === sectionName) return readU64(cmdBuf, at + 40);
        }
      }
      pos += cmdsize;
    }
    return 0;
  } finally {
    fs.closeSync(fd);
  }
}

function readPeHeader(fd) {
  const dos = Buffer.alloc(64);
  if (fs.readSync(fd, dos, 0, 64, 0) < 64) return null;
  if (dos[0] !== 0x4d || dos[1] !== 0x5a) return null;
  const peOffset = dos.readUInt32LE(0x3c);
  const peBuf = Buffer.alloc(24);
  if (fs.readSync(fd, peBuf, 0, 24, peOffset) < 24) return null;
  if (peBuf.toString("ascii", 0, 4) !== "PE\0\0") return null;
  return {
    machine: peBuf.readUInt16LE(4),
    characteristics: peBuf.readUInt16LE(22),
  };
}

function readMacPlistBundleVersion(appDir) {
  const plistPath = path.join(appDir, "Contents", "Info.plist");
  if (!fs.existsSync(plistPath)) return "";
  try {
    const raw = fs.readFileSync(plistPath, "utf8");
    const m = raw.match(/<key>CFBundleShortVersionString<\/key>\s*<string>([^<]+)<\/string>/);
    return m ? m[1].trim() : "";
  } catch {
    return "";
  }
}

/**
 * Extracts `LC_LOAD_DYLIB` paths strictly from the `arm64` slice of a Mach-O
 * 64-bit or Universal Fat binary (never reading x86_64 slices).
 */
export function readMachOLoadDylibs(binPath) {
  if (!binPath || !fs.existsSync(binPath) || !fs.statSync(binPath).isFile()) return [];
  const fileSize = fs.statSync(binPath).size;
  const fd = fs.openSync(binPath, "r");
  try {
    const slice = findMachOArm64Slice(fd, fileSize);
    if (!slice || slice.ncmds === 0 || slice.sizeofcmds === 0 || slice.sizeofcmds > 1024 * 1024) {
      return [];
    }
    const readU32 = (b, off) => (slice.isLE ? b.readUInt32LE(off) : b.readUInt32BE(off));
    const cmdBuf = Buffer.alloc(slice.sizeofcmds);
    const n = fs.readSync(fd, cmdBuf, 0, slice.sizeofcmds, slice.offset + 32);
    const dylibs = [];
    let pos = 0;
    for (let i = 0; i < slice.ncmds && pos + 8 <= n; i++) {
      const cmd = readU32(cmdBuf, pos);
      const cmdsize = readU32(cmdBuf, pos + 4);
      if (cmdsize < 8 || pos + cmdsize > n) break;
      if ((cmd === 0x0c || cmd === 0x80000018 || cmd === 0x8000001f) && cmdsize >= 24) {
        const nameOff = readU32(cmdBuf, pos + 8);
        if (nameOff >= 24 && nameOff < cmdsize) {
          const raw = cmdBuf.subarray(pos + nameOff, pos + cmdsize);
          const nul = raw.indexOf(0);
          const name = (nul >= 0 ? raw.subarray(0, nul) : raw).toString("utf8");
          if (name) dylibs.push(name);
        }
      }
      pos += cmdsize;
    }
    return dylibs;
  } finally {
    fs.closeSync(fd);
  }
}

function findWinManifestVersion(rootDir) {
  try {
    const manifests = fs
      .readdirSync(rootDir)
      .filter((n) => /^\d+\.\d+\.\d+\.\d+\.manifest$/i.test(n))
      .sort();
    if (manifests.length === 1) {
      return manifests[0].replace(/\.manifest$/i, "");
    }
  } catch {}
  return "";
}

/**
 * Resolves ONLY the active host executable / main framework binary that Chromium's
 * launcher actually loads (never trusting stale `Versions/Current` over the launcher's
 * arm64 `LC_LOAD_DYLIB` or `Info.plist`, and never scanning arbitrary Windows subdirs).
 */
export function resolveHostBinaryCandidates(targetPath, platform = process.platform) {
  const resolved = path.resolve(targetPath);
  const candidates = [];
  if (!fs.existsSync(resolved)) return candidates;

  const st = fs.statSync(resolved);
  if (st.isFile()) {
    candidates.push(resolved);
    if (platform === "darwin" && resolved.includes(".app/Contents/MacOS/")) {
      const appDir = resolved.slice(0, resolved.indexOf(".app/Contents/MacOS/") + 4);
      candidates.push(...resolveHostBinaryCandidates(appDir, platform));
    }
    if (platform === "win32" && path.basename(resolved).toLowerCase() === "chrome.exe") {
      candidates.push(...resolveHostBinaryCandidates(path.dirname(resolved), platform));
    }
    return [...new Set(candidates)];
  }

  if (platform === "darwin") {
    const macBin = path.join(resolved, "Contents", "MacOS", "Chromium");
    let resolvedViaLoadCmd = false;
    if (fs.existsSync(macBin) && fs.statSync(macBin).isFile()) {
      const macDir = path.dirname(macBin);
      const loadDylibs = readMachOLoadDylibs(macBin);
      for (const dl of loadDylibs) {
        if (!dl.includes(".framework/") || dl.includes("/Libraries/")) continue;
        let full = dl;
        if (dl.startsWith("@executable_path/")) {
          full = path.resolve(macDir, dl.slice("@executable_path/".length));
        } else if (dl.startsWith("@loader_path/")) {
          full = path.resolve(macDir, dl.slice("@loader_path/".length));
        }
        if (fs.existsSync(full) && fs.statSync(full).isFile()) {
          candidates.push(fs.realpathSync(full));
          resolvedViaLoadCmd = true;
        }
      }
    }

    if (!resolvedViaLoadCmd) {
      const fwRoot = path.join(resolved, "Contents", "Frameworks");
      const plistVer = readMacPlistBundleVersion(resolved);
      if (fs.existsSync(fwRoot)) {
        for (const fw of fs.readdirSync(fwRoot)) {
          if (!fw.endsWith(".framework")) continue;
          const fwName = fw.slice(0, -".framework".length);
          const versionsDir = path.join(fwRoot, fw, "Versions");
          if (!fs.existsSync(versionsDir)) continue;
          if (plistVer) {
            const plistBin = path.join(versionsDir, plistVer, fwName);
            if (fs.existsSync(plistBin) && fs.statSync(plistBin).isFile()) {
              candidates.push(plistBin);
            }
            continue;
          }
          const currentBin = path.join(versionsDir, "Current", fwName);
          if (fs.existsSync(currentBin) && fs.statSync(currentBin).isFile()) {
            candidates.push(fs.realpathSync(currentBin));
            continue;
          }
          const verDirs = fs
            .readdirSync(versionsDir, { withFileTypes: true })
            .filter((d) => d.isDirectory() && d.name !== "Current");
          if (verDirs.length === 1) {
            const soleBin = path.join(versionsDir, verDirs[0].name, fwName);
            if (fs.existsSync(soleBin) && fs.statSync(soleBin).isFile()) {
              candidates.push(soleBin);
            }
          }
        }
      }
    }
    if (fs.existsSync(macBin) && fs.statSync(macBin).isFile()) candidates.push(macBin);
  } else {
    const rootDll = path.join(resolved, "chrome.dll");
    const rootExe = path.join(resolved, "chrome.exe");
    if (fs.existsSync(rootDll) && fs.statSync(rootDll).isFile()) {
      candidates.push(rootDll);
    } else {
      const manifestVer = findWinManifestVersion(resolved);
      if (manifestVer) {
        const verDll = path.join(resolved, manifestVer, "chrome.dll");
        if (fs.existsSync(verDll) && fs.statSync(verDll).isFile()) {
          candidates.push(verDll);
        }
      }
    }
    if (fs.existsSync(rootExe) && fs.statSync(rootExe).isFile()) {
      candidates.push(rootExe);
    }
  }
  return [...new Set(candidates)];
}

function assertBinaryMatchesTargetArch(filePath, platform) {
  const st = fs.statSync(filePath);
  const fd = fs.openSync(filePath, "r");
  try {
    if (platform === "darwin") {
      const slice = findMachOArm64Slice(fd, st.size);
      if (!slice) {
        throw new Error(
          `Chromium host binary at "${filePath}" lacks a macOS arm64 Mach-O slice (darwin-arm64 package requires arm64).`,
        );
      }
      return slice;
    }
    if (platform === "win32") {
      const pe = readPeHeader(fd);
      if (!pe || pe.machine !== IMAGE_FILE_MACHINE_AMD64) {
        throw new Error(
          `Chromium host binary at "${filePath}" is not a Windows x64 PE binary (got machine ${pe ? `0x${pe.machine.toString(16)}` : "non-PE"}; win32-x64 package requires 0x8664).`,
        );
      }
      return pe;
    }
    return null;
  } finally {
    fs.closeSync(fd);
  }
}

export function assertNativeGpuHost(targetPath, platform = process.platform, marker = NATIVE_GPU_HOST_MARKER) {
  const candidates = resolveHostBinaryCandidates(targetPath, platform);
  if (candidates.length === 0) {
    throw new Error(`No active Chromium host binary found at "${targetPath}".`);
  }

  // Every active host binary (launcher + main framework/DLL) must match the target architecture.
  const slicesByCand = new Map();
  for (const cand of candidates) {
    slicesByCand.set(cand, assertBinaryMatchesTargetArch(cand, platform));
  }

  for (const cand of candidates) {
    if (platform === "darwin") {
      const slice = slicesByCand.get(cand);
      if (slice && fileContainsMarkerInRange(cand, marker, slice.offset, slice.size)) {
        return cand;
      }
    } else if (fileContainsMarker(cand, marker)) {
      return cand;
    }
  }
  throw new Error(
    `Chromium host at "${targetPath}" lacks required native GPU capability marker ${marker} in its target-architecture binary ` +
      `(checked ${candidates.length} active binary candidate(s)). ` +
      `It either predates Stage 3C or is plain upstream Chromium without Zan native GPU UI. ` +
      `Pass --chromium-app / --chromium-dir pointing at a Stage 3C+ build or update engine-manifest.json first.`,
  );
}

/**
 * Resolves the engine version string written into `zan-version.json` so explicit
 * `--chromium-app` / `--chromium-dir` overrides never mislabel themselves with a
 * stale pinned `engine-manifest.json` version.
 */
export function resolveHostEngineVersion(hostPath, platform, { explicitVersion = "", isOverride = false, manifestEngineVersion = "" } = {}) {
  if (explicitVersion) return explicitVersion;
  if (!isOverride) return manifestEngineVersion;
  if (platform === "darwin") {
    const plistVer = readMacPlistBundleVersion(hostPath);
    if (plistVer) return `override-m${plistVer}`;
  } else if (platform === "win32") {
    const manifestVer = findWinManifestVersion(hostPath);
    if (manifestVer) return `override-m${manifestVer}`;
  }
  return `override-${path.basename(path.resolve(hostPath))}`;
}

/**
 * Validates that a staged native GPU UI library matches the target OS/architecture shared library format:
 * - win32: PE x64 (`Machine === 0x8664`) with `IMAGE_FILE_DLL` (`0x2000`)
 * - darwin: Mach-O 64-bit or Universal Fat containing an `arm64` (`0x0100000c`) `MH_DYLIB` (`6`) slice
 */
export function assertNativeInvarLib(libPath, platform = process.platform) {
  if (!libPath || !fs.existsSync(libPath) || !fs.statSync(libPath).isFile()) {
    throw new Error(`Missing native GPU UI library at ${libPath || "(unset)"}`);
  }
  const st = fs.statSync(libPath);
  const fd = fs.openSync(libPath, "r");
  try {
    if (st.size < 28) {
      throw new Error(`Native GPU UI library at "${libPath}" is truncated (${st.size} bytes).`);
    }
    if (platform === "win32") {
      const pe = readPeHeader(fd);
      if (!pe) {
        throw new Error(`Native GPU UI library at "${libPath}" is not a Windows PE binary.`);
      }
      if (pe.machine !== IMAGE_FILE_MACHINE_AMD64) {
        throw new Error(
          `Native GPU UI library at "${libPath}" has PE machine 0x${pe.machine.toString(16)}, expected x64 (0x8664).`,
        );
      }
      if ((pe.characteristics & IMAGE_FILE_DLL) === 0) {
        throw new Error(
          `Native GPU UI library at "${libPath}" is a Windows PE executable, not a DLL (missing IMAGE_FILE_DLL flag).`,
        );
      }
      return libPath;
    }
    if (platform === "darwin") {
      const slice = findMachOArm64Slice(fd, st.size);
      if (!slice || slice.fileType !== MH_DYLIB) {
        throw new Error(
          `Native GPU UI library at "${libPath}" must be a macOS arm64 MH_DYLIB (rejecting executable or non-arm64 Mach-O).`,
        );
      }
      return libPath;
    }
    return libPath;
  } finally {
    fs.closeSync(fd);
  }
}
