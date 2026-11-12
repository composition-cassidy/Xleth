// The one source for Xleth's neutral chrome (ui/DESIGN.md section 3). Dark, light
// and high-contrast are three rows of the same table; deriveTheme() builds every
// `--theme-ui-*` ramp and semantic token from the row a theme names (or the row it
// is inferred to belong to), so no shipped theme has to hand-write a surface.
//
// A ramp is expressed as signed lightness steps (HSL L, percentage points) from the
// theme's own base tokens, not as fixed hexes, so a custom theme that changes
// bg-surface or text still gets a coherent ramp. Hue and saturation are inherited
// from the base: a neutral base yields a neutral ramp.
//
//   g0   = bg-primary            ground, wells, the surround of the Preview
//   g1   = bg-surface            panel
//   g2/g3 = bg-surface + step    header, control (raised)
//   g4   = bg-surface + step     divider, DECORATIVE ONLY (< 3:1 by design)
//   ink  = text                  primary text
//   ink-2/ink-3/boundary = text + step   (always moving toward the surface)
//
// Contrast floors (checked per ramp in ui-kit/__tests__/themes.test.ts):
//   ink, ink-2, ink-3 >= 4.5:1 on g0..g3; boundary >= 3:1 on g0..g3 (>= 7:1 in hc);
//   every semantic text token >= 4.5:1 on g0..g3 (>= 7:1 in hc); rec is fills/glyphs
//   only (>= 3:1), rec-text is its text colour.

export type RampName = 'dark' | 'light' | 'hc';

export const RAMP_NAMES: ReadonlyArray<RampName> = ['dark', 'light', 'hc'];

export interface RampSpec {
  name: RampName;
  /** Which way "raised" goes. Used only to word editor hints; the steps carry the sign. */
  polarity: 'dark' | 'light';
  /** The base tokens this ramp ships with (a theme that omits a base gets these). */
  base: {
    '--theme-bg-primary': string;
    '--theme-bg-surface': string;
    '--theme-text': string;
    '--theme-accent': string;
    '--theme-danger': string;
  };
  /** Signed HSL-L steps in percentage points. */
  steps: {
    g2: number;
    g3: number;
    g4: number;
    ink2: number;
    ink3: number;
    boundary: number;
    /**
     * The arrangement's alternate bar groups: a step from the ground (g0), small enough to
     * stay a texture of the ground and never read as a surface (DESIGN.md 22).
     */
    barGroup: number;
  };
  /** Semantic and signal colours, validated per ramp. */
  semantic: {
    rec: string;
    recText: string;
    solo: string;
    signalAudio: string;
    signalEvents: string;
    signalParameter: string;
    signalVideo: string;
    /** Multiband band palette, low to high (DESIGN.md 3.5). */
    band1: string;
    band2: string;
    band3: string;
    band4: string;
    /**
     * Plugin browser "gold": the earned, automatic usage tier (docs/PLUGIN_HOSTING_LOG.md P5).
     * THE ONE HUE EXCEPTION: every other accent-like colour either IS --theme-accent or is a
     * hue rotation of it (derivation.ts). Gold must read as gold whatever accent a user picks
     * (a gold that rotated with a purple accent would be green), so it is a FIXED hue (~45 deg)
     * and only its lightness and chroma are tuned per ramp. It is never derived from the accent,
     * and the user-owned favourite star never uses it (the star is the accent).
     *   pluginGold       2px row edge and the diamond glyph (>= 3:1 on g0..g3, a graphic)
     *   pluginGoldMuted  the dim end of the hover sweep and the Frequent legend text
     *   pluginGoldWash   the ranks 1-3 row wash (rgba; 6 % on dark grounds, 10 % on light,
     *                    where 6 % of a dark gold vanishes into a light ground)
     */
    pluginGold: string;
    pluginGoldMuted: string;
    pluginGoldWash: string;
  };
}

