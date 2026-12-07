import type { ZanProfileInfo } from "./types";

/** Profile names are single-line; collapse whitespace and cap length like Chromium's profile picker. */
export const PROFILE_NAME_MAX = 50;

export function normalizeProfileName(raw: string): string {
  return String(raw ?? "")
    .replace(/\s+/g, " ")
    .trim()
    .slice(0, PROFILE_NAME_MAX);
}

/**
 * Returns a user-facing validation message, or "" when `raw` can be submitted.
 * `selfId` excludes the profile being renamed from the duplicate check.
 */
export function profileNameError(raw: string, profiles: readonly ZanProfileInfo[], selfId?: string): string {
  const name = normalizeProfileName(raw);
  if (!name) return "Enter a name";
  const lower = name.toLocaleLowerCase();
  if (profiles.some((p) => p.id !== selfId && p.name.trim().toLocaleLowerCase() === lower)) {
    return `A profile named "${name}" already exists`;
  }
  return "";
}

/** Settings list order: the window's active profile first, then the rest by name. Hides Guest/Incognito. */
export function sortProfilesForSettings(profiles: readonly ZanProfileInfo[], activeId: string): ZanProfileInfo[] {
  return profiles
    .filter((p) => !p.isGuest && !p.isIncognito && !p.isOffTheRecord)
    .slice()
    .sort((a, b) => {
      if (a.id === activeId) return -1;
      if (b.id === activeId) return 1;
      return a.name.localeCompare(b.name);
    });
}

/** Two-letter monogram for a profile avatar ("Client A" -> "CA", "Default" -> "D"). */
export function profileMonogram(name: string): string {
  const words = normalizeProfileName(name).split(" ").filter(Boolean);
  if (words.length === 0) return "?";
  if (words.length === 1) return Array.from(words[0])[0].toUpperCase();
  return (Array.from(words[0])[0] + Array.from(words[1])[0]).toUpperCase();
}
