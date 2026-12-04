import { TestBed } from '@angular/core/testing';

import { GithubUpdateService, UPSTREAM_REPO } from './github-update.service';
import { provideHttpClient } from '@angular/common/http';
import { HttpTestingController, provideHttpClientTesting } from '@angular/common/http/testing';

describe('GithubUpdateService', () => {
  let service: GithubUpdateService;
  let http: HttpTestingController;

  beforeEach(() => {
    TestBed.configureTestingModule({
      providers: [provideHttpClient(), provideHttpClientTesting()]
    });
    service = TestBed.inject(GithubUpdateService);
    http = TestBed.inject(HttpTestingController);
  });

  afterEach(() => http.verify());

  it('should be created', () => {
    expect(service).toBeTruthy();
  });

  it('checks the configured repository and drops prereleases and drafts', () => {
    let got: any[] = [];
    service.getReleases('vortexopenclaw/axeair').subscribe(r => got = r);
    const req = http.expectOne('https://api.github.com/repos/vortexopenclaw/axeair/releases');
    req.flush([
      { id: 3, tag_name: 'v2.16.0-air.1', name: 'beta', prerelease: true },
      { id: 2, tag_name: 'v2.15.4-air.2', name: 'b', prerelease: false, draft: true },
      { id: 1, tag_name: 'v2.15.4-air.1', name: 'a', prerelease: false },
    ]);
    expect(got.map(r => r.id)).toEqual([1]);
  });

  it('keeps the upstream repository as the default for other builds', () => {
    service.getReleases().subscribe();
    http.expectOne(`https://api.github.com/repos/${UPSTREAM_REPO}/releases`).flush([]);
  });

  it('refuses an invalid repository without a request', () => {
    let err: any;
    service.getReleases('https://evil.example/x').subscribe({ error: e => err = e });
    expect(err).toBeTruthy();
    http.expectNone(() => true);
  });

  it('downloads assets through the API with octet-stream', () => {
    service.downloadAsset({ id: 7, name: 'esp-miner.bin', size: 3, url: 'https://api.github.com/repos/o/r/releases/assets/7', browser_download_url: '' }).subscribe();
    const req = http.expectOne('https://api.github.com/repos/o/r/releases/assets/7');
    expect(req.request.headers.get('Accept')).toBe('application/octet-stream');
    req.flush(new ArrayBuffer(3));
  });
});