export const RAMPS: Readonly<Record<RampName, RampSpec>> = {
  // Contract values from DESIGN.md 3.1 (round 3 widened the row from a 23-step to a 35-step
  // spread so regions read by fill): g0 #0F0F0F, g1 #1A1A1A, g2 #262626, g3 #323232,
  // g4 #444444, ink #E6E6E6, ink-2 #B4B4B4, ink-3 #9A9A9A, boundary #7C7C7C. ink-3 and
  // boundary rose with g3 (4.56 and 3.07 on it); rec-text rose for the same reason.
  dark: {
    name: 'dark',
    polarity: 'dark',
    base: {
      '--theme-bg-primary': '#0F0F0F',
      '--theme-bg-surface': '#1A1A1A',
      '--theme-text': '#E6E6E6',
      '--theme-accent': '#33CED6',
      '--theme-danger': '#FF4757',
    },
    steps: { g2: 4.706, g3: 9.412, g4: 16.471, ink2: -19.608, ink3: -29.804, boundary: -41.569, barGroup: 1.569 },
    semantic: {
      rec: '#E5484D',
      recText: '#F67073',
      solo: '#E8B53A',
      signalAudio: '#6FA7EE',
      signalEvents: '#69BA7C',
      signalParameter: '#AA95E8',
      signalVideo: '#CF88C8',
      band1: '#ED9659',
      band2: '#B6C963',
      band3: '#53B0DE',
      band4: '#C494E2',
      pluginGold: '#D3AD3C',       // HSL 45 63 53
      pluginGoldMuted: '#8A7842',  // HSL 45 35 40
      pluginGoldWash: 'rgba(211, 173, 60, 0.06)',
    },
  },
  // Light: ground (g0) is the darkest step, controls and headers are raised toward
  // white, the divider is darker than the panel. Semantic colours keep the dark
  // ramp's OKLCH hue and chroma and only move in lightness, so the hue-exclusion
  // rules (DESIGN.md 3.3/3.4) hold in every theme.
  light: {
    name: 'light',
    polarity: 'light',
    base: {
      '--theme-bg-primary': '#DCDCDC',
      '--theme-bg-surface': '#E9E9E9',
      '--theme-text': '#1A1A1A',
      '--theme-accent': '#006C71',
      '--theme-danger': '#C30730',
    },
    steps: { g2: 2.7, g3: 5.5, g4: -14.5, ink2: 16.5, ink3: 25.9, boundary: 32.9, barGroup: 1.57 },
    semantic: {
      rec: '#E04349',
      recText: '#B2303C',
      solo: '#7C5C02',
      signalAudio: '#2C62A4',
      signalEvents: '#176F36',
      signalParameter: '#6A54A1',
      signalVideo: '#8B4986',
      band1: '#964A00',
      band2: '#596504',
      band3: '#0A668A',
      band4: '#7A4D94',
      pluginGold: '#84660B',       // HSL 45 85 28: 4.4:1 on g1, so the glyph is still gold, not mustard-grey
      pluginGoldMuted: '#A68D3F',  // HSL 45 45 45
      pluginGoldWash: 'rgba(196, 152, 28, 0.10)',
    },
  },
  // High contrast: black ground, white ink, bright boundary, and a g4 divider that
  // is visible (>= 2.3:1) rather than decorative-faint, so grid lines survive.
  hc: {
    name: 'hc',
    polarity: 'dark',
    base: {
      '--theme-bg-primary': '#000000',
      '--theme-bg-surface': '#0A0A0A',
      '--theme-text': '#FFFFFF',
      '--theme-accent': '#33CED6',
      '--theme-danger': '#FD8888',
    },
    steps: { g2: 3.9, g3: 8.3, g4: 31, ink2: -12.2, ink3: -21.6, boundary: -18.4, barGroup: 3.2 },
    semantic: {
      rec: '#EB4E52',
      recText: '#FE8687',
      solo: '#E8B53A',
      signalAudio: '#74ACF3',
      signalEvents: '#6ABB7D',
      signalParameter: '#B29DF1',
      signalVideo: '#D991D2',
      band1: '#F1995D',
      band2: '#B6C963',
      band3: '#5BB8E6',
      band4: '#CC9CEA',
      pluginGold: '#F5C73D',       // HSL 45 90 60
      pluginGoldMuted: '#B8952E',  // HSL 45 60 45
      pluginGoldWash: 'rgba(245, 199, 61, 0.08)',
    },
  },
};

export const DEFAULT_RAMP: RampName = 'dark';

export function isRampName(v: unknown): v is RampName {
  return v === 'dark' || v === 'light' || v === 'hc';
}

/** WCAG relative luminance of a #RRGGBB / #RGB colour; NaN for anything else. */
function luminance(hex: string): number {
  const m = /^#([0-9a-f]{6}|[0-9a-f]{3})(?![0-9a-f])/i.exec(hex.trim());
  if (!m) return NaN;
  let h = m[1];
  if (h.length === 3) h = h.split('').map((c) => c + c).join('');
  const lin = (i: number) => {
    const c = parseInt(h.slice(i, i + 2), 16) / 255;
    return c <= 0.04045 ? c / 12.92 : ((c + 0.055) / 1.055) ** 2.4;
  };
  return 0.2126 * lin(0) + 0.7152 * lin(2) + 0.0722 * lin(4);
}

/**
 * Which ramp a theme belongs to when its file does not say. A theme whose panel
 * colour is light is `light`; everything else (including every theme saved before
 * Phase 7) is `dark`. `hc` is never inferred: it must be named.
 */
export function inferRamp(bgSurface: string | undefined): RampName {
  if (!bgSurface) return DEFAULT_RAMP;
  const l = luminance(bgSurface);
  return Number.isFinite(l) && l > 0.4 ? 'light' : 'dark';
}
