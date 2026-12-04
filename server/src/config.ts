export interface Config {
  port: number;
  host: string;
  /** Seconds between `: ping` comments on SSE connections. */
  pingSec: number;
  /** Seconds between demo data changes. 0 disables the demo generator. */
  demoIntervalSec: number;
  title: string;
}

function intFromEnv(env: NodeJS.ProcessEnv, name: string, fallback: number, min: number): number {
  const raw = env[name];
  if (raw === undefined || raw.trim() === "") return fallback;
  const n = Number(raw);
  if (!Number.isInteger(n) || n < min) {
    throw new Error(`${name} must be an integer >= ${min}, got "${raw}"`);
  }
  return n;
}

export function loadConfig(env: NodeJS.ProcessEnv = process.env): Config {
  return {
    port: intFromEnv(env, "PORT", 8080, 0),
    host: env.HOST?.trim() || "0.0.0.0",
    pingSec: intFromEnv(env, "PING_SEC", 15, 1),
    demoIntervalSec: intFromEnv(env, "DEMO_INTERVAL_SEC", 10, 0),
    title: env.DASHBOARD_TITLE?.trim() || "Demo dashboard",
  };
}
