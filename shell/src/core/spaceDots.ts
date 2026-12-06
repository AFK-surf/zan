import type { SpaceItem } from "./types";

export const SPACE_DOT_PITCH_WIDE = 32;
export const SPACE_DOT_PITCH_COMPACT = 16;
export const SPACE_DOT_MAX_VIS = 7;

export interface SpaceDotMetric {
  id: string;
  centerX: number;
  scale: number;
  alpha: number;
  interactive: boolean;
  visCount: number;
  pitch: number;
}

// 1:1 port of `space_dot_metrics` in Farview `shell_frame.pion`
export function spaceDotMetrics(spaces: SpaceItem[], activeId: string, targetId: string): SpaceDotMetric {
  const total = spaces.length;
  const activeIdx = spaces.findIndex((s) => s.id === activeId);
  const targetIdx = spaces.findIndex((s) => s.id === targetId);
  const remCount = activeIdx >= 0 ? total - 1 : total;

  if (remCount <= 0 || targetIdx < 0) {
    return { id: targetId, centerX: 16, scale: 0, alpha: 0, interactive: false, visCount: 0, pitch: SPACE_DOT_PITCH_WIDE };
  }

  const compact = remCount >= 5;
  const pitch = compact ? SPACE_DOT_PITCH_COMPACT : SPACE_DOT_PITCH_WIDE;
  const visCount = Math.min(remCount, SPACE_DOT_MAX_VIS);
  const anchorRaw = activeIdx < 0 ? 0 : Math.min(activeIdx, remCount - 1);
  const maxStart = remCount - visCount;
  let winStart = anchorRaw - Math.floor(visCount / 2);
  if (winStart < 0) winStart = 0;
  if (winStart > maxStart) winStart = maxStart;

  if (targetIdx === activeIdx) {
    const boundaryRel = activeIdx - 0.5 - winStart;
    return {
      id: targetId,
      centerX: 16 + boundaryRel * pitch,
      scale: 0,
      alpha: 0,
      interactive: false,
      visCount,
      pitch,
    };
  }

  const remIdx = activeIdx >= 0 && targetIdx > activeIdx ? targetIdx - 1 : targetIdx;
  const rel = remIdx - winStart;
  const centerX = 16 + rel * pitch;

  if (rel < 0 || rel >= visCount) {
    return { id: targetId, centerX, scale: 0, alpha: 0, interactive: false, visCount, pitch };
  }

  if (remCount <= 5) {
    return { id: targetId, centerX, scale: 1, alpha: 1, interactive: true, visCount, pitch };
  }

  const leftTaper = winStart > 0 || anchorRaw >= 3;
  const rightTaper = winStart + visCount < remCount || anchorRaw <= remCount - 4;

  if (leftTaper && rel === 0) {
    return { id: targetId, centerX, scale: 0.45, alpha: 0.52, interactive: true, visCount, pitch };
  }
  if (leftTaper && rel === 1) {
    return { id: targetId, centerX, scale: 0.72, alpha: 0.76, interactive: true, visCount, pitch };
  }
  if (rightTaper && rel === visCount - 1) {
    return { id: targetId, centerX, scale: 0.45, alpha: 0.52, interactive: true, visCount, pitch };
  }
  if (rightTaper && rel === visCount - 2) {
    return { id: targetId, centerX, scale: 0.72, alpha: 0.76, interactive: true, visCount, pitch };
  }
  return { id: targetId, centerX, scale: 1, alpha: 1, interactive: true, visCount, pitch };
}

export function spaceCarouselWidth(spaces: SpaceItem[], activeId: string): number {
  const hasActive = spaces.some((s) => s.id === activeId);
  const rem = hasActive ? spaces.length - 1 : spaces.length;
  if (rem <= 0) return 0;
  const vc = Math.min(rem, SPACE_DOT_MAX_VIS);
  const pitch = rem >= 5 ? SPACE_DOT_PITCH_COMPACT : SPACE_DOT_PITCH_WIDE;
  return (vc - 1) * pitch + 32;
}
