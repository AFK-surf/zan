import React, { useState } from "react";
import {
  AlertCircle,
  AlertTriangle,
  Archive,
  ArrowRight,
  Bookmark,
  Camera,
  Check,
  CheckCircle2,
  ChevronDown,
  ChevronLeft,
  ChevronRight,
  Clock,
  Command,
  Copy,
  Download,
  ExternalLink,
  File,
  FileCode2,
  FileText,
  Folder,
  Globe,
  Image,
  Info,
  Layers,
  LayoutGrid,
  Lock,
  Minus,
  Moon,
  MoreHorizontal,
  Palette,
  PanelLeft,
  PanelRight,
  Pause,
  PictureInPicture2,
  Pin,
  Play,
  Plus,
  Puzzle,
  RotateCw,
  Search,
  Settings,
  ShieldAlert,
  SlidersHorizontal,
  Sparkles,
  Star,
  Sun,
  Terminal,
  Trash2,
  UsersRound,
  Undo2,
  Video,
  Volume2,
  VolumeX,
  X,
  Zap,
} from "lucide-react";
import { shellSiteLetterGround, shellSiteMonogram, shellTileHost, shellUrlParts } from "../core/theme";

const ICON_MAP: Record<string, React.ComponentType<{ size?: number; strokeWidth?: number; className?: string }>> = {
  "panel-left": PanelLeft,
  "panel-right": PanelRight,
  "chevron-left": ChevronLeft,
  "chevron-right": ChevronRight,
  "chevron-down": ChevronDown,
  refresh: RotateCw,
  close: X,
  lock: Lock,
  shield: ShieldAlert,
  search: Search,
  bookmark: Bookmark,
  star: Star,
  "file-text": FileText,
  "file-code": FileCode2,
  file: File,
  image: Image,
  video: Video,
  download: Download,
  sparkles: Sparkles,
  sliders: SlidersHorizontal,
  settings: Settings,
  "more-horizontal": MoreHorizontal,
  plus: Plus,
  minus: Minus,
  folder: Folder,
  play: Play,
  pause: Pause,
  volume: Volume2,
  "volume-mute": VolumeX,
  globe: Globe,
  copy: Copy,
  "external-link": ExternalLink,
  sun: Sun,
  moon: Moon,
  command: Command,
  pin: Pin,
  pip: PictureInPicture2,
  check: Check,
  zap: Zap,
  layers: Layers,
  "layout-grid": LayoutGrid,
  clock: Clock,
  archive: Archive,
  palette: Palette,
  puzzle: Puzzle,
  trash: Trash2,
  undo: Undo2,
  "arrow-right": ArrowRight,
  camera: Camera,
  terminal: Terminal,
  info: Info,
  "alert-circle": AlertCircle,
  "alert-triangle": AlertTriangle,
  "check-circle": CheckCircle2,
  users: UsersRound,
};

export function ShellIcon({
  name,
  size = 16,
  filled = false,
  className,
}: {
  name: string;
  size?: number;
  filled?: boolean;
  className?: string;
}) {
  const Comp = ICON_MAP[name] || Globe;
  return (
    <Comp
      size={size}
      strokeWidth={1.85}
      className={className}
      {...(filled ? { fill: "currentColor" } : {})}
    />
  );
}

// SiteTile: loads real Chromium `chrome://favicon2` when inside the native host,
// falling back deterministically to Farview's 4.5:1 per-host color monogram tile.
export function SiteTile({
  url,
  size = 16,
  loading = false,
  isNativeHost = false,
  favIconUrl,
}: {
  url: string;
  size?: number;
  loading?: boolean;
  isNativeHost?: boolean;
  favIconUrl?: string;
}) {
  const [failedSrc, setFailedSrc] = useState("");

  if (loading) {
    return (
      <span
        className="zan-site-tile"
        style={{ width: size, height: size, borderRadius: size <= 16 ? 4 : size <= 24 ? 6 : 8 }}
      >
        <span className="zan-spinner" />
      </span>
    );
  }

  const { host } = shellUrlParts(url);
  const tileHost = shellTileHost(host || url);
  const letter = shellSiteMonogram(tileHost);
  const bg = shellSiteLetterGround(tileHost);
  const radius = size <= 16 ? 4 : size <= 24 ? 6 : 8;
  const fontSize = size <= 16 ? 10 : size <= 20 ? 11 : 12;

  const candidateSrc =
    favIconUrl ||
    (url.startsWith("https://") || url.startsWith("http://")
      ? `chrome://favicon2/?size=32&scaleFactor=2x&allowGoogleServerFallback=0&pageUrl=${encodeURIComponent(url)}`
      : "");
  const canUseChromeFavicon = isNativeHost && Boolean(candidateSrc) && failedSrc !== candidateSrc;

  if (canUseChromeFavicon) {
    return (
      <span
        className="zan-site-tile"
        style={{
          width: size,
          height: size,
          borderRadius: radius,
          background: "var(--mono-tile-bg)",
        }}
      >
        <img src={candidateSrc} alt="" onError={() => setFailedSrc(candidateSrc)} />
      </span>
    );
  }

  return (
    <span
      className="zan-site-tile"
      style={{
        width: size,
        height: size,
        borderRadius: radius,
        background: bg,
        fontSize,
      }}
      aria-hidden="true"
    >
      {letter}
    </span>
  );
}
