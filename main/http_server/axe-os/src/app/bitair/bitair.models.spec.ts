import { airQuality, CO2_SCALE, celsiusTo, fanModeLabel, fanOverrideLabel, isBitair, ratingFor, TVOC_SCALE, usAqiCategory } from './bitair.models';

describe('bitair.models', () => {
  it('rates indoor air with the stock firmware thresholds', () => {
    expect(airQuality(0.299, 599)).toBe('good');
    expect(airQuality(0.3, 599)).toBe('moderate');
    expect(airQuality(0.1, 600)).toBe('moderate');
    expect(airQuality(0.6, 1000)).toBe('moderate');
    expect(airQuality(0.61, 400)).toBe('fair');
    expect(airQuality(0.1, 1001)).toBe('fair');
    expect(airQuality(1.2, 1500)).toBe('fair');
    expect(airQuality(1.21, 400)).toBe('poor');
    expect(airQuality(0.1, 1501)).toBe('poor');
    expect(airQuality(-1, 400)).toBe('unknown');
    expect(airQuality(undefined, 400)).toBe('unknown');
  });

  it('places values on the CO2 and TVOC scales', () => {
    expect(ratingFor(CO2_SCALE, 450)).toBe('good');
    expect(ratingFor(CO2_SCALE, 900)).toBe('moderate');
    expect(ratingFor(CO2_SCALE, 1200)).toBe('fair');
    expect(ratingFor(CO2_SCALE, 5000)).toBe('poor');
    expect(ratingFor(TVOC_SCALE, 0.2)).toBe('good');
    expect(ratingFor(TVOC_SCALE, -1)).toBe('unknown');
  });

  it('maps US AQI to EPA categories', () => {
    expect(usAqiCategory(42).quality).toBe('good');
    expect(usAqiCategory(75).label).toBe('Moderate');
    expect(usAqiCategory(120).quality).toBe('fair');
    expect(usAqiCategory(180).quality).toBe('poor');
    expect(usAqiCategory(null).quality).toBe('unknown');
  });

  it('labels fan modes and overrides in AxeOS terms', () => {
    expect(fanModeLabel('silent')).toBe('Light');
    expect(fanModeLabel('auto')).toBe('Medium');
    expect(fanModeLabel('autotemp')).toBe('Temp target');
    expect(fanModeLabel('unknown')).toBe('Unknown');
    expect(fanOverrideLabel('none')).toBe('None');
    expect(fanOverrideLabel('preset-min')).toBe('Preset minimum');
  });

  it('detects Bitair boards only', () => {
    expect(isBitair({ boardVersion: 'bitair', purifierFanMode: 'auto' } as any)).toBeTrue();
    expect(isBitair({ boardVersion: '601' } as any)).toBeFalse();
    expect(isBitair(null)).toBeFalse();
  });

  it('converts temperatures for the unit setting', () => {
    expect(celsiusTo('f', 20)).toBe(68);
    expect(celsiusTo('c', 20)).toBe(20);
    expect(celsiusTo('f', null)).toBeNull();
  });
});
