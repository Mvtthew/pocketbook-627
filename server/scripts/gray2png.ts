// Turns a raw 8-bit gray map image into a PNG for viewing.
//   npm run map-png -- <in.gray | http://host:port/api/map.gray> <out.png> [width] [height]
// For a URL the size comes from X-Image-Width/X-Image-Height; for a file the
// width defaults to 734 and the height to size / width.

import { readFileSync } from "node:fs";
import sharp from "sharp";

async function main(argv: string[]): Promise<void> {
  const [src, out, wArg, hArg] = argv;
  if (!src || !out) {
    console.error("usage: gray2png <in.gray | url> <out.png> [width] [height]");
    process.exit(2);
  }
  let pixels: Buffer;
  let width = wArg ? Number(wArg) : 0;
  let height = hArg ? Number(hArg) : 0;
  if (/^https?:\/\//.test(src)) {
    const res = await fetch(src, { headers: { "User-Agent": "pbmonitor-server/0.1" } });
    if (res.status !== 200) throw new Error(`HTTP ${res.status} from ${src}`);
    pixels = Buffer.from(await res.arrayBuffer());
    width ||= Number(res.headers.get("x-image-width") ?? 0);
    height ||= Number(res.headers.get("x-image-height") ?? 0);
  } else {
    pixels = readFileSync(src);
  }
  width ||= 734;
  height ||= Math.floor(pixels.length / width);
  if (!Number.isInteger(width) || !Number.isInteger(height) || width < 1 || height < 1 || width * height !== pixels.length) {
    throw new Error(`${pixels.length} bytes do not make a ${width}x${height} image`);
  }
  await sharp(pixels, { raw: { width, height, channels: 1 } }).png().toFile(out);
  console.log(`${out}: ${width}x${height}`);
}

main(process.argv.slice(2)).catch((err: unknown) => {
  console.error(err instanceof Error ? err.message : err);
  process.exit(1);
});
