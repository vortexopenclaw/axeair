import { HttpClient, HttpErrorResponse } from '@angular/common/http';
import { Injectable } from '@angular/core';
import { Observable, catchError, map, of, throwError, timeout } from 'rxjs';

// Outdoor weather and air quality from Open-Meteo (https://open-meteo.com),
// CC BY 4.0. Requested by the BROWSER only: the device never contacts a third
// party. No API key. Only the coordinates (or the search text) are sent.

export interface GeoResult {
  name: string;
  latitude: number;
  longitude: number;
  country?: string;
  admin1?: string;
  postcode?: string;
}

export interface OutdoorWeather {
  temperature: number;
  apparent?: number;
  humidity: number;
  windSpeed: number;
  windDirection?: number;
  weatherCode: number;
  isDay: boolean;
  high?: number;
  low?: number;
  time?: string;
}

export interface OutdoorAir {
  usAqi: number | null;
  pm25: number | null;
  pm10: number | null;
  time?: string;
}

const GEO_URL = 'https://geocoding-api.open-meteo.com/v1/search';
// Open-Meteo geocoding has no postal-code search, so US ZIP codes go to Zippopotam.us (no key, GeoNames data).
const ZIP_URL = 'https://api.zippopotam.us/us/';
const US_ZIP = /^(\d{5})(?:-\d{4})?$/;
const FORECAST_URL = 'https://api.open-meteo.com/v1/forecast';
const AIR_URL = 'https://air-quality-api.open-meteo.com/v1/air-quality';
const TIMEOUT = 15000;

@Injectable({ providedIn: 'root' })
export class OpenMeteoService {
  constructor(private http: HttpClient) {}

  public search(query: string): Observable<GeoResult[]> {
    const zip = US_ZIP.exec(query.trim());
    if (zip) {
      return this.http.get<any>(ZIP_URL + zip[1]).pipe(
        timeout(TIMEOUT),
        map(r => (r?.places ?? []).map((p: any) => ({
          name: p['place name'],
          latitude: Number(p.latitude),
          longitude: Number(p.longitude),
          country: r.country,
          admin1: p.state,
          postcode: zip[1],
        } as GeoResult))),
        // 404: no such ZIP code. Anything else is a failed lookup.
        catchError((err: HttpErrorResponse) => err.status === 404 ? of([] as GeoResult[]) : throwError(() => err))
      );
    }
    const params = { name: query.trim(), count: '6', language: 'en', format: 'json' };
    return this.http.get<any>(GEO_URL, { params }).pipe(
      timeout(TIMEOUT),
      map(r => (r?.results ?? []).map((g: any) => ({
        name: g.name,
        latitude: g.latitude,
        longitude: g.longitude,
        country: g.country,
        admin1: g.admin1,
        postcode: Array.isArray(g.postcodes) && g.postcodes.length ? g.postcodes[0] : undefined,
      } as GeoResult)))
    );
  }

  public weather(lat: number, lon: number, unitTemp: 'c' | 'f', unitWind: 'kmh' | 'mph'): Observable<OutdoorWeather> {
    const params: Record<string, string> = {
      latitude: lat.toFixed(4),
      longitude: lon.toFixed(4),
      current: 'temperature_2m,apparent_temperature,relative_humidity_2m,weather_code,wind_speed_10m,wind_direction_10m,is_day',
      daily: 'temperature_2m_max,temperature_2m_min',
      forecast_days: '1',
      timezone: 'auto',
      temperature_unit: unitTemp === 'f' ? 'fahrenheit' : 'celsius',
      wind_speed_unit: unitWind === 'mph' ? 'mph' : 'kmh',
    };
    return this.http.get<any>(FORECAST_URL, { params }).pipe(
      timeout(TIMEOUT),
      map(r => ({
        temperature: r.current.temperature_2m,
        apparent: r.current.apparent_temperature,
        humidity: r.current.relative_humidity_2m,
        windSpeed: r.current.wind_speed_10m,
        windDirection: r.current.wind_direction_10m,
        weatherCode: r.current.weather_code,
        isDay: r.current.is_day === 1,
        high: r.daily?.temperature_2m_max?.[0],
        low: r.daily?.temperature_2m_min?.[0],
        time: r.current.time,
      }))
    );
  }

  public air(lat: number, lon: number): Observable<OutdoorAir> {
    const params = {
      latitude: lat.toFixed(4),
      longitude: lon.toFixed(4),
      current: 'us_aqi,pm2_5,pm10',
      timezone: 'auto',
    };
    return this.http.get<any>(AIR_URL, { params }).pipe(
      timeout(TIMEOUT),
      map(r => ({
        usAqi: r.current?.us_aqi ?? null,
        pm25: r.current?.pm2_5 ?? null,
        pm10: r.current?.pm10 ?? null,
        time: r.current?.time,
      }))
    );
  }
}

// WMO weather interpretation codes (Open-Meteo docs) -> text and PrimeIcons.
export function weatherText(code: number): string {
  if (code === 0) return 'Clear sky';
  if (code === 1) return 'Mainly clear';
  if (code === 2) return 'Partly cloudy';
  if (code === 3) return 'Overcast';
  if (code === 45 || code === 48) return 'Fog';
  if (code >= 51 && code <= 57) return 'Drizzle';
  if (code >= 61 && code <= 67) return 'Rain';
  if (code >= 71 && code <= 77) return 'Snow';
  if (code >= 80 && code <= 82) return 'Rain showers';
  if (code === 85 || code === 86) return 'Snow showers';
  if (code >= 95) return 'Thunderstorm';
  return 'Unknown';
}

export function weatherIcon(code: number, isDay: boolean): string {
  if (code <= 1) return isDay ? 'pi pi-sun' : 'pi pi-moon';
  if (code <= 3) return 'pi pi-cloud';
  if (code === 45 || code === 48) return 'pi pi-align-justify';
  if (code >= 71 && code <= 77) return 'pi pi-asterisk';
  if (code === 85 || code === 86) return 'pi pi-asterisk';
  if (code >= 95) return 'pi pi-bolt';
  return 'pi pi-cloud-download';
}

export function compass(deg?: number): string {
  if (deg === undefined || deg === null) return '';
  const dirs = ['N', 'NE', 'E', 'SE', 'S', 'SW', 'W', 'NW'];
  return dirs[Math.round(((deg % 360) + 360) % 360 / 45) % 8];
}
