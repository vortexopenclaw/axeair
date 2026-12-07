import { appManagesPrimaryPool } from './pool.component';

describe('Pool page and the Heatbit app link', () => {
  it('says the app manages the primary pool only with the link and the pool sync on', () => {
    expect(appManagesPrimaryPool({ boardVersion: 'bitair', heatbitLink: 1, heatbitPoolSync: 1 })).toBeTrue();
    expect(appManagesPrimaryPool({ boardVersion: 'bitair', heatbitLink: 1, heatbitPoolSync: 0 })).toBeFalse();
    expect(appManagesPrimaryPool({ boardVersion: 'bitair', heatbitLink: 0, heatbitPoolSync: 1 })).toBeFalse();
    expect(appManagesPrimaryPool({ boardVersion: '601', heatbitLink: 1, heatbitPoolSync: 1 })).toBeFalse();
    expect(appManagesPrimaryPool(null)).toBeFalse();
  });
});
