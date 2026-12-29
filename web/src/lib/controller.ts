/** PS4 browser UA token detection; `?controller=1`/`0` forces the controller-only interface on/off. */
const PS4_BROWSER = /PlayStation 4\b/i;

function query(name: string): string | null {
  if (typeof window === "undefined") return null;
  try {
    return new URLSearchParams(window.location.search).get(name);
  } catch {
    return null;
  }
}

export function isPs4Browser(): boolean {
  return typeof navigator !== "undefined" && PS4_BROWSER.test(navigator.userAgent);
}

export function controllerModeEnabled(): boolean {
  const override = query("controller");
  if (override === "1") return true;
  if (override === "0") return false;
  return isPs4Browser();
}

export function inputDebugEnabled(): boolean {
  return query("inputdebug") === "1";
}

/** Adds the root marker for the controller-only CSS rules; call once before the first render. */
export function initializeControllerMode(): void {
  if (typeof document === "undefined") return;
  document.documentElement.dataset.controller = controllerModeEnabled() ? "true" : "false";
}
