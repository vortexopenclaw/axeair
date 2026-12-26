import { TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';
import { OpenMeteoService } from './open-meteo.service';

describe('OpenMeteoService search', () => {
  let svc: OpenMeteoService;
  let http: HttpTestingController;

  beforeEach(() => {
    TestBed.configureTestingModule({ providers: [provideHttpClient(), provideHttpClientTesting()] });
    svc = TestBed.inject(OpenMeteoService);
    http = TestBed.inject(HttpTestingController);
  });

  afterEach(() => http.verify());

  it('looks up a US ZIP code with Zippopotam.us', () => {
    let out: any[] = [];
    svc.search('10001').subscribe(r => (out = r));
    const req = http.expectOne('https://api.zippopotam.us/us/10001');
    req.flush({ country: 'United States', places: [{ 'place name': 'New York City', latitude: '40.7484', longitude: '-73.9967', state: 'New York' }] });
    expect(out.length).toBe(1);
    expect(out[0].name).toBe('New York City');
    expect(out[0].latitude).toBeCloseTo(40.7484, 3);
    expect(out[0].admin1).toBe('New York');
  });

  it('accepts ZIP+4 and returns no results on a 404', () => {
    let out: any[] | undefined;
    svc.search('10001-1234').subscribe(r => (out = r));
    http.expectOne('https://api.zippopotam.us/us/10001').flush({}, { status: 404, statusText: 'Not Found' });
    expect(out).toEqual([]);
  });

  it('uses Open-Meteo geocoding for city names', () => {
    svc.search('Springfield').subscribe();
    const req = http.expectOne(r => r.url === 'https://geocoding-api.open-meteo.com/v1/search');
    expect(req.request.params.get('name')).toBe('Springfield');
    req.flush({ results: [] });
  });

  it('reports a failed ZIP lookup as an error, not as no match', () => {
    const next = jasmine.createSpy('next');
    const error = jasmine.createSpy('error');
    svc.search('10001').subscribe({ next, error });
    http.expectOne('https://api.zippopotam.us/us/10001').flush({}, { status: 503, statusText: 'Unavailable' });
    svc.search('10001').subscribe({ next, error });
    http.expectOne('https://api.zippopotam.us/us/10001').error(new ProgressEvent('error'));
    expect(next).not.toHaveBeenCalled();
    expect(error).toHaveBeenCalledTimes(2);
  });
});
