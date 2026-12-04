// Map geometry (pure): Web Mercator (EPSG:3857), the fitted map box, pixel
// positions and the z/x/y tiles that cover the box.

/** `[lonMin, latMin, lonMax, latMax]` in degrees. */
export type LonLatBox = readonly [lonMin: number, latMin: number, lonMax: number, latMax: number];

/** A box in EPSG:3857 metres. */
export interface MercBox {
  minX: number;
  minY: number;
  maxX: number;
  maxY: number;
}

/** Height of the legend strip at the bottom of the map image. */
export const LEGEND_HEIGHT = 104;

const R = 6378137;
const HALF = Math.PI * R; // 20037508.34 m

/** lon/lat in degrees → EPSG:3857 metres `[x, y]` (y grows to the north). */
export function lonLatToMerc(lon: number, lat: number): [number, number] {
  const x = (lon * Math.PI * R) / 180;
  const phi = (lat * Math.PI) / 180;
  const y = R * Math.log(Math.tan(Math.PI / 4 + phi / 2));
  return [x, y];
}

/** EPSG:3857 metres → `[lon, lat]` in degrees. */
export function mercToLonLat(x: number, y: number): [number, number] {
  const lon = (x / R) * (180 / Math.PI);
  const lat = (2 * Math.atan(Math.exp(y / R)) - Math.PI / 2) * (180 / Math.PI);
  return [lon, lat];
}

/** The map area of a `width` × `height` image: everything above the legend strip. */
export function mapArea(width: number, height: number): { width: number; height: number } {
  return { width, height: Math.max(1, height - LEGEND_HEIGHT) };
}

/**
 * The bbox in metres, widened around its centre (never shrunk) to the aspect
 * of a `w` × `h` pixel area, so pixels are square in Mercator.
 */
export function fitBbox(bbox: LonLatBox, w: number, h: number): MercBox {
  const [x0, y0] = lonLatToMerc(bbox[0], bbox[1]);
  const [x1, y1] = lonLatToMerc(bbox[2], bbox[3]);
  let bw = x1 - x0;
  let bh = y1 - y0;
  const cx = (x0 + x1) / 2;
  const cy = (y0 + y1) / 2;
  const target = w / h;
  if (bw / bh < target) bw = bh * target;
  else bh = bw / target;
  return { minX: cx - bw / 2, minY: cy - bh / 2, maxX: cx + bw / 2, maxY: cy + bh / 2 };
}

/** lon/lat → pixel `[x, y]` (fractional; 0,0 = top-left corner of the area). */
export function toPx(lon: number, lat: number, fitted: MercBox, w: number, h: number): [number, number] {
  const [mx, my] = lonLatToMerc(lon, lat);
  return [((mx - fitted.minX) / (fitted.maxX - fitted.minX)) * w, ((fitted.maxY - my) / (fitted.maxY - fitted.minY)) * h];
}

/** Pixel centre `(px + 0.5, py + 0.5)` → `[lon, lat]`. */
export function pxToLonLat(px: number, py: number, fitted: MercBox, w: number, h: number): [number, number] {
  const mx = fitted.minX + ((px + 0.5) / w) * (fitted.maxX - fitted.minX);
  const my = fitted.maxY - ((py + 0.5) / h) * (fitted.maxY - fitted.minY);
  return mercToLonLat(mx, my);
}

/** Inclusive range of slippy-map tiles at zoom `z` that cover the box. */
export interface TileRange {
  z: number;
  xMin: number;
  xMax: number;
  yMin: number;
  yMax: number;
}

/** Global pixel position (at zoom `z`, `tileSize` px tiles) of a point in metres. */
function worldPx(x: number, y: number, z: number, tileSize: number): [number, number] {
  const world = tileSize * 2 ** z;
  return [((x + HALF) / (2 * HALF)) * world, ((HALF - y) / (2 * HALF)) * world];
}

export function tileRange(z: number, fitted: MercBox): TileRange {
  const n = 2 ** z;
  const [ax, ay] = worldPx(fitted.minX, fitted.maxY, z, 1);
  const [bx, by] = worldPx(fitted.maxX, fitted.minY, z, 1);
  const clamp = (v: number) => Math.min(n - 1, Math.max(0, v));
  // The far edge is exclusive: a box ending exactly on a tile border does not need the next tile.
  return {
    z,
    xMin: clamp(Math.floor(ax)),
    xMax: clamp(Math.ceil(bx) - 1),
    yMin: clamp(Math.floor(ay)),
    yMax: clamp(Math.ceil(by) - 1),
  };
}

/**
 * The fitted box as a rectangle in the stitched mosaic of the tiles in
 * `range` (`tileSize` px each, origin at the top-left of tile xMin/yMin).
 * Fractional; round before cutting.
 */
export function tilePx(
  range: TileRange,
  fitted: MercBox,
  tileSize = 512,
): { left: number; top: number; width: number; height: number } {
  const [ax, ay] = worldPx(fitted.minX, fitted.maxY, range.z, tileSize);
  const [bx, by] = worldPx(fitted.maxX, fitted.minY, range.z, tileSize);
  const ox = range.xMin * tileSize;
  const oy = range.yMin * tileSize;
  return { left: ax - ox, top: ay - oy, width: bx - ax, height: by - ay };
}
