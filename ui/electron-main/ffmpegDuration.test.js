import { describe, it, expect } from 'vitest';

const { parseFfmpegDuration } = await import('./ffmpegDuration.js');

describe('parseFfmpegDuration', () => {
  it('reads hours, minutes and fractional seconds', () => {
    const banner = "Input #0, wav, from 'a.wav':\r\n  Duration: 01:02:03.45, bitrate: 1411 kb/s\r\n";
    expect(parseFfmpegDuration(banner)).toBeCloseTo(3723.45);
  });

  it('is null when there is no duration', () => {
    expect(parseFfmpegDuration('  Duration: N/A, bitrate: N/A')).toBeNull();
    expect(parseFfmpegDuration('a.wav: Invalid data found')).toBeNull();
    expect(parseFfmpegDuration(undefined)).toBeNull();
  });
});
