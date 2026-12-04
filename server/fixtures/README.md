# Fixtures

Source answers used by the tests and by `WEATHER_SOURCE=fixture`.

## Synthetic (generated)

These files are **synthetic**: they contain no data from RainViewer or
EUMETSAT/EUMETView. `scripts/make-fixtures.ts` (`npm run make-fixtures`)
draws them from simple shapes and the radar palette in `src/mapcompose.ts`,
with the same names, formats, sizes and structure as the real answers, so the
parsers and the tests go through the same code paths. The output is
deterministic; regenerate after changing the script and update the counts in
`test/mapcompose.test.ts`.

| File | Stands in for | Content |
| --- | --- | --- |
| `rainviewer-index.json` | `weather-maps.json` | same keys; 4 made-up frames 10 min apart, newest 2026-12-04T09:20:00Z, paths `/v2/radar/synthetic00N` |
| `radar-7-{71,72}-{42,43}.png` | z7 512 px tiles, scheme 2, `0_1` | 512 × 512 RGBA; rain cells (heavy core, several rain levels, semi-transparent rim) and snow cells (opaque snow, semi-transparent rim) |
| `rainviewer-colors.csv` | the colour table CSV | same layout (header, a rain block and a snow block of 128 rows, -32..95 dBZ), one column filled from `RADAR_RAIN`/`RADAR_SNOW` |
| `clouds-clm.png` | `msg_fes:clm` GetMap | 734 × 760 RGB; green land, a blue lake, white cloud blobs with blended edges |
| `clouds-clm-legend.png` | the layer legend | 640 × 80 palette PNG with transparency; three swatches (cloud, land, water), no text |
| `eumetview-clm-capabilities.xml` | per-layer GetCapabilities | only the layer `clm` with its time interval ending 2026-12-04T09:15:00Z, and a following layer whose later time must not be taken |

## Captured

- `open-meteo-forecast.json`, `open-meteo-grid.json`: answers of the
  [Open-Meteo](https://open-meteo.com/) API (2026-12-04), CC BY 4.0,
  "Weather data by Open-Meteo.com".
