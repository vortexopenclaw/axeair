import { HttpClient } from '@angular/common/http';
import { Injectable } from '@angular/core';
import { Observable, throwError } from 'rxjs';
import { map } from 'rxjs/operators';
import { repoValid } from '../bitair/update-checks';

export interface GithubAsset {
  id: number;
  name: string;
  size: number;
  url: string;                    // API URL (application/octet-stream download)
  browser_download_url: string;
}

export interface GithubRelease {
  id: number;
  tag_name: string;
  name: string;
  prerelease: boolean;
  draft?: boolean;
  html_url?: string;
  body?: string;
  assets?: GithubAsset[];
}

// Upstream AxeOS checks bitaxeorg/esp-miner. This fork checks the repository
// the firmware reports (updateRepo in /api/system/info: Kconfig
// BITAIR_UPDATE_REPO, or the NVS override), see docs/updates.md.
export const UPSTREAM_REPO = 'bitaxeorg/esp-miner';

@Injectable({
  providedIn: 'root'
})
export class GithubUpdateService {

  constructor(
    private httpClient: HttpClient
  ) { }

  public releasesUrl(repo: string): string {
    return `https://api.github.com/repos/${repo}/releases`;
  }

  public getReleases(repo: string = UPSTREAM_REPO): Observable<GithubRelease[]> {
    if (!repoValid(repo)) {
      return throwError(() => new Error(`Invalid update repository "${repo}"`));
    }
    return this.httpClient.get<GithubRelease[]>(this.releasesUrl(repo)).pipe(
      map((releases: GithubRelease[]) => releases.filter((release: GithubRelease) => !release.prerelease && !release.draft))
    );
  }

  // Downloads a release asset through the API. If the browser blocks the
  // redirect (CORS), the caller falls back to a manual download.
  public downloadAsset(asset: GithubAsset): Observable<ArrayBuffer> {
    return this.httpClient.get(asset.url, {
      responseType: 'arraybuffer',
      headers: { Accept: 'application/octet-stream' },
    });
  }

  public downloadText(asset: GithubAsset): Observable<string> {
    return this.downloadAsset(asset).pipe(map(b => new TextDecoder().decode(b)));
  }
}
