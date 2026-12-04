// Cities drawn on the Podkarpackie map. Coordinates are the town centres
// (rounded to 0.01 degree); all lie inside the voivodeship outline.

export interface City {
  name: string;
  lon: number;
  lat: number;
  /** Side of the dot the name goes on. */
  label: "right" | "left";
}

export const CITIES: readonly City[] = [
  { name: "Rzeszów", lon: 22.0, lat: 50.04, label: "right" },
  { name: "Przemyśl", lon: 22.77, lat: 49.78, label: "right" },
  { name: "Krosno", lon: 21.77, lat: 49.69, label: "right" },
  { name: "Tarnobrzeg", lon: 21.68, lat: 50.57, label: "left" },
  { name: "Mielec", lon: 21.42, lat: 50.29, label: "right" },
  { name: "Sanok", lon: 22.21, lat: 49.56, label: "right" },
  { name: "Jarosław", lon: 22.68, lat: 50.02, label: "right" },
  { name: "Stalowa Wola", lon: 22.05, lat: 50.58, label: "right" },
];
