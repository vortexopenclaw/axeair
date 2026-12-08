import { ageLabel, bitairChipLimitC, bitairPairBeyondSpec, bitairDashboardPower, chartSpan, smoothSeries, airQuality, CO2_SCALE, celsiusTo, fanModeLabel, fanOverrideLabel, formatRoomTemp, frequencyLimitLabel, isBitair, purifierOffDetail, purifierOffLabel, ratingFor, TVOC_SCALE, usAqiCategory } from './bitair.models';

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
    expect(fanOverrideLabel('off-cooldown')).toBe('Light, cooling down after Off');
  });

  it('formats the room temperature in the chosen unit', () => {
    expect(formatRoomTemp({ roomTemp: 21.5, unitTemp: 'f' } as any)).toBe('70.7 °F');
    expect(formatRoomTemp({ roomTemp: 21.5, unitTemp: 'c' } as any)).toBe('21.5 °C');
    expect(formatRoomTemp({ roomTemp: 21.5 } as any)).toBe('21.5 °C');
    expect(formatRoomTemp({ roomTemp: -1, unitTemp: 'f' } as any)).toBe('--');
  });

  it('labels the purifier Off pause', () => {
    expect(purifierOffLabel({ purifierOffState: 'cooldown', purifierOffPaused: 1 } as any)).toBe('Mining paused (purifier off)');
    expect(purifierOffDetail({ purifierOffState: 'cooldown', purifierOffPaused: 1 } as any)).toBe('Fan at Light while the chip cools');
    expect(purifierOffDetail({ purifierOffState: 'off', purifierOffPaused: 1 } as any)).toBe('Fan off');
    expect(purifierOffLabel({ purifierOffState: 'off', purifierOffPaused: 0 } as any)).toBe('');
    expect(purifierOffLabel({ purifierOffState: 'none' } as any)).toBe('');
    expect(purifierOffLabel(null)).toBe('');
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

  it('labels a frequency limit with its reason', () => {
    expect(frequencyLimitLabel({ frequencyLimitMhz: 625, frequencyLimitReason: 'chip-temp' } as any)).toBe('Limited to 625 MHz (chip temp)');
    expect(frequencyLimitLabel({ frequencyLimitMhz: 650, frequencyLimitReason: 'vr-temp' } as any)).toBe('Limited to 650 MHz (regulator temp)');
    expect(frequencyLimitLabel({ frequencyLimitMhz: 575, frequencyLimitReason: 'input-current' } as any)).toBe('Limited to 575 MHz (input current)');
    expect(frequencyLimitLabel({ frequencyLimitMhz: 0, frequencyLimitReason: 'none' } as any)).toBe('');
    expect(frequencyLimitLabel({ frequencyLimitMhz: 625, frequencyLimitReason: 'none' } as any)).toBe('');
    expect(frequencyLimitLabel({} as any)).toBe('');
    expect(frequencyLimitLabel(null)).toBe('');
  });

  it('smooths chart series without filling gaps', () => {
    expect(smoothSeries([1, 2, 3, 4, 5], 3)).toEqual([1.5, 2, 3, 4, 4.5]);
    expect(smoothSeries([1, null, 3], 3)).toEqual([1, null, 3]);
    expect(smoothSeries([], 3)).toEqual([]);
  });

  it('keeps a minimum chart span', () => {
    expect(chartSpan([410, 422], 10)).toEqual({});
    expect(chartSpan([79, 81], 10)).toEqual({ suggestedMin: 75, suggestedMax: 85 });
    expect(chartSpan([null, null], 10)).toEqual({});
  });

  it('formats ages', () => {
    expect(ageLabel(30)).toBe('30 s ago');
    expect(ageLabel(600)).toBe('10 min ago');
    expect(ageLabel(7200)).toBe('2 h ago');
    expect(ageLabel(-1)).toBe('');
    expect(ageLabel(undefined)).toBe('');
  });

  it('builds the Bitair dashboard power numbers', () => {
    const p = bitairDashboardPower({ inputPowerEstimate: 22, corePowerMeasured: 15.7, inputCurrentLimit: 2,
                                     inputEstimateVbus: 15, inputVoltageVbus: 14.97 } as any);
    expect(p).toEqual({ inputW: 22, coreW: 15.7, limitW: 30, vbus: 14.97 });
    expect(bitairDashboardPower(null)).toEqual({ inputW: -1, coreW: -1, limitW: 30, vbus: -1 });
    expect(bitairChipLimitC({ ocChipLimitC: 60 } as any)).toBe(60);
    expect(bitairChipLimitC({} as any)).toBe(67);
  });

  // Same rule and points as bitair_core_pair_beyond_spec (test_bitair_logic.c).
  it('marks the same manual pairs beyond spec as the firmware', () => {
    for (const [f, v] of [[675, 1225], [675, 1250], [650, 1250], [690, 1150], [700, 1250]]) {
      expect(bitairPairBeyondSpec(f, v)).withContext(`${f}/${v}`).toBeTrue();
    }
    for (const [f, v] of [[650, 1225], [625, 1250], [675, 1200], [600, 1250], [650, 1200], [525, 1175], [0, 1200]]) {
      expect(bitairPairBeyondSpec(f, v)).withContext(`${f}/${v}`).toBeFalse();
    }
  });
});
